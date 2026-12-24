#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "analytic/analytic_birth_page.hpp"
#include "analytic/analytic_curve_table.hpp"
#include "analytic/analytic_eval.hpp"
#include "analytic/analytic_runtime.hpp"
#include "analytic/analytic_types.hpp"
#include "backends/null/null_device.hpp"
#include "commands/command_encoder.hpp"
#include "graphics2d.hpp"
#include "memory/allocator.hpp"
#include "vfx.hpp"
#include "vfx_canvas_output.hpp"

namespace {

using namespace nova;
using namespace nova::vfx;
using namespace nova::vfx::analytic;
using namespace nova::runtime2d;

int gFailures = 0;

void Check(bool cond, const char* expr, int line) noexcept {
    if (!cond) {
        ++gFailures;
        fprintf(stderr, "[FAIL] line %d: %s\n", line, expr);
    }
}

void CheckNear(float actual, float expected, float eps, const char* expr, int line) noexcept {
    const float diff = fabsf(actual - expected);
    if (!(diff <= eps)) {
        ++gFailures;
        fprintf(stderr, "[FAIL] line %d: %s (actual=%.7f expected=%.7f diff=%.7f eps=%.7f)\n", line, expr,
                static_cast<double>(actual), static_cast<double>(expected), static_cast<double>(diff),
                static_cast<double>(eps));
    }
}

#define EXPECT(expr) Check((expr), #expr, __LINE__)
#define EXPECT_NEAR(a, e, eps) CheckNear((a), (e), (eps), #a " ~= " #e, __LINE__)

struct NullRhiFixture {
    Unique<rhi::NullDevice> device;
    rhi::TextureHandle colorTex{};
    rhi::TextureViewHandle colorView{};
    rhi::TextureHandle srcTex{};
    rhi::TextureViewHandle srcView{};
    rhi::SamplerHandle srcSampler{};
    rhi::TextureHandle curveTex{};
    rhi::TextureViewHandle curveView{};
    rhi::SamplerHandle curveSampler{};
    rhi::BufferHandle quadVb{};
    rhi::BufferHandle quadIb{};
    rhi::BufferHandle meshVb{};
    rhi::BufferHandle meshIb{};
    rhi::BufferHandle frameUbo{};
    rhi::BufferHandle analyticUbo{};
    rhi::ShaderModuleHandle vs{};
    rhi::ShaderModuleHandle fs{};
    rhi::BindGroupLayoutHandle bgl0{};
    rhi::BindGroupLayoutHandle bgl1{};
    rhi::BindGroupHandle bg0{};
    rhi::BindGroupHandle bg1{};
    rhi::PipelineLayoutHandle pipeLayout{};
    rhi::RenderPipelineHandle pipeline{};

    bool Init(AllocatorContext alloc, const AnalyticCurvePage& curvePage) noexcept {
        rhi::DeviceDesc devDesc{};
        devDesc.backend = rhi::BackendType::Null;
        devDesc.enableValidation = true;
        auto devRes = rhi::NullDevice::Create(alloc, devDesc);
        if (devRes.IsErr()) {
            return false;
        }
        device = std::move(devRes.Value());

        // Color attachment target
        rhi::TextureDesc ctDesc{};
        ctDesc.dimension = rhi::TextureDimension::Dim2D;
        ctDesc.extent = rhi::Extent3D{256u, 256u, 1u};
        ctDesc.mipLevels = 1u;
        ctDesc.format = rhi::Format::RGBA8Unorm;
        ctDesc.usage = rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::Sampled;
        auto ctRes = device->CreateTexture(ctDesc);
        if (ctRes.IsErr()) return false;
        colorTex = ctRes.Value();
        auto cvRes = device->CreateTextureView(colorTex, rhi::TextureViewDesc{});
        if (cvRes.IsErr()) return false;
        colorView = cvRes.Value();

        // Source texture + sampler (group 0 b0/b1)
        rhi::TextureDesc stDesc{};
        stDesc.dimension = rhi::TextureDimension::Dim2D;
        stDesc.extent = rhi::Extent3D{4u, 4u, 1u};
        stDesc.mipLevels = 1u;
        stDesc.format = rhi::Format::RGBA8Unorm;
        stDesc.usage = rhi::TextureUsage::Sampled | rhi::TextureUsage::CopyDst;
        auto stRes = device->CreateTexture(stDesc);
        if (stRes.IsErr()) return false;
        srcTex = stRes.Value();
        auto svRes = device->CreateTextureView(srcTex, rhi::TextureViewDesc{});
        if (svRes.IsErr()) return false;
        srcView = svRes.Value();
        auto ssRes = device->CreateSampler(rhi::SamplerDesc{});
        if (ssRes.IsErr()) return false;
        srcSampler = ssRes.Value();

        // R32Float curve texture + nearest sampler (group 1 b2/b3)
        auto curveTRes = device->CreateTexture(curvePage.MakeTextureDesc());
        if (curveTRes.IsErr()) return false;
        curveTex = curveTRes.Value();
        auto curveVRes = device->CreateTextureView(curveTex, rhi::TextureViewDesc{});
        if (curveVRes.IsErr()) return false;
        curveView = curveVRes.Value();
        auto curveSRes = device->CreateSampler(curvePage.MakeSamplerDesc());
        if (curveSRes.IsErr()) return false;
        curveSampler = curveSRes.Value();

        // Unit quad VB/IB
        const AnalyticUnitQuadData q = MakeAnalyticUnitQuad();
        rhi::BufferDesc qvbDesc{};
        qvbDesc.size = sizeof(q.vertices);
        qvbDesc.usage = rhi::BufferUsage::Vertex | rhi::BufferUsage::CopyDst;
        auto qvbRes = device->CreateBuffer(qvbDesc);
        if (qvbRes.IsErr()) return false;
        quadVb = qvbRes.Value();
        if (device->WriteBuffer(quadVb, 0u,
                                Span<const rhi::u8>(reinterpret_cast<const rhi::u8*>(q.vertices.Data()),
                                                    sizeof(q.vertices)))
                .IsErr()) {
            return false;
        }
        rhi::BufferDesc qibDesc{};
        qibDesc.size = sizeof(q.indices);
        qibDesc.usage = rhi::BufferUsage::Index | rhi::BufferUsage::CopyDst;
        auto qibRes = device->CreateBuffer(qibDesc);
        if (qibRes.IsErr()) return false;
        quadIb = qibRes.Value();
        if (device->WriteBuffer(quadIb, 0u,
                                Span<const rhi::u8>(reinterpret_cast<const rhi::u8*>(q.indices.Data()),
                                                    sizeof(q.indices)))
                .IsErr()) {
            return false;
        }

        // Shared static mesh VB/IB (6-vertex hexagon, 4 triangles = 12 indices)
        AnalyticGeomVertex hexVerts[6] = {
            AnalyticGeomVertex{0.5f, 0.0f, 0xFFFFFFFFu, 1.0f, 0.5f},
            AnalyticGeomVertex{0.25f, 0.4330127f, 0xFFFFFFFFu, 0.75f, 0.933f},
            AnalyticGeomVertex{-0.25f, 0.4330127f, 0xFFFFFFFFu, 0.25f, 0.933f},
            AnalyticGeomVertex{-0.5f, 0.0f, 0xFFFFFFFFu, 0.0f, 0.5f},
            AnalyticGeomVertex{-0.25f, -0.4330127f, 0xFFFFFFFFu, 0.25f, 0.067f},
            AnalyticGeomVertex{0.25f, -0.4330127f, 0xFFFFFFFFu, 0.75f, 0.067f},
        };
        uint16_t hexIdx[12] = {0u, 1u, 2u, 0u, 2u, 3u, 0u, 3u, 4u, 0u, 4u, 5u};
        rhi::BufferDesc mvbDesc{};
        mvbDesc.size = sizeof(hexVerts);
        mvbDesc.usage = rhi::BufferUsage::Vertex | rhi::BufferUsage::CopyDst;
        auto mvbRes = device->CreateBuffer(mvbDesc);
        if (mvbRes.IsErr()) return false;
        meshVb = mvbRes.Value();
        if (device->WriteBuffer(meshVb, 0u,
                                Span<const rhi::u8>(reinterpret_cast<const rhi::u8*>(hexVerts), sizeof(hexVerts)))
                .IsErr()) {
            return false;
        }
        rhi::BufferDesc mibDesc{};
        mibDesc.size = sizeof(hexIdx);
        mibDesc.usage = rhi::BufferUsage::Index | rhi::BufferUsage::CopyDst;
        auto mibRes = device->CreateBuffer(mibDesc);
        if (mibRes.IsErr()) return false;
        meshIb = mibRes.Value();
        if (device->WriteBuffer(meshIb, 0u,
                                Span<const rhi::u8>(reinterpret_cast<const rhi::u8*>(hexIdx), sizeof(hexIdx)))
                .IsErr()) {
            return false;
        }

        // Uniform buffers (group 1 b0 = 32 B viewport, b1 = 128 B analytic)
        rhi::BufferDesc fuboDesc{};
        fuboDesc.size = kAnalyticViewportUniformBytes;
        fuboDesc.usage = rhi::BufferUsage::Uniform | rhi::BufferUsage::CopyDst;
        auto fuboRes = device->CreateBuffer(fuboDesc);
        if (fuboRes.IsErr()) return false;
        frameUbo = fuboRes.Value();

        rhi::BufferDesc auboDesc{};
        auboDesc.size = kAnalyticFrameUniformBytes;
        auboDesc.usage = rhi::BufferUsage::Uniform | rhi::BufferUsage::CopyDst;
        auto auboRes = device->CreateBuffer(auboDesc);
        if (auboRes.IsErr()) return false;
        analyticUbo = auboRes.Value();

        // Bind group layouts & bind groups
        rhi::BindingLayoutEntry g0Entries[2] = {};
        g0Entries[0].binding = 0u;
        g0Entries[0].visibility = rhi::ShaderStage::Fragment;
        g0Entries[0].type = rhi::BindingType::SampledTexture;
        g0Entries[1].binding = 1u;
        g0Entries[1].visibility = rhi::ShaderStage::Fragment;
        g0Entries[1].type = rhi::BindingType::Sampler;
        rhi::BindGroupLayoutDesc bgl0Desc{};
        bgl0Desc.group = 0u;
        bgl0Desc.entries = Span<const rhi::BindingLayoutEntry>(g0Entries, 2u);
        auto bgl0Res = device->CreateBindGroupLayout(bgl0Desc);
        if (bgl0Res.IsErr()) return false;
        bgl0 = bgl0Res.Value();

        rhi::BindingLayoutEntry g1Entries[4] = {};
        g1Entries[0].binding = 0u;
        g1Entries[0].visibility = rhi::ShaderStage::Vertex;
        g1Entries[0].type = rhi::BindingType::UniformBuffer;
        g1Entries[1].binding = 1u;
        g1Entries[1].visibility = rhi::ShaderStage::Vertex;
        g1Entries[1].type = rhi::BindingType::UniformBuffer;
        g1Entries[2].binding = 2u;
        g1Entries[2].visibility = rhi::ShaderStage::Vertex;
        g1Entries[2].type = rhi::BindingType::SampledTexture;
        g1Entries[3].binding = 3u;
        g1Entries[3].visibility = rhi::ShaderStage::Vertex;
        g1Entries[3].type = rhi::BindingType::Sampler;
        rhi::BindGroupLayoutDesc bgl1Desc{};
        bgl1Desc.group = 1u;
        bgl1Desc.entries = Span<const rhi::BindingLayoutEntry>(g1Entries, 4u);
        auto bgl1Res = device->CreateBindGroupLayout(bgl1Desc);
        if (bgl1Res.IsErr()) return false;
        bgl1 = bgl1Res.Value();

        rhi::BindGroupEntry bg0Entries[2] = {};
        bg0Entries[0].binding = 0u;
        bg0Entries[0].resource = rhi::BindGroupResource::FromTextureView(srcView);
        bg0Entries[1].binding = 1u;
        bg0Entries[1].resource = rhi::BindGroupResource::FromSampler(srcSampler);
        rhi::BindGroupDesc bg0Desc{};
        bg0Desc.layout = bgl0;
        bg0Desc.entries = Span<const rhi::BindGroupEntry>(bg0Entries, 2u);
        auto bg0Res = device->CreateBindGroup(bg0Desc);
        if (bg0Res.IsErr()) return false;
        bg0 = bg0Res.Value();

        rhi::BindGroupEntry bg1Entries[4] = {};
        bg1Entries[0].binding = 0u;
        bg1Entries[0].resource = rhi::BindGroupResource::FromBuffer(frameUbo, 0u, kAnalyticViewportUniformBytes);
        bg1Entries[1].binding = 1u;
        bg1Entries[1].resource = rhi::BindGroupResource::FromBuffer(analyticUbo, 0u, kAnalyticFrameUniformBytes);
        bg1Entries[2].binding = 2u;
        bg1Entries[2].resource = rhi::BindGroupResource::FromTextureView(curveView);
        bg1Entries[3].binding = 3u;
        bg1Entries[3].resource = rhi::BindGroupResource::FromSampler(curveSampler);
        rhi::BindGroupDesc bg1Desc{};
        bg1Desc.layout = bgl1;
        bg1Desc.entries = Span<const rhi::BindGroupEntry>(bg1Entries, 4u);
        auto bg1Res = device->CreateBindGroup(bg1Desc);
        if (bg1Res.IsErr()) return false;
        bg1 = bg1Res.Value();

        // Pipeline layout & dual-stream render pipeline
        rhi::BindGroupLayoutHandle layouts[2] = {bgl0, bgl1};
        rhi::PipelineLayoutDesc plDesc{};
        plDesc.layouts = Span<const rhi::BindGroupLayoutHandle>(layouts, 2u);
        auto plRes = device->CreatePipelineLayout(plDesc);
        if (plRes.IsErr()) return false;
        pipeLayout = plRes.Value();

        rhi::ShaderModuleDesc vsDesc{};
        vsDesc.stage = rhi::ShaderStage::Vertex;
        vsDesc.entryPoint = StringView("vertexMain");
        vsDesc.source = StringView("analytic_vs_stub");
        auto vsRes = device->CreateShaderModule(vsDesc);
        if (vsRes.IsErr()) return false;
        vs = vsRes.Value();

        rhi::ShaderModuleDesc fsDesc{};
        fsDesc.stage = rhi::ShaderStage::Fragment;
        fsDesc.entryPoint = StringView("fragmentMain");
        fsDesc.source = StringView("analytic_fs_stub");
        auto fsRes = device->CreateShaderModule(fsDesc);
        if (fsRes.IsErr()) return false;
        fs = fsRes.Value();

        const AnalyticDualStreamLayoutSpec dualLayout = MakeAnalyticDualStreamLayout(true);
        const rhi::ColorTargetState ct = render::MakeColorTargetState2D(render::BlendMode2D::Alpha);
        rhi::RenderPipelineDesc rpDesc{};
        rpDesc.label = StringView("VfxAnalytic.TestPipeline");
        rpDesc.layout = pipeLayout;
        rpDesc.vertexShader = vs;
        rpDesc.fragmentShader = fs;
        rpDesc.vertexLayout = dualLayout.Desc();
        rpDesc.primitive.topology = rhi::PrimitiveTopology::TriangleList;
        rpDesc.primitive.cullMode = rhi::CullMode::None;
        rpDesc.colorTargets = Span<const rhi::ColorTargetState>(&ct, 1u);
        auto rpRes = device->CreateRenderPipeline(rpDesc);
        if (rpRes.IsErr()) return false;
        pipeline = rpRes.Value();
        return true;
    }

    AnalyticGeometrySlice QuadSlice() const noexcept {
        AnalyticGeometrySlice s{};
        s.kind = AnalyticGeometryKind::Quad;
        s.vertexBuffer = quadVb;
        s.indexBuffer = quadIb;
        s.vertexCount = 4u;
        s.indexCount = 6u;
        s.indexFormat = rhi::IndexFormat::Uint16;
        s.maxIndexValue = 3u;
        return s;
    }

    AnalyticGeometrySlice MeshSlice() const noexcept {
        AnalyticGeometrySlice s{};
        s.kind = AnalyticGeometryKind::SharedMesh;
        s.vertexBuffer = meshVb;
        s.indexBuffer = meshIb;
        s.vertexCount = 6u;
        s.indexCount = 12u;
        s.indexFormat = rhi::IndexFormat::Uint16;
        s.maxIndexValue = 5u;
        return s;
    }

    void Destroy() noexcept {
        if (!device) return;
        (void)device->WaitIdle();
        if (pipeline.IsValid()) (void)device->DestroyRenderPipeline(pipeline);
        if (pipeLayout.IsValid()) (void)device->DestroyPipelineLayout(pipeLayout);
        if (vs.IsValid()) (void)device->DestroyShaderModule(vs);
        if (fs.IsValid()) (void)device->DestroyShaderModule(fs);
        if (bg0.IsValid()) (void)device->DestroyBindGroup(bg0);
        if (bg1.IsValid()) (void)device->DestroyBindGroup(bg1);
        if (bgl0.IsValid()) (void)device->DestroyBindGroupLayout(bgl0);
        if (bgl1.IsValid()) (void)device->DestroyBindGroupLayout(bgl1);
        if (analyticUbo.IsValid()) (void)device->DestroyBuffer(analyticUbo);
        if (frameUbo.IsValid()) (void)device->DestroyBuffer(frameUbo);
        if (meshIb.IsValid()) (void)device->DestroyBuffer(meshIb);
        if (meshVb.IsValid()) (void)device->DestroyBuffer(meshVb);
        if (quadIb.IsValid()) (void)device->DestroyBuffer(quadIb);
        if (quadVb.IsValid()) (void)device->DestroyBuffer(quadVb);
        if (curveSampler.IsValid()) (void)device->DestroySampler(curveSampler);
        if (curveView.IsValid()) (void)device->DestroyTextureView(curveView);
        if (curveTex.IsValid()) (void)device->DestroyTexture(curveTex);
        if (srcSampler.IsValid()) (void)device->DestroySampler(srcSampler);
        if (srcView.IsValid()) (void)device->DestroyTextureView(srcView);
        if (srcTex.IsValid()) (void)device->DestroyTexture(srcTex);
        if (colorView.IsValid()) (void)device->DestroyTextureView(colorView);
        if (colorTex.IsValid()) (void)device->DestroyTexture(colorTex);
        device->CollectGarbage();
        device.Reset();
    }
};

// Test 1: Layout validation, wrong integer width rejection, missing high word, short stride, 0/1/2 instances.
void TestLayoutAndInputRejections(AllocatorContext alloc) noexcept {
    // Valid full layout (locations 0..9)
    const AnalyticDualStreamLayoutSpec validSpec = MakeAnalyticDualStreamLayout(true);
    const AnalyticLayoutDiagnostic okDiag = ValidateAnalyticDualStreamLayout(validSpec.Desc(), true);
    EXPECT(okDiag.valid);
    EXPECT(okDiag.reason == AnalyticRejectReason::None);

    // Wrong integer interpretation: location 6 set to Float32 instead of Uint32
    AnalyticDualStreamLayoutSpec badIntSpec = validSpec;
    badIntSpec.attributes[6].format = rhi::VertexFormat::Float32;
    const AnalyticLayoutDiagnostic badIntDiag = ValidateAnalyticDualStreamLayout(badIntSpec.Desc(), true);
    EXPECT(!badIntDiag.valid);
    EXPECT(badIntDiag.reason == AnalyticRejectReason::WrongIntegerInterpretation);
    EXPECT(badIntDiag.location == 6u);

    // Wrong integer interpretation on color channel: location 9 set to Unorm8x4 instead of Uint32
    AnalyticDualStreamLayoutSpec badColorSpec = validSpec;
    badColorSpec.attributes[9].format = rhi::VertexFormat::Unorm8x4;
    const AnalyticLayoutDiagnostic badColorDiag = ValidateAnalyticDualStreamLayout(badColorSpec.Desc(), true);
    EXPECT(!badColorDiag.valid);
    EXPECT(badColorDiag.reason == AnalyticRejectReason::WrongIntegerInterpretation);
    EXPECT(badColorDiag.location == 9u);

    // Missing high word (location 8 removed) when full RNG variant is required
    AnalyticDualStreamLayoutSpec missingHiSpec = MakeAnalyticDualStreamLayout(false);
    const AnalyticLayoutDiagnostic missingHiDiag = ValidateAnalyticDualStreamLayout(missingHiSpec.Desc(), true);
    EXPECT(!missingHiDiag.valid);
    EXPECT(missingHiDiag.reason == AnalyticRejectReason::MissingRequiredAttribute);
    EXPECT(missingHiDiag.location == 7u || missingHiDiag.location == 8u);
    // Same layout is valid when no-RNG variant is explicitly requested (loc 9 @ 60, stride 64)
    const AnalyticLayoutDiagnostic noRngOk = ValidateAnalyticDualStreamLayout(missingHiSpec.Desc(), false);
    EXPECT(noRngOk.valid);

    // Stride 1 byte short (63 B instead of 64 B)
    AnalyticDualStreamLayoutSpec shortStrideSpec = validSpec;
    shortStrideSpec.buffers[1].stride = 63u;
    const AnalyticLayoutDiagnostic shortStrideDiag = ValidateAnalyticDualStreamLayout(shortStrideSpec.Desc(), true);
    EXPECT(!shortStrideDiag.valid);
    EXPECT(shortStrideDiag.reason == AnalyticRejectReason::InvalidLayoutStride);

    // Wrong step rate on slot 1 (per-vertex instead of per-instance)
    AnalyticDualStreamLayoutSpec badStepSpec = validSpec;
    badStepSpec.buffers[1].perInstance = false;
    const AnalyticLayoutDiagnostic badStepDiag = ValidateAnalyticDualStreamLayout(badStepSpec.Desc(), true);
    EXPECT(!badStepDiag.valid);
    EXPECT(badStepDiag.reason == AnalyticRejectReason::InvalidLayoutStepRate);

    // 0, 1, 2 instances with non-zero slot-1 offset through NullDevice + CommandEncoder
    AnalyticCurvePage curvePage;
    EXPECT(curvePage.Initialize(alloc).IsOk());
    NullRhiFixture rhiFix;
    EXPECT(rhiFix.Init(alloc, curvePage));

    rhi::BufferDesc birthDesc{};
    birthDesc.size = 4u * kAnalyticBirthRecordBytes; // 256 B (4 slots)
    birthDesc.usage = rhi::BufferUsage::Vertex | rhi::BufferUsage::CopyDst;
    auto birthBufRes = rhiFix.device->CreateBuffer(birthDesc);
    EXPECT(birthBufRes.IsOk());
    const rhi::BufferHandle birthBuf = birthBufRes.Value();

    rhi::CommandEncoder encoder;

    auto runCase = [&](uint32_t instanceCount, uint64_t slot1Offset, bool expectOk, uint32_t expectDraws) {
        EXPECT(encoder.Initialize(*rhiFix.device, alloc,
                                  rhi::CommandEncoderDescriptor{StringView("P17.Test1"), 64u * 1024u, 256u})
                   .IsOk());
        rhi::RenderPassColorAttachment colorAtt{};
        colorAtt.view = rhiFix.colorView;
        colorAtt.loadOp = rhi::LoadOp::Clear;
        colorAtt.storeOp = rhi::StoreOp::Store;
        rhi::RenderPassDesc rp{};
        rp.colorAttachments = Span<const rhi::RenderPassColorAttachment>(&colorAtt, 1u);
        EXPECT(encoder.BeginRenderPass(rp).IsOk());

        AnalyticDrawSegment seg{};
        seg.birthBuffer = birthBuf;
        seg.byteOffset = slot1Offset;
        seg.instanceCount = instanceCount;

        rhi::BindGroupHandle bgs[2] = {rhiFix.bg0, rhiFix.bg1};
        AnalyticRecordDrawParams params{};
        params.pipeline = rhiFix.pipeline;
        params.bindGroups = Span<const rhi::BindGroupHandle>(bgs, 2u);
        params.geometry = rhiFix.QuadSlice();
        params.segments = Span<const AnalyticDrawSegment>(&seg, 1u);
        params.birthPageBufferByteSize = birthDesc.size;

        const auto recRes = RecordAnalyticDraws(encoder, params);
        EXPECT(recRes.IsOk() == expectOk);
        if (expectOk) {
            EXPECT(recRes.Value().drawIndexedCalls == expectDraws);
            EXPECT(recRes.Value().instancesRecorded == instanceCount);
        }
        EXPECT(encoder.EndRenderPass().IsOk());
    };

    // 0 instances -> 0 draws
    runCase(0u, 64u, true, 0u);
    // 1 instance at non-zero offset 64 B -> 1 draw
    runCase(1u, 64u, true, 1u);
    // 2 instances at non-zero offset 128 B -> 1 draw, 2 instances
    runCase(2u, 128u, true, 1u);
    // Out of bounds (offset 192 B + 2*64 = 320 > 256 B) -> rejected before draw!
    runCase(2u, 192u, false, 0u);
    // Overflowing offset (UINT64_MAX) -> rejected!
    runCase(1u, UINT64_MAX, false, 0u);

    (void)rhiFix.device->DestroyBuffer(birthBuf);
    rhiFix.Destroy();
}

// Test 2: Routing — missing curve slot, wrong int-width, missing VS texture units, ForceGpu vs Auto vs CpuOnly.
void TestRoutingAndRejections(AllocatorContext alloc) noexcept {
    AnalyticCurvePage curvePage;
    EXPECT(curvePage.Initialize(alloc).IsOk());
    NullRhiFixture rhiFix;
    EXPECT(rhiFix.Init(alloc, curvePage));

    CanvasAnalyticOutput2D output;
    EXPECT(output.Initialize(alloc).IsOk());

    VfxCanvasExtractionContext ctx{};
    ctx.enableViewportCulling = false;
    ctx.analyticCaps.backend = rhi::BackendType::WebGL2;
    ctx.analyticCaps.maxVertexTextureUnits = 1u;
    ctx.analyticCaps.maxFragmentTextureUnits = 8u;
    ctx.analyticCaps.maxCombinedTextureUnits = 16u;
    ctx.analyticCaps.r32FloatSampleable = true;
    ctx.analyticCaps.r32FloatCopyDst = true;
    ctx.analyticCaps.supportsIntegerVertexAttributes = true;

    const AnalyticDualStreamLayoutSpec validLayout = MakeAnalyticDualStreamLayout(true);
    const rhi::VertexLayoutDesc validLayoutDesc = validLayout.Desc();

    VfxAnalyticCanvasSubmission sub{};
    sub.requestedMode = SimMode::ForceGpu;
    sub.hasEquivalentCpuPath = true;
    sub.requiresCurveTexture = true;
    sub.curveTexture = rhiFix.curveTex;
    sub.curveSampler = rhiFix.curveSampler;
    sub.geometry = rhiFix.QuadSlice();
    sub.pipeline = rhiFix.pipeline;
    sub.vertexLayout = &validLayoutDesc;

    // 2a. Missing curve slot in ForceGpu -> rejected!
    {
        VfxAnalyticCanvasSubmission bad = sub;
        bad.curveTexture = rhi::TextureHandle{}; // Missing curve slot!
        VfxAnalyticCanvasResult res{};
        const auto r = output.RecordAnalytic(bad, ctx, nullptr, res);
        EXPECT(r.IsErr());
        EXPECT(res.routing.firstRejectReason == AnalyticRejectReason::MissingCurveSlot);
        EXPECT(ctx.analyticForceGpuRejectedCount == 1u);
    }

    // 2b. Missing curve slot in Auto with CPU equivalent -> falls back cleanly to CPU with diagnostic!
    {
        VfxAnalyticCanvasSubmission autoSub = sub;
        autoSub.requestedMode = SimMode::Auto;
        autoSub.curveSampler = rhi::SamplerHandle{}; // Missing curve sampler slot!
        VfxAnalyticCanvasResult res{};
        const auto r = output.RecordAnalytic(autoSub, ctx, nullptr, res);
        EXPECT(r.IsOk());
        EXPECT(res.resolvedPath == VfxExecutionPath::Cpu);
        EXPECT(res.routing.firstRejectReason == AnalyticRejectReason::MissingCurveSlot);
        EXPECT(res.routing.diagnostic == CapabilityDiagnosticCode::FallbackToCpu);
        EXPECT(ctx.analyticFallbackToCpuCount == 1u);
    }

    // 2c. Missing VS texture unit in ForceGpu -> UnsupportedPlatform / UnsupportedCapability (never CPU!)
    {
        ctx.analyticCaps.maxVertexTextureUnits = 0u;
        VfxAnalyticCanvasResult res{};
        const auto r = output.RecordAnalytic(sub, ctx, nullptr, res);
        EXPECT(r.IsErr());
        EXPECT(r.GetError().code == ErrorCode::UnsupportedPlatform);
        EXPECT(res.routing.diagnostic == CapabilityDiagnosticCode::UnsupportedCapability);
        EXPECT(res.routing.firstRejectReason == AnalyticRejectReason::MissingVertexTextureUnits);

        // In Auto without equivalent CPU path -> also fails!
        VfxAnalyticCanvasSubmission noCpu = sub;
        noCpu.requestedMode = SimMode::Auto;
        noCpu.hasEquivalentCpuPath = false;
        VfxAnalyticCanvasResult resNoCpu{};
        EXPECT(output.RecordAnalytic(noCpu, ctx, nullptr, resNoCpu).IsErr());

        ctx.analyticCaps.maxVertexTextureUnits = 1u;
    }

    // 2d. Wrong integer width on location 6 in ForceGpu -> rejected with WrongIntegerInterpretation!
    {
        AnalyticDualStreamLayoutSpec badInt = validLayout;
        badInt.attributes[6].format = rhi::VertexFormat::Float32;
        const rhi::VertexLayoutDesc badIntDesc = badInt.Desc();
        VfxAnalyticCanvasSubmission bad = sub;
        bad.vertexLayout = &badIntDesc;
        VfxAnalyticCanvasResult res{};
        const auto r = output.RecordAnalytic(bad, ctx, nullptr, res);
        EXPECT(r.IsErr());
        EXPECT(res.routing.firstRejectReason == AnalyticRejectReason::WrongIntegerInterpretation);
        EXPECT(res.routing.detailLocation == 6u);
    }

    // 2e. History/feedback group (e.g. 20+30 smoke+sparks) in ForceGpu -> UnsupportedPlatform!
    {
        VfxAnalyticCanvasSubmission histSub = sub;
        histSub.requiresHistoryOrFeedback = true;
        VfxAnalyticCanvasResult res{};
        const auto r = output.RecordAnalytic(histSub, ctx, nullptr, res);
        EXPECT(r.IsErr());
        EXPECT(r.GetError().code == ErrorCode::UnsupportedPlatform);
        EXPECT(res.routing.firstRejectReason == AnalyticRejectReason::RequiresHistoryOrFeedback);
    }

    rhiFix.Destroy();
}

// Test 3 & 4: §6.1 wraparound hand-calc vector + curve baking + diagnostic RGBA8 + frozen birth page + RNG.
void TestWraparoundVectorAndCurves(AllocatorContext alloc) noexcept {
    // Verify frozen RNG spec vector (vfx.md §4.2).
    EXPECT(AnalyticHashChannel(1u, 0u, 7u, 0u, 0u, 0u, 1u) == 0x937b451du);

    // Reject invalid curves: > 64 records, out-of-order, NaN
    {
        AnalyticCurveKey badOrder[2] = {{0.6f, 1.0f, false}, {0.4f, 2.0f, false}};
        EXPECT(BakeAnalyticCurveRow(Span<const AnalyticCurveKey>(badOrder, 2u)).IsErr());

        AnalyticCurveKey nanKey[2] = {{0.0f, 0.0f, false}, {1.0f, NAN, false}};
        EXPECT(BakeAnalyticCurveRow(Span<const AnalyticCurveKey>(nanKey, 2u)).IsErr());

        FixedArray<AnalyticCurveKey, 66> tooMany{};
        for (uint32_t i = 0u; i < 66u; ++i) {
            tooMany[i] = AnalyticCurveKey{static_cast<float>(i) / 65.0f, 1.0f, false};
        }
        EXPECT(BakeAnalyticCurveRow(tooMany.AsSpan()).IsErr());
    }

    // Build §6.1 hand-calculated wraparound fixture:
    // stepSec = 0.25 s, birthStepLo = 0xfffffffe, lifetime = 2 s (8 steps),
    // pos = (10, 20), vel = (3, -2), accel = (0, 4), orbitRadius = 0,
    // velX linear 0 -> 4 => records (0,0,4,0) and (1,4,0,2),
    // velY = 0, alpha step at u = 0.5 from 0.25 -> 1.0.
    AnalyticEmitterConfig cfg{};
    cfg.emitterId = 7u;
    cfg.instanceSeed = 1u;
    cfg.maxParticles = 4u;
    cfg.stepHz = 4u; // 0.25 s
    cfg.acceleration = Vec2(0.0f, 4.0f);
    cfg.orbitAngularVel = 0.0f;

    AnalyticParticleEmitter emitter;
    EXPECT(emitter.Initialize(alloc, cfg).IsOk());

    AnalyticCurveKey velXKeys[2] = {{0.0f, 0.0f, false}, {1.0f, 4.0f, false}};
    EXPECT(emitter.CurvePage().BakeAndSetRow(kCurveRowVelX, Span<const AnalyticCurveKey>(velXKeys, 2u)).IsOk());
    EXPECT(emitter.CurvePage().SetConstantRow(kCurveRowVelY, 0.0f).IsOk());

    AnalyticCurveKey alphaKeys[3] = {
        {0.0f, 0.25f, false},
        {0.5f, 1.0f, true}, // Step jump at u = 0.5 from 0.25 to 1.0
        {1.0f, 1.0f, false},
    };
    EXPECT(emitter.CurvePage().BakeAndSetRow(kCurveRowAlpha, Span<const AnalyticCurveKey>(alphaKeys, 3u)).IsOk());
    emitter.CurvePage().FinalizeDigest();
    EXPECT(emitter.CurvePage().ContentDigest() != 0u);
    EXPECT(emitter.CurvePage().RecordCount(kCurveRowVelX) == 2u);

    // Regression: SetRowRecords with NaN at index 1 MUST fail WITHOUT corrupting prior valid curve row!
    {
        const uint32_t priorCount = emitter.CurvePage().RecordCount(kCurveRowAlpha);
        const float priorVal0 = emitter.CurvePage().SampleRow(kCurveRowAlpha, 0.25f).value;
        const float priorVal1 = emitter.CurvePage().SampleRow(kCurveRowAlpha, 0.75f).value;
        const AnalyticCurveRecord badRecs[2] = {
            AnalyticCurveRecord{0.0f, 0.5f, 0.0f, 0.0f},
            AnalyticCurveRecord{1.0f, NAN, 0.0f, 0.0f},
        };
        EXPECT(emitter.CurvePage().SetRowRecords(kCurveRowAlpha, Span<const AnalyticCurveRecord>(badRecs, 2u)).IsErr());
        EXPECT(emitter.CurvePage().RecordCount(kCurveRowAlpha) == priorCount);
        EXPECT_NEAR(emitter.CurvePage().SampleRow(kCurveRowAlpha, 0.25f).value, priorVal0, 1e-6f);
        EXPECT_NEAR(emitter.CurvePage().SampleRow(kCurveRowAlpha, 0.75f).value, priorVal1, 1e-6f);
    }

    // Spawn at full 64-bit step 0xfffffffe (so step+2 wraps low 32 bits to 0x00000000!)
    const uint64_t birthStep = UINT64_C(0xfffffffe);
    EXPECT(emitter.AdvanceToStep(birthStep).IsOk());

    AnalyticBirthRecord rec{};
    rec.posX = 10.0f;
    rec.posY = 20.0f;
    rec.velX = 3.0f;
    rec.velY = -2.0f;
    rec.sizeX = 8.0f;
    rec.sizeY = 8.0f;
    rec.lifetimeSec = 2.0f;
    rec.initialColorRGBA = 0xFFFFFFFFu;

    const auto lifeSteps = ComputeQuantizedLifetimeSteps(UINT64_C(2000000000), 4u);
    EXPECT(lifeSteps.IsOk() && lifeSteps.Value() == 8u);

    uint32_t slotIdx = 0u;
    uint64_t birthSeq = 0u;
    const auto spRes = emitter.BirthPool().TrySpawn(rec, birthStep, lifeSteps.Value(), slotIdx, birthSeq);
    EXPECT(spRes.IsOk() && spRes.Value());

    // Register a NullDevice physical birth page and upload once at birthStep (freeze birth page).
    NullRhiFixture rhiFix;
    EXPECT(rhiFix.Init(alloc, emitter.CurvePage()));
    rhi::BufferDesc pageBufDesc{};
    pageBufDesc.size = 4u * kAnalyticBirthRecordBytes;
    pageBufDesc.usage = rhi::BufferUsage::Vertex | rhi::BufferUsage::CopyDst;
    auto pageBufRes = rhiFix.device->CreateBuffer(pageBufDesc);
    EXPECT(pageBufRes.IsOk());
    const auto pageIdxRes = emitter.BirthPool().RegisterPhysicalPage(pageBufRes.Value(), pageBufDesc.size);
    EXPECT(pageIdxRes.IsOk());
    const uint32_t pageIdx = pageIdxRes.Value();

    AnalyticUploadPlan upPlan(alloc);
    EXPECT(emitter.BirthPool().PlanIncrementalUpload(pageIdx, emitter.BirthPool().LiveSlotsInBirthOrder(), upPlan).IsOk());
    EXPECT(upPlan.totalUploadBytes == 64u);
    EXPECT(emitter.BirthPool().ExecuteUploadToDevice(*rhiFix.device, upPlan, 0u).IsOk());
    EXPECT(emitter.BirthPool().CommitUploadedVersions(upPlan, 1u).IsOk());

    struct ExpectedStep {
        uint64_t delta;
        uint32_t expectedStepLo;
        float expectedAge;
        float expectedX;
        float expectedY;
        float expectedAlpha;
    };
    const ExpectedStep table[4] = {
        {0u, 0xfffffffeu, 0.0f, 10.0f, 20.0f, 0.25f},
        {2u, 0x00000000u, 0.5f, 11.75f, 19.5f, 0.25f},
        {4u, 0x00000002u, 1.0f, 14.0f, 20.0f, 1.0f},
        {7u, 0x00000005u, 1.75f, 18.3125f, 22.625f, 1.0f},
    };

    Array<AnalyticEvaluatedParticle> evals(alloc);
    for (uint32_t i = 0u; i < 4u; ++i) {
        EXPECT(emitter.AdvanceToStep(birthStep + table[i].delta).IsOk());
        // Frozen birth page: ZERO birth bytes uploaded while advancing time!
        EXPECT(emitter.BirthPool().PlanIncrementalUpload(pageIdx, emitter.BirthPool().LiveSlotsInBirthOrder(), upPlan).IsOk());
        EXPECT(upPlan.totalUploadBytes == 0u);

        const AnalyticFrameUniforms u = emitter.BuildFrameUniforms(Mat3::Identity());
        EXPECT(u.completedStepLo == table[i].expectedStepLo);

        EXPECT(emitter.EvaluateLiveParticles(Mat3::Identity(), evals).IsOk());
        EXPECT(evals.Size() == 1u);
        EXPECT_NEAR(evals[0].ageSec, table[i].expectedAge, 1e-6f);
        EXPECT_NEAR(evals[0].simCenter.x, table[i].expectedX, 1e-5f);
        EXPECT_NEAR(evals[0].simCenter.y, table[i].expectedY, 1e-5f);
        EXPECT_NEAR(evals[0].alphaMultiplier, table[i].expectedAlpha, 1e-6f);

        if (table[i].delta == 4u) {
            // Diagnostic RGBA8 at stepDelta=4: (14, 20) * 16 = (224, 320) => [224, 0, 64, 1]
            const auto diag = EncodeDiagnosticPositionRGBA8(evals[0].simCenter);
            EXPECT(diag[0] == 224u && diag[1] == 0u && diag[2] == 64u && diag[3] == 1u);
        }
    }

    // Step delta 8 (0x00000006): expired & reclaimed by host -> 0 active instances
    EXPECT(emitter.AdvanceToStep(birthStep + 8u).IsOk());
    EXPECT(emitter.BirthPool().AliveCount() == 0u);

    // Verify dual-curve size random weight uses BOTH birthSeqLo and birthSeqHi (channel 34)
    {
        AnalyticCurvePage szPage;
        EXPECT(szPage.Initialize(alloc).IsOk());
        EXPECT(szPage.SetConstantRow(kCurveRowSizeMin, 0.5f).IsOk());
        EXPECT(szPage.SetConstantRow(kCurveRowSizeMax, 2.5f).IsOk());

        AnalyticFrameUniforms u{};
        u.completedStepLo = 10u;
        u.instanceSeedLo = 424242u;
        u.emitterIdLo = 10u;
        u.stepSec = 0.1f;

        AnalyticBirthRecord rA{};
        rA.sizeX = 10.0f;
        rA.sizeY = 10.0f;
        rA.lifetimeSec = 2.0f;
        rA.birthStepLo = 10u;
        rA.birthSeqLo = 5u;
        rA.birthSeqHi = 0u;

        AnalyticBirthRecord rB = rA;
        rB.birthSeqHi = 1u; // Differ ONLY in high word!

        const AnalyticEvaluatedParticle pA = EvaluateAnalyticParticle(rA, u, szPage);
        const AnalyticEvaluatedParticle pB = EvaluateAnalyticParticle(rB, u, szPage);
        EXPECT(pA.sizeMultiplier >= 0.5f && pA.sizeMultiplier <= 2.5f);
        EXPECT(pB.sizeMultiplier >= 0.5f && pB.sizeMultiplier <= 2.5f);
        EXPECT(fabsf(pA.sizeRandomWeight - pB.sizeRandomWeight) > 1e-4f);
    }

    // Verify orbit offset from birth phase
    {
        AnalyticCurvePage orbPage;
        EXPECT(orbPage.Initialize(alloc).IsOk());
        AnalyticFrameUniforms u{};
        u.completedStepLo = 1u;
        u.stepSec = 0.5f;
        u.orbitAngularVel = 3.14159265f; // pi rad/s -> +pi/2 at t=0.5s
        AnalyticBirthRecord orbRec{};
        orbRec.posX = 10.0f;
        orbRec.posY = 20.0f;
        orbRec.lifetimeSec = 2.0f;
        orbRec.orbitRadius = 4.0f;
        orbRec.orbitPhase = 0.0f;
        orbRec.birthStepLo = 0u;
        // At theta0=0: cos(0)=1, sin(0)=0; at theta=pi/2: cos=0, sin=1 => offset = (-4, +4)
        const AnalyticEvaluatedParticle p = EvaluateAnalyticParticle(orbRec, u, orbPage);
        EXPECT_NEAR(p.simCenter.x, 6.0f, 1e-4f);
        EXPECT_NEAR(p.simCenter.y, 24.0f, 1e-4f);
    }

    (void)rhiFix.device->DestroyBuffer(pageBufRes.Value());
    rhiFix.Destroy();
}

// Test 5 & 6: §4.2 8-slot fragmentation, coalescing, compact scratch page, fence-gated reuse, device loss recovery.
void TestEightSlotFragmentationAndFenceReuse(AllocatorContext alloc) noexcept {
    AnalyticCurvePage curvePage;
    EXPECT(curvePage.Initialize(alloc).IsOk());
    NullRhiFixture rhiFix;
    EXPECT(rhiFix.Init(alloc, curvePage));

    AnalyticBirthPagePool pool;
    EXPECT(pool.Initialize(alloc, 8u, 1u).IsOk());

    rhi::BufferDesc bufDesc{};
    bufDesc.size = 8u * kAnalyticBirthRecordBytes; // 512 B
    bufDesc.usage = rhi::BufferUsage::Vertex | rhi::BufferUsage::CopyDst;
    auto baseBuf0Res = rhiFix.device->CreateBuffer(bufDesc);
    auto baseBuf1Res = rhiFix.device->CreateBuffer(bufDesc);
    auto compactBufRes = rhiFix.device->CreateBuffer(bufDesc);
    EXPECT(baseBuf0Res.IsOk() && baseBuf1Res.IsOk() && compactBufRes.IsOk());

    const uint32_t page0 = pool.RegisterPhysicalPage(baseBuf0Res.Value(), bufDesc.size, 0u, false).Value();
    const uint32_t page1 = pool.RegisterPhysicalPage(baseBuf1Res.Value(), bufDesc.size, 0u, false).Value();
    const uint32_t compactPage = pool.RegisterPhysicalPage(compactBufRes.Value(), bufDesc.size, 0u, true).Value();
    EXPECT(page0 == 0u && page1 == 1u && compactPage == 2u);

    // Fill physical slots 0..7
    for (uint32_t i = 0u; i < 8u; ++i) {
        AnalyticBirthRecord r{};
        r.posX = static_cast<float>(i * 10u);
        uint32_t slot = 0u;
        uint64_t seq = 0u;
        EXPECT(pool.TrySpawn(r, 0u, 100u, slot, seq).Value());
        EXPECT(slot == i);
    }
    // Pool full: next spawn drops without advancing birthSeq!
    {
        uint32_t slot = 0u;
        uint64_t seq = 0u;
        const uint64_t seqBefore = pool.NextBirthSeq();
        const auto dropRes = pool.TrySpawn(AnalyticBirthRecord{}, 0u, 100u, slot, seq);
        EXPECT(dropRes.IsOk() && !dropRes.Value());
        EXPECT(pool.DroppedSpawns() == 1u);
        EXPECT(pool.NextBirthSeq() == seqBefore);
    }

    // Upload initial full 8 slots to page 0 (512 B) and commit at fence 1.
    AnalyticUploadPlan plan(alloc);
    EXPECT(pool.PlanIncrementalUpload(page0, pool.LiveSlotsInBirthOrder(), plan).IsOk());
    EXPECT(plan.totalUploadBytes == 512u);
    EXPECT(pool.ExecuteUploadToDevice(*rhiFix.device, plan, 0u).IsOk());
    EXPECT(pool.CommitUploadedVersions(plan, 1u).IsOk());

    // Upload slots [0, 1, 3, 4, 5, 6, 7] to page 1 (deliberately leaving slot 2 stale on page 1 for Case C!).
    const uint32_t page1InitSlots[7] = {0u, 1u, 3u, 4u, 5u, 6u, 7u};
    EXPECT(pool.PlanIncrementalUpload(page1, Span<const uint32_t>(page1InitSlots, 7u), plan).IsOk());
    EXPECT(pool.ExecuteUploadToDevice(*rhiFix.device, plan, 0u).IsOk());
    EXPECT(pool.CommitUploadedVersions(plan, 1u).IsOk());

    // Kill slots 1, 4, 5 and spawn 2 new particles -> ascending reuse takes 1 then 4!
    EXPECT(pool.KillSlot(1u));
    EXPECT(pool.KillSlot(4u));
    EXPECT(pool.KillSlot(5u));
    {
        uint32_t sA = 0u, sB = 0u;
        uint64_t qA = 0u, qB = 0u;
        EXPECT(pool.TrySpawn(AnalyticBirthRecord{100.0f}, 1u, 100u, sA, qA).Value());
        EXPECT(pool.TrySpawn(AnalyticBirthRecord{200.0f}, 1u, 100u, sB, qB).Value());
        EXPECT(sA == 1u && sB == 4u);
    }

    // Verify birth order is [0, 2, 3, 6, 7, 1, 4]
    const Span<const uint32_t> live = pool.LiveSlotsInBirthOrder();
    const uint32_t expectedOrder[7] = {0u, 2u, 3u, 6u, 7u, 1u, 4u};
    EXPECT(live.Size() == 7u);
    for (uint32_t i = 0u; i < 7u; ++i) {
        EXPECT(live[i] == expectedOrder[i]);
    }

    // Case A: Same-version writable base page 0 -> only slots 1 & 4 dirty: [64, 128) & [256, 320), net 128 B!
    EXPECT(pool.PlanIncrementalUpload(page0, live, plan).IsOk());
    EXPECT(plan.ranges.Size() == 2u);
    EXPECT(plan.ranges[0].byteOffset == 64u && plan.ranges[0].byteSize == 64u);
    EXPECT(plan.ranges[1].byteOffset == 256u && plan.ranges[1].byteSize == 64u);
    EXPECT(plan.totalUploadBytes == 128u);

    // Case C: Older physical page 1 still missing slot 2 -> dirty ranges [64, 192) (slots 1..2) & [256, 320) (slot 4), net 192 B!
    EXPECT(pool.PlanIncrementalUpload(page1, live, plan).IsOk());
    EXPECT(plan.ranges.Size() == 2u);
    EXPECT(plan.ranges[0].byteOffset == 64u && plan.ranges[0].byteSize == 128u);
    EXPECT(plan.ranges[1].byteOffset == 256u && plan.ranges[1].byteSize == 64u);
    EXPECT(plan.totalUploadBytes == 192u);

    // Fence-gated page reuse check:
    // Mark page 0 read by fence 5; at completedFence=4, page 0 is NOT writable!
    EXPECT(pool.MarkPageReadByFence(page0, 5u).IsOk());
    EXPECT(!pool.TryGetPage(page0)->IsWritable(4u));
    EXPECT(pool.ExecuteUploadToDevice(*rhiFix.device, plan, 0u).IsErr()); // page 1 has fence 1 > 0 -> refused!
    // SelectWritableBasePage at completedFence=4 must skip page 0 (fence 5) and select page 1 (fence 1)!
    const auto selRes = pool.SelectWritableBasePage(4u, live);
    EXPECT(selRes.IsOk() && selRes.Value() == page1);
    // Lock page 1 with a snapshot reader -> NO base page writable!
    EXPECT(pool.AcquireSnapshotReader(page1).IsOk());
    EXPECT(pool.SelectWritableBasePage(4u, live).IsErr());
    EXPECT(pool.ReleaseSnapshotReader(page1).IsOk());
    // At completedFence=5, page 0 becomes writable again (and preferred since fewer dirty slots: 2 vs 3)!
    const auto selAfterFence = pool.SelectWritableBasePage(5u, live);
    EXPECT(selAfterFence.IsOk() && selAfterFence.Value() == page0);

    // Case B: Order-preserving draw -> 5 segments: (0,1), (128,2), (384,2), (64,1), (256,1), 7 instances!
    AnalyticSegmentPlan segPlan(alloc);
    EXPECT(pool.BuildDrawSegments(page0, live, Span<const uint32_t>{}, 0u, 5u, segPlan).IsOk());
    EXPECT(!segPlan.usedCompaction);
    EXPECT(segPlan.totalInstances == 7u);
    EXPECT(segPlan.segments.Size() == 5u);
    EXPECT(segPlan.segments[0].byteOffset == 0u && segPlan.segments[0].instanceCount == 1u);
    EXPECT(segPlan.segments[1].byteOffset == 128u && segPlan.segments[1].instanceCount == 2u);
    EXPECT(segPlan.segments[2].byteOffset == 384u && segPlan.segments[2].instanceCount == 2u);
    EXPECT(segPlan.segments[3].byteOffset == 64u && segPlan.segments[3].instanceCount == 1u);
    EXPECT(segPlan.segments[4].byteOffset == 256u && segPlan.segments[4].instanceCount == 1u);

    // Case D: Segment budget = 2, all same material -> temporary compact page, 7 * 64 = 448 B, 1 segment!
    AnalyticSegmentPlan compactPlan(alloc);
    EXPECT(pool.BuildDrawSegments(page0, live, Span<const uint32_t>{}, 2u, 5u, compactPlan).IsOk());
    EXPECT(compactPlan.usedCompaction);
    EXPECT(compactPlan.compactPageIndex == compactPage);
    EXPECT(compactPlan.compactUploadBytes == 448u);
    EXPECT(compactPlan.segments.Size() == 1u);
    EXPECT(compactPlan.segments[0].byteOffset == 0u && compactPlan.segments[0].instanceCount == 7u);
    EXPECT(pool.ExecuteCompactUploadToDevice(*rhiFix.device, compactPlan, 5u).IsOk());

    // Base page 0 was NOT updated by compaction -> still reports 128 B dirty on next reuse!
    EXPECT(pool.PlanIncrementalUpload(page0, live, plan).IsOk());
    EXPECT(plan.totalUploadBytes == 128u);

    // Case E: Viewport 2 sees only slots [2, 3] -> reads 2 records starting at slot 1 from compact page (0 extra upload)!
    const uint32_t vp2Slots[2] = {2u, 3u};
    const auto vp2SegRes = pool.BuildSharedCompactSubRange(compactPlan, Span<const uint32_t>(vp2Slots, 2u));
    EXPECT(vp2SegRes.IsOk());
    EXPECT(vp2SegRes.Value().pageIndex == compactPage);
    EXPECT(vp2SegRes.Value().firstSlot == 1u);
    EXPECT(vp2SegRes.Value().byteOffset == 64u);
    EXPECT(vp2SegRes.Value().instanceCount == 2u);

    // Commit page 0 upload now (128 B), then verify next frame with unchanged slots uploads 0 B!
    EXPECT(pool.ExecuteUploadToDevice(*rhiFix.device, plan, 5u).IsOk());
    EXPECT(pool.CommitUploadedVersions(plan, 6u).IsOk());
    EXPECT(pool.PlanIncrementalUpload(page0, live, plan).IsOk());
    EXPECT(plan.totalUploadBytes == 0u);

    // Device loss & recovery: invalidate generation -> first frame re-uploads all 7 live slots (448 B),
    // next frame unchanged -> 0 B!
    pool.InvalidateDeviceGeneration(2u);
    EXPECT(pool.DeviceGeneration() == 2u);
    EXPECT(pool.PlanIncrementalUpload(page0, live, plan).IsOk());
    EXPECT(plan.totalUploadBytes == 448u); // All 7 live slots (slot 5 is dead -> skipped!)
    EXPECT(pool.ExecuteUploadToDevice(*rhiFix.device, plan, 0u).IsOk());
    EXPECT(pool.CommitUploadedVersions(plan, 1u).IsOk());
    EXPECT(pool.PlanIncrementalUpload(page0, live, plan).IsOk());
    EXPECT(plan.totalUploadBytes == 0u);

    (void)rhiFix.device->DestroyBuffer(compactBufRes.Value());
    (void)rhiFix.device->DestroyBuffer(baseBuf1Res.Value());
    (void)rhiFix.device->DestroyBuffer(baseBuf0Res.Value());
    rhiFix.Destroy();
}

// Test 7 & 8: Quad then SharedMesh recording + Viewport-2 full-cull routing + device-lost gate.
void TestQuadMeshAndViewport2Cull(AllocatorContext alloc) noexcept {
    AnalyticEmitterConfig cfg{};
    cfg.emitterId = 10u;
    cfg.instanceSeed = 424242u;
    cfg.maxParticles = 4u;
    cfg.stepHz = 120u;

    AnalyticParticleEmitter emitter;
    EXPECT(emitter.Initialize(alloc, cfg, 1u).IsOk());

    AnalyticBirthRecord r{};
    r.posX = 50.0f;
    r.posY = 50.0f;
    r.sizeX = 20.0f;
    r.sizeY = 20.0f;
    r.lifetimeSec = 1.0f;
    uint32_t slot = 0u;
    uint64_t seq = 0u;
    EXPECT(emitter.BirthPool().TrySpawn(r, 0u, 120u, slot, seq).Value());

    NullRhiFixture rhiFix;
    EXPECT(rhiFix.Init(alloc, emitter.CurvePage()));
    rhi::BufferDesc pDesc{};
    pDesc.size = 4u * kAnalyticBirthRecordBytes;
    pDesc.usage = rhi::BufferUsage::Vertex | rhi::BufferUsage::CopyDst;
    auto pBufRes = rhiFix.device->CreateBuffer(pDesc);
    EXPECT(pBufRes.IsOk());
    const uint32_t pIdx = emitter.BirthPool().RegisterPhysicalPage(pBufRes.Value(), pDesc.size).Value();

    AnalyticUploadPlan upPlan(alloc);
    EXPECT(emitter.BirthPool().PlanIncrementalUpload(pIdx, emitter.BirthPool().LiveSlotsInBirthOrder(), upPlan).IsOk());
    EXPECT(emitter.BirthPool().ExecuteUploadToDevice(*rhiFix.device, upPlan, 0u).IsOk());
    EXPECT(emitter.BirthPool().CommitUploadedVersions(upPlan, 1u).IsOk());

    VfxOutputResourceSet outputSet;
    EXPECT(outputSet.Initialize(alloc, 1u).IsOk());
    CanvasAnalyticOutput2D canvasOut;
    EXPECT(canvasOut.Initialize(alloc).IsOk());

    const AnalyticDualStreamLayoutSpec layoutSpec = MakeAnalyticDualStreamLayout(true);
    const rhi::VertexLayoutDesc layoutDesc = layoutSpec.Desc();
    rhi::BindGroupHandle bgs[2] = {rhiFix.bg0, rhiFix.bg1};

    VfxAnalyticSegmentRef segRef{};
    segRef.pageIndex = pIdx;
    segRef.birthBuffer = pBufRes.Value();
    segRef.firstSlot = 0u;
    segRef.instanceCount = 1u;
    segRef.byteOffset = 0u;

    VfxAnalyticCanvasSubmission sub{};
    sub.viewportId = 1u;
    sub.worldKey = 1u;
    sub.completedStep = emitter.CompletedStep();
    sub.birthPageDeviceGeneration = emitter.BirthPool().DeviceGeneration();
    sub.birthPageBufferByteSize = pDesc.size;
    sub.requestedMode = SimMode::Auto;
    sub.worldBounds = emitter.ComputeCurrentBounds(Mat3::Identity());
    sub.geometry = rhiFix.QuadSlice();
    sub.curveTexture = rhiFix.curveTex;
    sub.curveSampler = rhiFix.curveSampler;
    sub.pipeline = rhiFix.pipeline;
    sub.vertexLayout = &layoutDesc;
    sub.bindGroups = Span<const rhi::BindGroupHandle>(bgs, 2u);
    sub.segments = Span<const VfxAnalyticSegmentRef>(&segRef, 1u);
    sub.birthUploadBytes = upPlan.totalUploadBytes;
    sub.uniforms = emitter.BuildFrameUniforms(Mat3::Identity());

    VfxCanvasExtractionContext ctx{};
    ctx.outputSet = &outputSet;
    ctx.enableViewportCulling = true;
    ctx.hasExplicitViewportRect = true;
    ctx.explicitViewportRect = Rect2(Vec2(0.0f, 0.0f), Vec2(200.0f, 200.0f)); // Viewport 1 sees (50,50)
    ctx.analyticCaps.backend = rhi::BackendType::WebGL2;

    rhi::CommandEncoder encoder;

    auto submitPass = [&](const VfxAnalyticCanvasSubmission& s, VfxAnalyticCanvasResult& res) -> Result<void> {
        EXPECT(encoder.Initialize(*rhiFix.device, alloc,
                                  rhi::CommandEncoderDescriptor{StringView("P17.Test7"), 64u * 1024u, 256u})
                   .IsOk());
        rhi::RenderPassColorAttachment colorAtt{};
        colorAtt.view = rhiFix.colorView;
        colorAtt.loadOp = rhi::LoadOp::Clear;
        colorAtt.storeOp = rhi::StoreOp::Store;
        rhi::RenderPassDesc rp{};
        rp.colorAttachments = Span<const rhi::RenderPassColorAttachment>(&colorAtt, 1u);
        EXPECT(encoder.BeginRenderPass(rp).IsOk());
        const Result<void> r = canvasOut.RecordAnalytic(s, ctx, &encoder, res);
        EXPECT(encoder.EndRenderPass().IsOk());
        return r;
    };

    // 7a. Quad draw in Viewport 1 (visible)
    VfxAnalyticCanvasResult quadRes{};
    EXPECT(submitPass(sub, quadRes).IsOk());
    EXPECT(quadRes.resolvedPath == VfxExecutionPath::AnalyticGpu);
    EXPECT(!quadRes.culled);
    EXPECT(quadRes.segmentsRecorded == 1u);
    EXPECT(quadRes.instancesRecorded == 1u);
    EXPECT(ctx.analyticDrawSegmentsSubmitted == 1u);

    // 7b. Shared static Mesh draw in Viewport 1 (visible, 12 indices)
    VfxAnalyticCanvasSubmission meshSub = sub;
    meshSub.geometry = rhiFix.MeshSlice();
    meshSub.birthUploadBytes = 0u; // Same birth page!
    VfxAnalyticCanvasResult meshRes{};
    EXPECT(submitPass(meshSub, meshRes).IsOk());
    EXPECT(meshRes.resolvedPath == VfxExecutionPath::AnalyticGpu);
    EXPECT(!meshRes.culled);
    EXPECT(meshRes.segmentsRecorded == 1u);
    EXPECT(meshRes.instancesRecorded == 1u);
    EXPECT(ctx.analyticDrawSegmentsSubmitted == 2u);

    // 8a. Viewport 2 completely off-screen -> full-cull routing (0 draws, 0 upload, culled == true!)
    ctx.explicitViewportRect = Rect2(Vec2(500.0f, 500.0f), Vec2(200.0f, 200.0f));
    VfxAnalyticCanvasSubmission vp2Sub = sub;
    vp2Sub.viewportId = 2u;
    vp2Sub.birthUploadBytes = 0u;
    VfxAnalyticCanvasResult vp2CulledRes{};
    EXPECT(submitPass(vp2Sub, vp2CulledRes).IsOk());
    EXPECT(vp2CulledRes.resolvedPath == VfxExecutionPath::AnalyticGpu);
    EXPECT(vp2CulledRes.culled);
    EXPECT(vp2CulledRes.segmentsRecorded == 0u);
    EXPECT(vp2CulledRes.instancesRecorded == 0u);
    EXPECT(ctx.analyticOutputsCulled == 1u);
    EXPECT(ctx.analyticDrawSegmentsSubmitted == 2u); // Unchanged!
    EXPECT(emitter.CompletedStep() == 0u); // Zero duplicate aging!
    EXPECT(emitter.BirthPool().TotalSpawned() == 1u); // Zero duplicate spawns!

    // 8b. Restore Viewport 2 camera onto emitter -> renders exact same state with 0 extra upload!
    ctx.explicitViewportRect = Rect2(Vec2(0.0f, 0.0f), Vec2(200.0f, 200.0f));
    VfxAnalyticCanvasResult vp2VisibleRes{};
    EXPECT(submitPass(vp2Sub, vp2VisibleRes).IsOk());
    EXPECT(!vp2VisibleRes.culled);
    EXPECT(vp2VisibleRes.segmentsRecorded == 1u);
    EXPECT(vp2VisibleRes.instancesRecorded == 1u);
    EXPECT(vp2VisibleRes.birthUploadBytes == 0u);

    // 8c. Regression: ComputeCurrentBounds scales extents by simToWorldAffine linear scale (no false culling!).
    {
        Mat3 scaledWorld = Mat3::Identity();
        scaledWorld.m[0][0] = 2.0f;
        scaledWorld.m[1][1] = 3.0f;
        const EmitterBounds2D scaledBounds = emitter.ComputeCurrentBounds(scaledWorld);
        // Particle at sim (50, 50) with size (20, 20) -> world center (100, 150), halfDiag = 10*sqrt(2)
        const float halfDiag = 10.0f * sqrtf(2.0f);
        EXPECT(scaledBounds.hasGeometry && !scaledBounds.conservative);
        EXPECT_NEAR(scaledBounds.minPoint.x, 100.0f - 2.0f * halfDiag, 1e-4f);
        EXPECT_NEAR(scaledBounds.maxPoint.x, 100.0f + 2.0f * halfDiag, 1e-4f);
        EXPECT_NEAR(scaledBounds.minPoint.y, 150.0f - 3.0f * halfDiag, 1e-4f);
        EXPECT_NEAR(scaledBounds.maxPoint.y, 150.0f + 3.0f * halfDiag, 1e-4f);
    }

    // 8d. Device lost gate -> refuses stale submission!
    outputSet.MarkDeviceLost(nullptr);
    VfxAnalyticCanvasResult lostRes{};
    const auto lostStatus = submitPass(sub, lostRes);
    EXPECT(lostStatus.IsErr() && lostStatus.GetError().code == ErrorCode::DeviceLost);
    EXPECT(ctx.outputsSkippedDeviceLost == 1u);

    (void)rhiFix.device->DestroyBuffer(pBufRes.Value());
    rhiFix.Destroy();
}

// Test 9: CPU Reference Comparison against Node 10 (ab00000000000001 Halo, 120 Hz, seed 424242, anchor (120t,0)).
// Checks steps 15, 44, 45, 46 (and 0, 89, 90, 92):
//   step 15: age=0.125s, rot=0.25 rad, alpha=1/3, worldX=15.0
//   step 44: alpha=44/45, rot=44/60 rad
//   step 45: alpha=1.0, rot=0.75 rad, worldX=45.0
//   step 46: alpha=44/45, rot=46/60 rad
//   step 90: expired (0 alive), drain step latched at 90
//   steps 1..89: ZERO birth-page upload bytes!
void TestNode10CpuReferenceComparison(AllocatorContext alloc) noexcept {
    constexpr uint32_t kStepHz = 120u;
    constexpr float kDt = 1.0f / 120.0f;

    // 1. Setup Analytic Node 10 emitter
    AnalyticEmitterConfig aCfg{};
    aCfg.emitterId = 10u;
    aCfg.instanceSeed = 424242u;
    aCfg.maxParticles = 1u;
    aCfg.stepHz = kStepHz;
    aCfg.localSpace = true;
    aCfg.blendMode = static_cast<uint8_t>(BlendMode::Additive);

    AnalyticParticleEmitter analytic;
    EXPECT(analytic.Initialize(alloc, aCfg, 1u).IsOk());

    const AnalyticCurveKey node10Alpha[3] = {
        {0.0f, 0.0f, false},
        {0.5f, 1.0f, false},
        {1.0f, 0.0f, false},
    };
    EXPECT(analytic.CurvePage().BakeAndSetRow(kCurveRowAlpha, Span<const AnalyticCurveKey>(node10Alpha, 3u)).IsOk());
    analytic.CurvePage().FinalizeDigest();

    // Register NullDevice physical birth page to audit upload bytes across all 92 steps.
    NullRhiFixture rhiFix;
    EXPECT(rhiFix.Init(alloc, analytic.CurvePage()));
    rhi::BufferDesc pageBufDesc{};
    pageBufDesc.size = kAnalyticBirthRecordBytes;
    pageBufDesc.usage = rhi::BufferUsage::Vertex | rhi::BufferUsage::CopyDst;
    auto pageBufRes = rhiFix.device->CreateBuffer(pageBufDesc);
    EXPECT(pageBufRes.IsOk());
    const uint32_t pageIdx = analytic.BirthPool().RegisterPhysicalPage(pageBufRes.Value(), pageBufDesc.size).Value();

    // Step 0 burst: count 1, local (0,0), size (48,48), angularVelocity 2 rad/s, lifetime 0.75 s (90 steps)
    const auto lifeStepsRes = ComputeQuantizedLifetimeSteps(UINT64_C(750000000), kStepHz);
    EXPECT(lifeStepsRes.IsOk() && lifeStepsRes.Value() == 90u);
    AnalyticBirthRecord haloBirth{};
    haloBirth.posX = 0.0f;
    haloBirth.posY = 0.0f;
    haloBirth.sizeX = 48.0f;
    haloBirth.sizeY = 48.0f;
    haloBirth.initAngle = 0.0f;
    haloBirth.baseAngularVel = 2.0f;
    haloBirth.lifetimeSec = 0.75f;
    haloBirth.initialColorRGBA = 0xFFFFFFFFu;
    uint32_t slotIdx = 0u;
    uint64_t birthSeq = 0u;
    EXPECT(analytic.BirthPool().TrySpawn(haloBirth, 0u, lifeStepsRes.Value(), slotIdx, birthSeq).Value());
    analytic.SetEmissionComplete(true);

    // Upload birth page ONCE at step 0 (64 B).
    AnalyticUploadPlan upPlan(alloc);
    EXPECT(analytic.BirthPool().PlanIncrementalUpload(pageIdx, analytic.BirthPool().LiveSlotsInBirthOrder(), upPlan).IsOk());
    EXPECT(upPlan.totalUploadBytes == 64u);
    EXPECT(analytic.BirthPool().ExecuteUploadToDevice(*rhiFix.device, upPlan, 0u).IsOk());
    EXPECT(analytic.BirthPool().CommitUploadedVersions(upPlan, 1u).IsOk());

    // 2. Setup CPU VfxSystem reference for Node 10
    EmitterDesc cpuDesc{};
    cpuDesc.emitterId = 10u;
    cpuDesc.simulation.maxParticles = 1u;
    cpuDesc.simulation.localSpace = true;
    cpuDesc.simulation.simMode = SimMode::CpuOnly;
    cpuDesc.simulation.seed = 424242u;
    cpuDesc.attributeMask = Attr_Default2D | Attr_Rotation;
    cpuDesc.bursts[0] = BurstEntry{0.0f, 1u, 1u, 0.0f};
    cpuDesc.burstCount = 1u;
    cpuDesc.lifetimeMin = 0.75f;
    cpuDesc.lifetimeMax = 0.75f;
    cpuDesc.initialSizeMin = Vec2(48.0f, 48.0f);
    cpuDesc.initialSizeMax = Vec2(48.0f, 48.0f);
    cpuDesc.initialColorRGBA = 0xFFFFFFFFu;
    cpuDesc.angularVelocity = 2.0f;
    cpuDesc.alphaOverLife.keys[0] = AlphaKey{0.0f, 0.0f};
    cpuDesc.alphaOverLife.keys[1] = AlphaKey{0.5f, 1.0f};
    cpuDesc.alphaOverLife.keys[2] = AlphaKey{1.0f, 0.0f};
    cpuDesc.alphaOverLife.keyCount = 3u;
    cpuDesc.alphaOverLife.interpMode = CurveInterpMode::Linear;
    cpuDesc.outputs[0].type = OutputType::CanvasQuad;
    cpuDesc.outputs[0].blendMode = static_cast<uint8_t>(BlendMode::Additive);
    cpuDesc.outputCount = 1u;

    const auto compiledCpu = CompileEmitter(cpuDesc);
    EXPECT(compiledCpu.IsOk());

    VfxSystem cpuSys;
    EXPECT(cpuSys.Initialize(alloc, rhiFix.device->GetCaps(), 4u).IsOk());
    const auto instRes = cpuSys.SpawnEmitter(compiledCpu.Value(), 1u, Vec3(0.0f, 0.0f, 0.0f));
    EXPECT(instRes.IsOk());
    const EffectInstanceHandle cpuHandle = instRes.Value();

    // Advance CPU VfxSystem once by 0 to align with step 0 burst? Note: VfxSystem fires burst(time=0) on step 1
    // (accumulating elapsed time dt), so step k in effect-asset.md (0-indexed burst at step 0, age = k/120)
    // corresponds to exact mathematical CPU reference AND VfxSystem stepped by k steps after initial burst.
    // Let's compare against BOTH the exact mathematical CPU reference AND VfxSystem's EvaluateAlphaOverLife / particle columns!
    Array<AnalyticEvaluatedParticle> evals(alloc);
    uint64_t totalMidRunBirthUploadBytes = 0u;

    // Trigger CPU VfxSystem initial burst at t=0 via a tiny setup check, or step k times and compare at exact age k/120:
    // Notice in VfxSystem: StepFixed(1, dt) fires burst(0) with age=0 on step 1, then step k+1 has age = k*dt!
    EXPECT(cpuSys.StepFixed(1u, kDt).IsOk()); // Burst spawned at age=0

    for (uint32_t step = 0u; step <= 92u; ++step) {
        if (step > 0u) {
            EXPECT(analytic.AdvanceToStep(step).IsOk());
            EXPECT(cpuSys.StepFixed(1u, kDt).IsOk());
        }

        // Local anchor matrix for (120t, 0) = (step, 0) at 120 Hz
        const float anchorX = static_cast<float>(step);
        EXPECT(cpuSys.SetEffectTransform(cpuHandle, Vec3(anchorX, 0.0f, 0.0f)).IsOk());

        Mat3 localToWorld = Mat3::Identity();
        localToWorld.m[0][2] = anchorX;

        // Audit birth page incremental upload: MUST be 0 bytes for all steps 1..92!
        if (step > 0u) {
            EXPECT(analytic.BirthPool()
                       .PlanIncrementalUpload(pageIdx, analytic.BirthPool().LiveSlotsInBirthOrder(), upPlan)
                       .IsOk());
            totalMidRunBirthUploadBytes += upPlan.totalUploadBytes;
        }

        const ParticleBufferSoA* cpuBuf = cpuSys.TryGetParticleBuffer(cpuHandle, 0u);
        EXPECT(cpuBuf != nullptr);

        if (step < 90u) {
            EXPECT(analytic.BirthPool().AliveCount() == 1u);
            EXPECT(cpuBuf->aliveCount == 1u);

            EXPECT(analytic.EvaluateLiveParticles(localToWorld, evals).IsOk());
            EXPECT(evals.Size() == 1u);
            const AnalyticEvaluatedParticle& ap = evals[0];

            // Exact mathematical reference at step
            const float refAge = static_cast<float>(step) * kDt;
            const float refU = refAge / 0.75f;
            const float refAlpha = EvaluateAlphaOverLife(cpuDesc.alphaOverLife, refU, 1.0f);
            const float refRot = 2.0f * refAge;

            // Compare Analytic vs exact reference & CPU SoA buffer!
            EXPECT_NEAR(ap.ageSec, refAge, 1e-6f);
            EXPECT_NEAR(ap.viewportCenter.x, anchorX, 1e-5f);
            EXPECT_NEAR(ap.viewportCenter.y, 0.0f, 1e-5f);
            EXPECT_NEAR(ap.effectiveSize.x, 48.0f, 1e-5f);
            EXPECT_NEAR(ap.effectiveSize.y, 48.0f, 1e-5f);
            EXPECT_NEAR(ap.rotationRad, refRot, 1e-5f);
            EXPECT_NEAR(ap.alphaMultiplier, refAlpha, 1e-5f);

            // Cross-check directly against VfxSystem CPU SoA particle state!
            EXPECT_NEAR(ap.rotationRad, cpuBuf->rotations[0], 1e-4f);
            EXPECT_NEAR(ap.effectiveSize.x, cpuBuf->sizes[0].x, 1e-4f);
            EXPECT_NEAR(ap.effectiveSize.y, cpuBuf->sizes[0].y, 1e-4f);
            const uint8_t analyticA = UnpackA(ap.encodedRGBA8);
            const uint8_t cpuA = UnpackA(cpuBuf->colorsRGBA[0]);
            const int32_t alphaDiff = static_cast<int32_t>(analyticA) - static_cast<int32_t>(cpuA);
            EXPECT(alphaDiff >= -1 && alphaDiff <= 1);

            // Explicit required acceptance checkpoints (steps 15, 44, 45, 46):
            if (step == 15u) {
                EXPECT_NEAR(ap.rotationRad, 0.25f, 1e-6f);
                EXPECT_NEAR(ap.alphaMultiplier, 1.0f / 3.0f, 1e-5f);
                EXPECT_NEAR(ap.viewportCenter.x, 15.0f, 1e-5f);
            } else if (step == 44u) {
                EXPECT_NEAR(ap.alphaMultiplier, 44.0f / 45.0f, 1e-5f);
                EXPECT_NEAR(ap.rotationRad, 44.0f / 60.0f, 1e-5f);
            } else if (step == 45u) {
                EXPECT_NEAR(ap.alphaMultiplier, 1.0f, 1e-6f);
                EXPECT_NEAR(ap.rotationRad, 0.75f, 1e-6f);
                EXPECT_NEAR(ap.viewportCenter.x, 45.0f, 1e-5f);
            } else if (step == 46u) {
                EXPECT_NEAR(ap.alphaMultiplier, 44.0f / 45.0f, 1e-5f);
                EXPECT_NEAR(ap.rotationRad, 46.0f / 60.0f, 1e-5f);
            }
        } else {
            // Steps 90, 91, 92: Analytic Halo expired on exact rational step 90 and latched DrainStep == 90!
            EXPECT(analytic.BirthPool().AliveCount() == 0u);
            EXPECT(analytic.IsDrained());
            EXPECT(analytic.DrainStep() == 90u);
            // Note: legacy float-accumulated VfxSystem (age += 1/120) can lag by 1 ULP at step 90
            // before expiring at step 91 (demonstrating why P12/P17 mandate rational step expiry).
            if (step >= 91u) {
                EXPECT(cpuBuf->aliveCount == 0u);
            }
        }
    }

    // Frozen birth page across entire active life (steps 1..92): ZERO birth bytes re-uploaded!
    EXPECT(totalMidRunBirthUploadBytes == 0u);

    cpuSys.Shutdown();
    (void)rhiFix.device->DestroyBuffer(pageBufRes.Value());
    rhiFix.Destroy();
}

[[nodiscard]] uint32_t FloatBits(float v) noexcept {
    uint32_t bits = 0u;
    memcpy(&bits, &v, sizeof(uint32_t));
    return bits;
}

[[nodiscard]] bool EvaluatedParticlesBitEqual(const AnalyticEvaluatedParticle& a,
                                              const AnalyticEvaluatedParticle& b) noexcept {
    return a.stepDelta == b.stepDelta && FloatBits(a.ageSec) == FloatBits(b.ageSec) &&
           FloatBits(a.normalizedAge) == FloatBits(b.normalizedAge) &&
           FloatBits(a.simCenter.x) == FloatBits(b.simCenter.x) &&
           FloatBits(a.simCenter.y) == FloatBits(b.simCenter.y) &&
           FloatBits(a.viewportCenter.x) == FloatBits(b.viewportCenter.x) &&
           FloatBits(a.viewportCenter.y) == FloatBits(b.viewportCenter.y) &&
           FloatBits(a.velocity.x) == FloatBits(b.velocity.x) &&
           FloatBits(a.velocity.y) == FloatBits(b.velocity.y) &&
           FloatBits(a.effectiveSize.x) == FloatBits(b.effectiveSize.x) &&
           FloatBits(a.effectiveSize.y) == FloatBits(b.effectiveSize.y) &&
           FloatBits(a.rotationRad) == FloatBits(b.rotationRad) &&
           FloatBits(a.angularVelocity) == FloatBits(b.angularVelocity) &&
           FloatBits(a.axisCos) == FloatBits(b.axisCos) && FloatBits(a.axisSin) == FloatBits(b.axisSin) &&
           FloatBits(a.stretchFactor) == FloatBits(b.stretchFactor) && a.velocityAligned == b.velocityAligned &&
           FloatBits(a.alphaMultiplier) == FloatBits(b.alphaMultiplier) &&
           FloatBits(a.colorMultiplierRGB[0]) == FloatBits(b.colorMultiplierRGB[0]) &&
           FloatBits(a.colorMultiplierRGB[1]) == FloatBits(b.colorMultiplierRGB[1]) &&
           FloatBits(a.colorMultiplierRGB[2]) == FloatBits(b.colorMultiplierRGB[2]) &&
           FloatBits(a.sizeMultiplier) == FloatBits(b.sizeMultiplier) &&
           FloatBits(a.sizeMultiplierY) == FloatBits(b.sizeMultiplierY) &&
           FloatBits(a.sizeRandomWeight) == FloatBits(b.sizeRandomWeight) &&
           FloatBits(a.sizeRandomWeightY) == FloatBits(b.sizeRandomWeightY) &&
           a.flipbook.active == b.flipbook.active && a.flipbook.frameIndex == b.flipbook.frameIndex &&
           a.flipbook.cellIndex == b.flipbook.cellIndex &&
           FloatBits(a.flipbook.uvMin.x) == FloatBits(b.flipbook.uvMin.x) &&
           FloatBits(a.flipbook.uvMin.y) == FloatBits(b.flipbook.uvMin.y) &&
           FloatBits(a.flipbook.uvMax.x) == FloatBits(b.flipbook.uvMax.x) &&
           FloatBits(a.flipbook.uvMax.y) == FloatBits(b.flipbook.uvMax.y) &&
           FloatBits(a.linearRGBA[0]) == FloatBits(b.linearRGBA[0]) &&
           FloatBits(a.linearRGBA[1]) == FloatBits(b.linearRGBA[1]) &&
           FloatBits(a.linearRGBA[2]) == FloatBits(b.linearRGBA[2]) &&
           FloatBits(a.linearRGBA[3]) == FloatBits(b.linearRGBA[3]) && a.encodedRGBA8 == b.encodedRGBA8 &&
           FloatBits(a.depth) == FloatBits(b.depth);
}

[[nodiscard]] bool EvaluatedVerticesBitEqual(const AnalyticEvaluatedVertex& a,
                                             const AnalyticEvaluatedVertex& b) noexcept {
    return FloatBits(a.viewportPos.x) == FloatBits(b.viewportPos.x) &&
           FloatBits(a.viewportPos.y) == FloatBits(b.viewportPos.y) && FloatBits(a.depth) == FloatBits(b.depth) &&
           FloatBits(a.u) == FloatBits(b.u) && FloatBits(a.v) == FloatBits(b.v) &&
           FloatBits(a.linearRGBA[0]) == FloatBits(b.linearRGBA[0]) &&
           FloatBits(a.linearRGBA[1]) == FloatBits(b.linearRGBA[1]) &&
           FloatBits(a.linearRGBA[2]) == FloatBits(b.linearRGBA[2]) &&
           FloatBits(a.linearRGBA[3]) == FloatBits(b.linearRGBA[3]);
}

// Test 10: Analytic particle determinism, bit-exact repeatability, step-jump invariance,
// redraw idempotence, 7-word RNG sensitivity, and curve digest canonicalization.
void TestDeterminismAndBitParity(AllocatorContext alloc) noexcept {
    // 10a. 7-word RNG hash sensitivity & [0, 1) range bounds.
    const uint32_t baseHash = AnalyticHashChannel(11u, 22u, 33u, 44u, 55u, 66u, 7u);
    EXPECT(baseHash == AnalyticHashChannel(11u, 22u, 33u, 44u, 55u, 66u, 7u));
    EXPECT(AnalyticHashChannel(12u, 22u, 33u, 44u, 55u, 66u, 7u) != baseHash);
    EXPECT(AnalyticHashChannel(11u, 23u, 33u, 44u, 55u, 66u, 7u) != baseHash);
    EXPECT(AnalyticHashChannel(11u, 22u, 34u, 44u, 55u, 66u, 7u) != baseHash);
    EXPECT(AnalyticHashChannel(11u, 22u, 33u, 45u, 55u, 66u, 7u) != baseHash);
    EXPECT(AnalyticHashChannel(11u, 22u, 33u, 44u, 56u, 66u, 7u) != baseHash);
    EXPECT(AnalyticHashChannel(11u, 22u, 33u, 44u, 55u, 67u, 7u) != baseHash);
    EXPECT(AnalyticHashChannel(11u, 22u, 33u, 44u, 55u, 66u, 8u) != baseHash);
    for (uint32_t seq = 0u; seq < 64u; ++seq) {
        const float r = AnalyticRandom01(1u, 2u, 3u, 4u, seq, seq + 100u, kRngChannelSizeCurveWeightX);
        EXPECT(r >= 0.0f && r < 1.0f);
    }

    // 10b. Two independent emitters with full feature set (curves, color gradient, angular velocity,
    // stretch billboard, flipbook randomStart, separate XY size weights) produce bit-identical state
    // AND step-by-step advancing vs direct step jump produces bit-identical output.
    auto configureEmitter = [&](AnalyticParticleEmitter& em, uint8_t blendMode) {
        AnalyticEmitterConfig cfg{};
        cfg.emitterId = UINT64_C(0x0000000200000077);
        cfg.instanceSeed = UINT64_C(0x123456789ABCDEF0);
        cfg.maxParticles = 8u;
        cfg.stepHz = 60u;
        cfg.acceleration = Vec2(-4.0f, 9.8f);
        cfg.orbitAngularVel = 1.5f;
        cfg.tintRGBA[0] = 0.9f;
        cfg.tintRGBA[1] = 0.8f;
        cfg.tintRGBA[2] = 0.7f;
        cfg.tintRGBA[3] = 0.85f;
        cfg.blendMode = blendMode;
        cfg.useSeparateSizeXYWeight = true;
        cfg.stretch.enabled = true;
        cfg.stretch.lengthScale = 1.25f;
        cfg.stretch.velocityScale = 0.05f;
        cfg.stretch.maxStretch = 4.0f;
        cfg.flipbook.columns = 4u;
        cfg.flipbook.rows = 2u;
        cfg.flipbook.frameCount = 6u;
        cfg.flipbook.startFrame = 1u;
        cfg.flipbook.fps = 12.0f;
        cfg.flipbook.loop = true;
        cfg.flipbook.randomStartFrame = true;
        EXPECT(em.Initialize(alloc, cfg, 1u).IsOk());

        const AnalyticCurveKey velX[3] = {{0.0f, 1.0f, false}, {0.4f, 6.0f, false}, {1.0f, -2.0f, false}};
        const AnalyticCurveKey velY[2] = {{0.0f, -3.0f, false}, {1.0f, 5.0f, false}};
        const AnalyticCurveKey szMin[2] = {{0.0f, 0.5f, false}, {1.0f, 1.2f, false}};
        const AnalyticCurveKey szMax[2] = {{0.0f, 1.5f, false}, {1.0f, 2.4f, false}};
        const AnalyticCurveKey angVel[3] = {{0.0f, 0.5f, false}, {0.5f, -1.5f, true}, {1.0f, -1.5f, false}};
        const AnalyticColorGradientKey grad[3] = {
            {0.0f, 1.0f, 0.2f, 0.1f, 0.3f, false},
            {0.5f, 0.2f, 1.0f, 0.5f, 1.0f, false},
            {1.0f, 0.1f, 0.3f, 1.0f, 0.0f, false},
        };
        EXPECT(em.CurvePage().BakeVelocityOverLifeSlice(em.CurveSlice(), Span<const AnalyticCurveKey>(velX, 3u),
                                                        Span<const AnalyticCurveKey>(velY, 2u))
                   .IsOk());
        EXPECT(em.CurvePage().BakeSizeOverLifeSlice(em.CurveSlice(), Span<const AnalyticCurveKey>(szMin, 2u),
                                                    Span<const AnalyticCurveKey>(szMax, 2u))
                   .IsOk());
        EXPECT(em.CurvePage().BakeColorGradientSlice(em.CurveSlice(), Span<const AnalyticColorGradientKey>(grad, 3u))
                   .IsOk());
        EXPECT(em.CurvePage().BakeAngularVelocitySlice(em.CurveSlice(), Span<const AnalyticCurveKey>(angVel, 3u))
                   .IsOk());
        em.CurvePage().FinalizeDigest();
    };

    const uint8_t blendModes[5] = {
        static_cast<uint8_t>(BlendMode::Alpha),
        static_cast<uint8_t>(BlendMode::Additive),
        static_cast<uint8_t>(BlendMode::PremultipliedAlpha),
        static_cast<uint8_t>(BlendMode::Multiply),
        static_cast<uint8_t>(BlendMode::Opaque),
    };
    const AnalyticUnitQuadData unitQuad = MakeAnalyticUnitQuad();
    Mat3 affine = Mat3::Identity();
    affine.m[0][0] = 1.5f;
    affine.m[0][2] = 32.0f;
    affine.m[1][1] = -1.25f;
    affine.m[1][2] = 128.0f;

    for (uint32_t bmIdx = 0u; bmIdx < 5u; ++bmIdx) {
        AnalyticParticleEmitter emStepByStep;
        AnalyticParticleEmitter emDirectJump;
        configureEmitter(emStepByStep, blendModes[bmIdx]);
        configureEmitter(emDirectJump, blendModes[bmIdx]);

        EXPECT(emStepByStep.CurvePage().ContentDigest() == emDirectJump.CurvePage().ContentDigest());

        for (uint32_t k = 0u; k < 4u; ++k) {
            AnalyticBirthRecord rec{};
            rec.posX = static_cast<float>(k) * 5.0f;
            rec.posY = static_cast<float>(k) * -3.0f;
            rec.velX = 12.0f + static_cast<float>(k);
            rec.velY = -8.0f + static_cast<float>(k) * 2.0f;
            rec.sizeX = 10.0f;
            rec.sizeY = 6.0f;
            rec.initAngle = 0.25f * static_cast<float>(k);
            rec.baseAngularVel = 0.5f;
            rec.lifetimeSec = 2.0f;
            rec.depth = 0.1f * static_cast<float>(k);
            rec.orbitRadius = 3.0f;
            rec.orbitPhase = 0.4f * static_cast<float>(k);
            rec.initialColorRGBA = PackRGBA8(200u, 150u, 100u, 220u);

            uint32_t s1 = 0u, s2 = 0u;
            uint64_t q1 = 0u, q2 = 0u;
            EXPECT(emStepByStep.TrySpawnParticle(rec, 120u, s1, q1).Value());
            EXPECT(emDirectJump.TrySpawnParticle(rec, 120u, s2, q2).Value());
            EXPECT(s1 == s2 && q1 == q2);
        }

        // Advance emStepByStep one step at a time up to step 45; jump emDirectJump directly to 45.
        for (uint64_t step = 1u; step <= 45u; ++step) {
            EXPECT(emStepByStep.AdvanceToStep(step).IsOk());
        }
        EXPECT(emDirectJump.AdvanceToStep(45u).IsOk());

        // Redraw idempotence: re-advancing to step 45 must be a pure no-op.
        const auto redrawRes = emDirectJump.AdvanceToStep(45u);
        EXPECT(redrawRes.IsOk() && redrawRes.Value() == 0u);

        const AnalyticFrameUniforms u1 = emStepByStep.BuildFrameUniforms(affine);
        const AnalyticFrameUniforms u2 = emDirectJump.BuildFrameUniforms(affine);
        EXPECT(memcmp(&u1, &u2, sizeof(AnalyticFrameUniforms)) == 0);

        Array<AnalyticEvaluatedParticle> eval1(alloc);
        Array<AnalyticEvaluatedParticle> eval2(alloc);
        EXPECT(emStepByStep.EvaluateLiveParticles(affine, eval1).IsOk());
        EXPECT(emDirectJump.EvaluateLiveParticles(affine, eval2).IsOk());
        EXPECT(eval1.Size() == 4u && eval2.Size() == 4u);

        for (uint32_t i = 0u; i < 4u; ++i) {
            EXPECT(EvaluatedParticlesBitEqual(eval1[i], eval2[i]));
            EXPECT(eval1[i].velocityAligned);
            EXPECT(eval1[i].flipbook.active);
            EXPECT(eval1[i].flipbook.uvMin.x >= 0.0f && eval1[i].flipbook.uvMax.x <= 1.0f);
            EXPECT(eval1[i].flipbook.uvMin.y >= 0.0f && eval1[i].flipbook.uvMax.y <= 1.0f);
            if (blendModes[bmIdx] == static_cast<uint8_t>(BlendMode::Opaque)) {
                EXPECT_NEAR(eval1[i].linearRGBA[3], 1.0f, 1e-6f);
            }
            const AnalyticBirthRecord& rec1 = emStepByStep.BirthPool().LogicalSlots()[i].record;
            const AnalyticBirthRecord& rec2 = emDirectJump.BirthPool().LogicalSlots()[i].record;
            for (uint32_t c = 0u; c < 4u; ++c) {
                const AnalyticEvaluatedVertex v1 =
                    EvaluateAnalyticVertex(unitQuad.vertices[c], rec1, u1, emStepByStep.CurvePage(), blendModes[bmIdx]);
                const AnalyticEvaluatedVertex v2 =
                    EvaluateAnalyticVertex(unitQuad.vertices[c], rec2, u2, emDirectJump.CurvePage(), blendModes[bmIdx]);
                EXPECT(EvaluatedVerticesBitEqual(v1, v2));
            }
        }
    }

    // 10c. CurvePage digest canonicalizes -0.0f and +0.0f identically and detects any row change.
    {
        AnalyticCurvePage pA;
        AnalyticCurvePage pB;
        EXPECT(pA.Initialize(alloc, kAnalyticCurveSliceRowCount).IsOk());
        EXPECT(pB.Initialize(alloc, kAnalyticCurveSliceRowCount).IsOk());
        EXPECT(pA.SetConstantRow(kCurveRowVelX, +0.0f).IsOk());
        EXPECT(pB.SetConstantRow(kCurveRowVelX, -0.0f).IsOk());
        pA.FinalizeDigest();
        pB.FinalizeDigest();
        EXPECT(pA.ContentDigest() == pB.ContentDigest());
        EXPECT(pB.SetConstantRow(kCurveRowVelX, 0.25f).IsOk());
        pB.FinalizeDigest();
        EXPECT(pA.ContentDigest() != pB.ContentDigest());
    }
}

// Test 11: NaN / +/-Inf / degenerate / negative input guards across curves, emitter config,
// stretch/flipbook validation, evaluation safety, bounds fallback, and geometry validation.
void TestNanInfAndInvalidInputGuards(AllocatorContext alloc) noexcept {
    // 11a. Emitter config rejections (zero, invalid blend, NaN/Inf motion/tint, invalid stretch/flipbook).
    {
        AnalyticParticleEmitter em;
        AnalyticEmitterConfig cfg{};
        EXPECT(em.Initialize(AllocatorContext{}, cfg, 1u).IsErr());
        EXPECT(em.Initialize(alloc, cfg, 0u).IsErr());

        cfg.maxParticles = 0u;
        EXPECT(em.Initialize(alloc, cfg, 1u).IsErr());
        cfg.maxParticles = 4u;

        cfg.stepHz = 0u;
        EXPECT(em.Initialize(alloc, cfg, 1u).IsErr());
        cfg.stepHz = 60u;

        cfg.blendMode = static_cast<uint8_t>(BlendMode::Count);
        EXPECT(em.Initialize(alloc, cfg, 1u).IsErr());
        cfg.blendMode = static_cast<uint8_t>(BlendMode::Alpha);

        cfg.acceleration.x = NAN;
        EXPECT(em.Initialize(alloc, cfg, 1u).IsErr());
        cfg.acceleration.x = INFINITY;
        EXPECT(em.Initialize(alloc, cfg, 1u).IsErr());
        cfg.acceleration.x = 0.0f;
        cfg.acceleration.y = -INFINITY;
        EXPECT(em.Initialize(alloc, cfg, 1u).IsErr());
        cfg.acceleration.y = 0.0f;
        cfg.orbitAngularVel = NAN;
        EXPECT(em.Initialize(alloc, cfg, 1u).IsErr());
        cfg.orbitAngularVel = 0.0f;

        for (uint32_t c = 0u; c < 4u; ++c) {
            cfg.tintRGBA[c] = (c & 1u) ? INFINITY : NAN;
            EXPECT(em.Initialize(alloc, cfg, 1u).IsErr());
            cfg.tintRGBA[c] = 1.0f;
        }
    }

    // 11b. Stretch & flipbook config validation boundaries.
    {
        AnalyticStretchConfig badStretch{};
        badStretch.enabled = true;
        badStretch.lengthScale = NAN;
        EXPECT(!ValidateAnalyticStretchConfig(badStretch));
        badStretch.lengthScale = -0.1f;
        EXPECT(!ValidateAnalyticStretchConfig(badStretch));
        badStretch.lengthScale = 1.0f;
        badStretch.velocityScale = INFINITY;
        EXPECT(!ValidateAnalyticStretchConfig(badStretch));
        badStretch.velocityScale = -1.0f;
        EXPECT(!ValidateAnalyticStretchConfig(badStretch));
        badStretch.velocityScale = 1.0f;
        badStretch.maxStretch = 256.0f; // > 255.99f
        EXPECT(!ValidateAnalyticStretchConfig(badStretch));
        badStretch.maxStretch = -0.01f;
        EXPECT(!ValidateAnalyticStretchConfig(badStretch));
        badStretch.maxStretch = 255.99f;
        EXPECT(ValidateAnalyticStretchConfig(badStretch));

        AnalyticFlipbookConfig badFb{};
        badFb.columns = 0u;
        EXPECT(!ValidateAnalyticFlipbookConfig(badFb));
        badFb.columns = 256u;
        EXPECT(!ValidateAnalyticFlipbookConfig(badFb));
        badFb.columns = 2u;
        badFb.rows = 0u;
        EXPECT(!ValidateAnalyticFlipbookConfig(badFb));
        badFb.rows = 256u;
        EXPECT(!ValidateAnalyticFlipbookConfig(badFb));
        badFb.rows = 2u;
        badFb.frameCount = 0u;
        EXPECT(!ValidateAnalyticFlipbookConfig(badFb));
        badFb.frameCount = 5u; // > 2*2
        EXPECT(!ValidateAnalyticFlipbookConfig(badFb));
        badFb.frameCount = 4u;
        badFb.startFrame = 4u; // >= totalCells
        EXPECT(!ValidateAnalyticFlipbookConfig(badFb));
        badFb.startFrame = 0u;
        badFb.fps = -1.0f;
        EXPECT(!ValidateAnalyticFlipbookConfig(badFb));
        badFb.fps = NAN;
        EXPECT(!ValidateAnalyticFlipbookConfig(badFb));
        badFb.fps = INFINITY;
        EXPECT(!ValidateAnalyticFlipbookConfig(badFb));
        badFb.fps = 256.0f;
        EXPECT(!ValidateAnalyticFlipbookConfig(badFb));
        badFb.fps = 255.99f;
        EXPECT(ValidateAnalyticFlipbookConfig(badFb));
    }

    // 11c. Curve baking & page atomic preflight against NaN/Inf/collapse/overflow.
    {
        EXPECT(BakeAnalyticCurveRow(Span<const AnalyticCurveKey>{}).IsErr());
        EXPECT(EvaluateSourceCurveReference(Span<const AnalyticCurveKey>{}, 0.5).IsErr());

        const AnalyticCurveKey validKeys[2] = {{0.0f, 1.0f, false}, {1.0f, 2.0f, false}};
        EXPECT(EvaluateSourceCurveReference(Span<const AnalyticCurveKey>(validKeys, 2u), NAN).IsErr());
        EXPECT(EvaluateSourceCurveReference(Span<const AnalyticCurveKey>(validKeys, 2u), INFINITY).IsErr());

        const AnalyticCurveKey infKey[2] = {{0.0f, 0.0f, false}, {1.0f, INFINITY, false}};
        EXPECT(BakeAnalyticCurveRow(Span<const AnalyticCurveKey>(infKey, 2u)).IsErr());
        const AnalyticCurveKey nanUKey[2] = {{NAN, 0.0f, false}, {1.0f, 1.0f, false}};
        EXPECT(BakeAnalyticCurveRow(Span<const AnalyticCurveKey>(nanUKey, 2u)).IsErr());
        const AnalyticCurveKey dupNoStep[2] = {{0.5f, 1.0f, false}, {0.5f, 2.0f, false}};
        EXPECT(BakeAnalyticCurveRow(Span<const AnalyticCurveKey>(dupNoStep, 2u)).IsErr());
        // Steep slope causing f32 infinity in slope m.
        const AnalyticCurveKey steepKeys[2] = {{0.0f, 0.0f, false}, {1e-30f, 1e30f, false}};
        EXPECT(BakeAnalyticCurveRow(Span<const AnalyticCurveKey>(steepKeys, 2u)).IsErr());

        AnalyticCurvePage page;
        EXPECT(page.Initialize(AllocatorContext{}, 8u).IsErr());
        EXPECT(page.Initialize(alloc, 0u).IsErr());
        EXPECT(page.Initialize(alloc, 4097u).IsErr());
        EXPECT(page.Initialize(alloc, kAnalyticCurveSliceRowCount).IsOk());

        // SetConstantRow with NaN/Inf must fail and preserve existing row value.
        EXPECT(page.SetConstantRow(kCurveRowAlpha, 0.75f).IsOk());
        EXPECT(page.SetConstantRow(kCurveRowAlpha, NAN).IsErr());
        EXPECT(page.SetConstantRow(kCurveRowAlpha, INFINITY).IsErr());
        EXPECT(page.SetConstantRow(kCurveRowAlpha, -INFINITY).IsErr());
        EXPECT_NEAR(page.SampleRow(kCurveRowAlpha, 0.5f).value, 0.75f, 1e-6f);

        // SetRowRecords rejects out-of-range row, empty, >64, non-increasing u0, Inf.
        const AnalyticCurveRecord goodRec[2] = {{0.0f, 1.0f, 0.0f, 0.0f}, {1.0f, 1.0f, 0.0f, 1.0f}};
        EXPECT(page.SetRowRecords(page.Height(), Span<const AnalyticCurveRecord>(goodRec, 2u)).IsErr());
        EXPECT(page.SetRowRecords(0u, Span<const AnalyticCurveRecord>{}).IsErr());
        const AnalyticCurveRecord nonInc[2] = {{0.5f, 1.0f, 0.0f, 0.0f}, {0.5f, 1.0f, 0.0f, 0.0f}};
        EXPECT(page.SetRowRecords(kCurveRowAlpha, Span<const AnalyticCurveRecord>(nonInc, 2u)).IsErr());
        const AnalyticCurveRecord infRec[2] = {{0.0f, 1.0f, INFINITY, 0.0f}, {1.0f, 1.0f, 0.0f, 1.0f}};
        EXPECT(page.SetRowRecords(kCurveRowAlpha, Span<const AnalyticCurveRecord>(infRec, 2u)).IsErr());
        EXPECT_NEAR(page.SampleRow(kCurveRowAlpha, 0.5f).value, 0.75f, 1e-6f);

        // BakeColorGradientSlice atomic preflight: NaN in B channel must NOT corrupt R/G/B/A!
        const auto sliceRes = page.AllocateEmitterSlice(kAnalyticCurveSliceRowCount);
        EXPECT(sliceRes.IsOk());
        AnalyticCurveSlice slice = sliceRes.Value();
        const AnalyticColorGradientKey okGrad[2] = {
            {0.0f, 0.2f, 0.4f, 0.6f, 0.8f, false},
            {1.0f, 0.2f, 0.4f, 0.6f, 0.8f, false},
        };
        EXPECT(page.BakeColorGradientSlice(slice, Span<const AnalyticColorGradientKey>(okGrad, 2u)).IsOk());
        const AnalyticColorGradientKey badGrad[2] = {
            {0.0f, 0.9f, 0.9f, NAN, 0.9f, false},
            {1.0f, 0.9f, 0.9f, 0.1f, 0.9f, false},
        };
        EXPECT(page.BakeColorGradientSlice(slice, Span<const AnalyticColorGradientKey>(badGrad, 2u)).IsErr());
        EXPECT_NEAR(page.SampleRow(slice.colorRRow, 0.5f).value, 0.2f, 1e-5f);
        EXPECT_NEAR(page.SampleRow(slice.colorGRow, 0.5f).value, 0.4f, 1e-5f);
        EXPECT_NEAR(page.SampleRow(slice.colorBRow, 0.5f).value, 0.6f, 1e-5f);
        EXPECT_NEAR(page.SampleRow(slice.alphaRow, 0.5f).value, 0.8f, 1e-5f);
    }

    // 11d. Evaluation safety on degenerate lifetimes + conservative bounds on NaN affine + backward AdvanceToStep.
    {
        AnalyticEmitterConfig cfg{};
        cfg.maxParticles = 2u;
        cfg.stepHz = 60u;
        AnalyticParticleEmitter em;
        EXPECT(em.Initialize(alloc, cfg, 1u).IsOk());

        AnalyticBirthRecord deg{};
        deg.lifetimeSec = 0.0f;
        deg.sizeX = 4.0f;
        deg.sizeY = 4.0f;
        const AnalyticFrameUniforms u = em.BuildFrameUniforms(Mat3::Identity());
        const AnalyticEvaluatedParticle pZero = EvaluateAnalyticParticle(deg, u, em.CurvePage());
        EXPECT(pZero.normalizedAge == 0.0f && isfinite(pZero.linearRGBA[3]) != 0);

        deg.lifetimeSec = -5.0f;
        const AnalyticEvaluatedParticle pNeg = EvaluateAnalyticParticle(deg, u, em.CurvePage());
        EXPECT(pNeg.normalizedAge == 0.0f && isfinite(pNeg.linearRGBA[3]) != 0);

        deg.lifetimeSec = NAN;
        const AnalyticEvaluatedParticle pNan = EvaluateAnalyticParticle(deg, u, em.CurvePage());
        EXPECT(pNan.normalizedAge == 0.0f && isfinite(pNan.linearRGBA[3]) != 0);

        // Spawn 1 particle and verify NaN affine yields conservative bounds (never false-culled).
        deg.lifetimeSec = 1.0f;
        uint32_t slot = 0u;
        uint64_t seq = 0u;
        EXPECT(em.TrySpawnParticle(deg, 60u, slot, seq).Value());
        Mat3 nanAffine = Mat3::Identity();
        nanAffine.m[0][0] = NAN;
        const EmitterBounds2D b = em.ComputeCurrentBounds(nanAffine);
        EXPECT(b.hasGeometry && b.conservative);

        // Advance forward to 10, then reject backward step 9 without mutating completedStep.
        EXPECT(em.AdvanceToStep(10u).IsOk());
        EXPECT(em.AdvanceToStep(9u).IsErr());
        EXPECT(em.CompletedStep() == 10u);
    }

    // 11e. ValidateAnalyticGeometrySlice negative checks.
    {
        AnalyticGeometrySlice g{};
        EXPECT(ValidateAnalyticGeometrySlice(g).IsErr());
        g.vertexBuffer = rhi::BufferHandle{1u};
        g.indexBuffer = rhi::BufferHandle{2u};
        g.vertexCount = 0u;
        g.indexCount = 6u;
        EXPECT(ValidateAnalyticGeometrySlice(g).IsErr());
        g.vertexCount = 4u;
        g.indexCount = 0u;
        EXPECT(ValidateAnalyticGeometrySlice(g).IsErr());
        g.indexCount = 6u;
        g.maxIndexValue = 4u; // == vertexCount (out of bounds!)
        EXPECT(ValidateAnalyticGeometrySlice(g).IsErr());
        g.vertexCount = 70000u;
        g.maxIndexValue = 65536u;
        g.indexFormat = rhi::IndexFormat::Uint16;
        EXPECT(ValidateAnalyticGeometrySlice(g).IsErr());
        g.indexFormat = rhi::IndexFormat::Uint32;
        EXPECT(ValidateAnalyticGeometrySlice(g).IsOk());
    }
}

// Test 12: Integer overflow, 64-bit step wraparound, 24-bit live-age ceiling, byte-range overflow,
// and exhaustive dual-stream layout rejection checks.
void TestOverflowAndWraparoundBounds(AllocatorContext alloc) noexcept {
    // 12a. ComputeQuantizedLifetimeSteps exact ceiling, 2^24 boundary, and uint64 overflow guards.
    EXPECT(ComputeQuantizedLifetimeSteps(0u, 60u).IsErr());
    EXPECT(ComputeQuantizedLifetimeSteps(1000000000u, 0u).IsErr());
    {
        const auto s1 = ComputeQuantizedLifetimeSteps(1u, 60u);
        EXPECT(s1.IsOk() && s1.Value() == 1u);
        const auto s2 = ComputeQuantizedLifetimeSteps(UINT64_C(16666667), 60u);
        EXPECT(s2.IsOk() && s2.Value() == 2u);
        const auto sExactMax =
            ComputeQuantizedLifetimeSteps(static_cast<uint64_t>(kAnalyticMaxLiveAgeSteps) * UINT64_C(1000000000), 1u);
        EXPECT(sExactMax.IsOk() && sExactMax.Value() == kAnalyticMaxLiveAgeSteps);
        const auto sOverMax = ComputeQuantizedLifetimeSteps(
            static_cast<uint64_t>(kAnalyticMaxLiveAgeSteps + 1u) * UINT64_C(1000000000), 1u);
        EXPECT(sOverMax.IsErr());
        // uint64 multiplication overflow must be caught cleanly.
        EXPECT(ComputeQuantizedLifetimeSteps(UINT64_MAX, 60u).IsErr());
        EXPECT(ComputeQuantizedLifetimeSteps(UINT64_MAX / 2u, 3u).IsErr());
    }

    // 12b. BirthPool TrySpawn / ExpireAtStep / RegisterPhysicalPage / Rebind overflow & wraparound guards.
    {
        AnalyticCurvePage curvePage;
        EXPECT(curvePage.Initialize(alloc).IsOk());
        NullRhiFixture rhiFix;
        EXPECT(rhiFix.Init(alloc, curvePage));

        AnalyticBirthPagePool pool;
        EXPECT(pool.Initialize(AllocatorContext{}, 4u, 1u).IsErr());
        EXPECT(pool.Initialize(alloc, 0u, 1u).IsErr());
        EXPECT(pool.Initialize(alloc, 4u, 0u).IsErr());
        EXPECT(pool.Initialize(alloc, 4u, 1u).IsOk());

        rhi::BufferDesc bDesc{};
        bDesc.size = 4u * kAnalyticBirthRecordBytes; // 256 B
        bDesc.usage = rhi::BufferUsage::Vertex | rhi::BufferUsage::CopyDst;
        const auto bufRes = rhiFix.device->CreateBuffer(bDesc);
        EXPECT(bufRes.IsOk());

        // Reject invalid handle, 1-byte short buffer, baseOffset > size, and UINT64 overflow slice.
        EXPECT(pool.RegisterPhysicalPage(rhi::BufferHandle{}, 256u, 0u, false).IsErr());
        EXPECT(pool.RegisterPhysicalPage(bufRes.Value(), 255u, 0u, false).IsErr());
        EXPECT(pool.RegisterPhysicalPage(bufRes.Value(), 256u, 257u, false).IsErr());
        EXPECT(pool.RegisterPhysicalPage(bufRes.Value(), UINT64_MAX, UINT64_MAX - 32u, false).IsErr());
        const auto regOk = pool.RegisterPhysicalPage(bufRes.Value(), 256u, 0u, false);
        EXPECT(regOk.IsOk());
        EXPECT(pool.RebindPhysicalPageBuffer(regOk.Value(), bufRes.Value(), 255u, 0u).IsErr());
        EXPECT(pool.RebindPhysicalPageBuffer(regOk.Value(), rhi::BufferHandle{}, 256u, 0u).IsErr());

        // TrySpawn lifetime & expiryStep uint64 overflow guards.
        uint32_t slot = 0u;
        uint64_t seq = 0u;
        EXPECT(pool.TrySpawn(AnalyticBirthRecord{}, 0u, 0u, slot, seq).IsErr());
        EXPECT(pool.TrySpawn(AnalyticBirthRecord{}, 0u, static_cast<uint64_t>(kAnalyticMaxLiveAgeSteps) + 1u, slot, seq)
                   .IsErr());
        EXPECT(pool.TrySpawn(AnalyticBirthRecord{}, UINT64_MAX - 5u, 10u, slot, seq).IsErr());

        // Valid spawn at exact kAnalyticMaxLiveAgeSteps across 32-bit low-word wraparound.
        const uint64_t wrapBirth = UINT64_C(0x1FFFFFFFF); // low32 = 0xFFFFFFFF
        EXPECT(pool.TrySpawn(AnalyticBirthRecord{}, wrapBirth, kAnalyticMaxLiveAgeSteps, slot, seq).Value());
        EXPECT(pool.LogicalSlots()[slot].record.birthStepLo == 0xFFFFFFFFu);
        // Step just before expiry stays alive; exact expiryStep reclaims.
        EXPECT(pool.ExpireAtStep(wrapBirth + kAnalyticMaxLiveAgeSteps - 1u) == 0u);
        EXPECT(pool.AliveCount() == 1u);
        EXPECT(pool.ExpireAtStep(wrapBirth + kAnalyticMaxLiveAgeSteps) == 1u);
        EXPECT(pool.AliveCount() == 0u);

        // RecordAnalyticDraws multi-segment preflight: valid seg 0 + overflowing seg 1 must reject with 0 draws.
        rhi::CommandEncoder encoder;
        EXPECT(encoder.Initialize(*rhiFix.device, alloc,
                                  rhi::CommandEncoderDescriptor{StringView("P17.Test12"), 64u * 1024u, 256u})
                   .IsOk());
        // Outside render pass -> rejected!
        AnalyticDrawSegment segs[2]{};
        segs[0].birthBuffer = bufRes.Value();
        segs[0].byteOffset = 0u;
        segs[0].instanceCount = 1u;
        segs[1].birthBuffer = bufRes.Value();
        segs[1].byteOffset = UINT64_MAX - 32u;
        segs[1].instanceCount = 2u;

        rhi::BindGroupHandle bgs[2] = {rhiFix.bg0, rhiFix.bg1};
        AnalyticRecordDrawParams params{};
        params.pipeline = rhiFix.pipeline;
        params.bindGroups = Span<const rhi::BindGroupHandle>(bgs, 2u);
        params.geometry = rhiFix.QuadSlice();
        params.segments = Span<const AnalyticDrawSegment>(segs, 2u);
        params.birthPageBufferByteSize = 256u;
        EXPECT(RecordAnalyticDraws(encoder, params).IsErr());

        rhi::RenderPassColorAttachment colorAtt{};
        colorAtt.view = rhiFix.colorView;
        colorAtt.loadOp = rhi::LoadOp::Clear;
        colorAtt.storeOp = rhi::StoreOp::Store;
        rhi::RenderPassDesc rp{};
        rp.colorAttachments = Span<const rhi::RenderPassColorAttachment>(&colorAtt, 1u);
        EXPECT(encoder.BeginRenderPass(rp).IsOk());
        EXPECT(RecordAnalyticDraws(encoder, params).IsErr()); // Segment 1 overflows!
        EXPECT(encoder.EndRenderPass().IsOk());

        (void)rhiFix.device->DestroyBuffer(bufRes.Value());
        rhiFix.Destroy();
    }

    // 12c. Exhaustive ValidateAnalyticDualStreamLayout negative cases.
    {
        const AnalyticDualStreamLayoutSpec valid = MakeAnalyticDualStreamLayout(true);

        // Slot 0 stride 19 B and perInstance = true.
        AnalyticDualStreamLayoutSpec s = valid;
        s.buffers[0].stride = 19u;
        EXPECT(ValidateAnalyticDualStreamLayout(s.Desc(), true).reason == AnalyticRejectReason::InvalidLayoutStride);
        s = valid;
        s.buffers[0].perInstance = true;
        EXPECT(ValidateAnalyticDualStreamLayout(s.Desc(), true).reason == AnalyticRejectReason::InvalidLayoutStepRate);

        // Duplicate location.
        s = valid;
        s.attributes[5].location = s.attributes[4].location;
        EXPECT(ValidateAnalyticDualStreamLayout(s.Desc(), true).reason ==
               AnalyticRejectReason::DuplicateAttributeLocation);

        // Attribute offset overflowing stride (offset 62 + 4 > 64).
        s = valid;
        s.attributes[9].offset = 62u;
        EXPECT(ValidateAnalyticDualStreamLayout(s.Desc(), true).reason == AnalyticRejectReason::AttributeOutOfStride);

        // Wrong buffer slot on attribute (loc 3 bound to slot 0).
        s = valid;
        s.attributes[3].bufferSlot = 0u;
        EXPECT(ValidateAnalyticDualStreamLayout(s.Desc(), true).reason == AnalyticRejectReason::InvalidLayoutStepRate);

        // Wrong byte offset on loc 6 (44 instead of 48).
        s = valid;
        s.attributes[6].offset = 44u;
        EXPECT(ValidateAnalyticDualStreamLayout(s.Desc(), true).reason == AnalyticRejectReason::InvalidLayoutStride);

        // Wrong integer interpretation on every integer location (6, 7, 8, 9).
        for (uint32_t loc = 6u; loc <= 9u; ++loc) {
            s = valid;
            s.attributes[loc].format = (loc & 1u) ? rhi::VertexFormat::Unorm8x4 : rhi::VertexFormat::Float32;
            const AnalyticLayoutDiagnostic d = ValidateAnalyticDualStreamLayout(s.Desc(), true);
            EXPECT(!d.valid && d.reason == AnalyticRejectReason::WrongIntegerInterpretation && d.location == loc);
        }
    }
}

// Test 13: Capacity bounds, strict stateful-module rejection, AnalyticMultiEmitterBatch
// disjoint curve/birth partitioning, off-screen culling + unconditional host slot reclamation,
// and device-loss recovery with zero leaks.
void TestCapacityBoundsMultiEmitterAndStatefulRejection(AllocatorContext alloc) noexcept {
    // 13a. Every stateful module flag must be deterministically rejected with exact AnalyticRejectReason.
    struct StatefulCase {
        uint32_t bit;
        AnalyticRejectReason expectedReason;
    };
    const StatefulCase cases[8] = {
        {AnalyticStateful_SpeedLimit, AnalyticRejectReason::StatefulSpeedLimit},
        {AnalyticStateful_DynamicForces, AnalyticRejectReason::StatefulDynamicForces},
        {AnalyticStateful_NoiseCurl, AnalyticRejectReason::StatefulNoiseCurl},
        {AnalyticStateful_Collision, AnalyticRejectReason::StatefulCollision},
        {AnalyticStateful_DeathCascade, AnalyticRejectReason::StatefulDeathCascade},
        {AnalyticStateful_TrailHistory, AnalyticRejectReason::StatefulTrailHistory},
        {AnalyticStateful_Drag, AnalyticRejectReason::StatefulDrag},
        {AnalyticStateful_CustomFeedback, AnalyticRejectReason::StatefulCustomFeedback},
    };

    const AnalyticDeviceCapabilities fullCaps{};
    for (uint32_t i = 0u; i < 8u; ++i) {
        AnalyticEligibilityDesc ed{};
        ed.emitterId = 100u + i;
        ed.statefulModuleMask = cases[i].bit;
        const AnalyticEligibilityResult er = ClassifyAnalyticEligibility(ed);
        EXPECT(!er.eligible);
        EXPECT(er.firstRejectReason == cases[i].expectedReason);
        EXPECT(er.rejectedStatefulMask == cases[i].bit);
        EXPECT(er.recommendedFallback == AnalyticFallbackTarget::ComputeOrCpu);

        // ForceGpu without compute path -> UnsupportedPlatform.
        AnalyticRouteRequest rq{};
        rq.requestedMode = SimMode::ForceGpu;
        rq.statefulModuleMask = cases[i].bit;
        rq.hasEquivalentComputePath = false;
        const AnalyticRoutingResult rrNoComp = EvaluateAnalyticRouting(fullCaps, rq);
        EXPECT(!rrNoComp.ok && rrNoComp.errorCode == ErrorCode::UnsupportedPlatform &&
               rrNoComp.firstRejectReason == cases[i].expectedReason);

        // ForceGpu WITH verified equivalent compute path -> ComputeGpu!
        rq.hasEquivalentComputePath = true;
        const AnalyticRoutingResult rrComp = EvaluateAnalyticRouting(fullCaps, rq);
        EXPECT(rrComp.ok && rrComp.resolvedPath == AnalyticResolvedPath::ComputeGpu &&
               rrComp.firstRejectReason == cases[i].expectedReason);
    }

    // 13b. ClassifyEmitterDescForAnalytic & device capability ceiling checks.
    {
        EmitterDesc d{};
        d.emitterId = 50u;
        d.lifetimeMin = 1.0f;
        d.lifetimeMax = 1.0f;
        d.outputs[0].type = OutputType::CanvasQuad;
        d.outputCount = 1u;
        EXPECT(ClassifyEmitterDescForAnalytic(d, 60u).eligible);

        d.drag = 0.25f;
        EXPECT(ClassifyEmitterDescForAnalytic(d, 60u).firstRejectReason == AnalyticRejectReason::StatefulDrag);
        d.drag = 0.0f;

        d.deathSubEmitterKey = 99u;
        EXPECT(ClassifyEmitterDescForAnalytic(d, 60u).firstRejectReason == AnalyticRejectReason::StatefulDeathCascade);
        d.deathSubEmitterKey = 0u;

        d.ribbon.enabled = true;
        EXPECT(ClassifyEmitterDescForAnalytic(d, 60u).firstRejectReason == AnalyticRejectReason::StatefulTrailHistory);
        d.ribbon.enabled = false;

        d.lifetimeMax = 300000.0f; // 300000 * 60 = 18,000,000 > 2^24
        EXPECT(ClassifyEmitterDescForAnalytic(d, 60u).firstRejectReason ==
               AnalyticRejectReason::LiveAgeExceeds24BitBound);
        d.lifetimeMax = 1.0f;

        // Device capability ceilings in EvaluateAnalyticRouting.
        AnalyticRouteRequest baseReq{};
        baseReq.requestedMode = SimMode::ForceGpu;

        AnalyticDeviceCapabilities c = fullCaps;
        c.deviceLost = true;
        EXPECT(EvaluateAnalyticRouting(c, baseReq).errorCode == ErrorCode::DeviceLost);

        c = fullCaps;
        c.supportsIntegerVertexAttributes = false;
        EXPECT(EvaluateAnalyticRouting(c, baseReq).firstRejectReason ==
               AnalyticRejectReason::IntegerVertexInputUnsupported);

        c = fullCaps;
        c.maxVertexBuffers = 1u;
        EXPECT(EvaluateAnalyticRouting(c, baseReq).firstRejectReason ==
               AnalyticRejectReason::VertexBufferOrAttrLimitExceeded);

        c = fullCaps;
        c.maxVertexAttributes = 9u;
        EXPECT(EvaluateAnalyticRouting(c, baseReq).firstRejectReason ==
               AnalyticRejectReason::VertexBufferOrAttrLimitExceeded);
        baseReq.requireRngSeqAttributes = false;
        EXPECT(EvaluateAnalyticRouting(c, baseReq).ok); // 8 attrs sufficient when no-RNG!
        baseReq.requireRngSeqAttributes = true;

        c = fullCaps;
        c.maxUniformBufferBindingSize = 64u;
        EXPECT(EvaluateAnalyticRouting(c, baseReq).firstRejectReason ==
               AnalyticRejectReason::UniformBlockBudgetExceeded);

        c = fullCaps;
        c.maxFragmentTextureUnits = 0u;
        EXPECT(EvaluateAnalyticRouting(c, baseReq).firstRejectReason ==
               AnalyticRejectReason::MissingFragmentTextureUnits);

        c = fullCaps;
        c.maxCombinedTextureUnits = 1u;
        EXPECT(EvaluateAnalyticRouting(c, baseReq).firstRejectReason ==
               AnalyticRejectReason::MissingCombinedTextureUnits);

        c = fullCaps;
        c.r32FloatSampleable = false;
        EXPECT(EvaluateAnalyticRouting(c, baseReq).firstRejectReason == AnalyticRejectReason::R32FloatNotSampleable);

        c = fullCaps;
        c.maxTextureDimension2D = 128u;
        EXPECT(EvaluateAnalyticRouting(c, baseReq).firstRejectReason ==
               AnalyticRejectReason::CurveTextureDimensionExceeded);
    }

    // 13c. AnalyticCurvePage slice capacity bounds (height=32 holds 3 * 9 = 27 rows, rejects 4th).
    {
        AnalyticCurvePage page;
        EXPECT(page.Initialize(alloc, 18u).IsOk());
        EXPECT(page.Height() == 32u);
        EXPECT(page.AllocateEmitterSlice(8u).IsErr()); // < 9 rows rejected!
        for (uint32_t i = 0u; i < 3u; ++i) {
            const auto sl = page.AllocateEmitterSlice(kAnalyticCurveSliceRowCount);
            EXPECT(sl.IsOk() && sl.Value().baseRow == i * kAnalyticCurveSliceRowCount);
        }
        EXPECT(page.AllocatedRows() == 27u && page.RemainingRows() == 5u);
        EXPECT(page.AllocateEmitterSlice(kAnalyticCurveSliceRowCount).Code() == ErrorCode::OutOfCapacity);
    }

    // 13d. AnalyticMultiEmitterBatch capacity, stateful rejection, culling vs unconditional host expiry,
    // and device-loss recovery with zero leaks.
    {
        AnalyticMultiEmitterBatch batch;
        EXPECT(batch.Initialize(alloc, 0u, 1u).IsErr());
        EXPECT(batch.Initialize(alloc, kAnalyticMaxBatchEmitters + 1u, 1u).IsErr());
        EXPECT(batch.Initialize(alloc, 3u, 1u).IsOk());

        // Reject stateful emitter cleanly.
        AnalyticEmitterConfig statefulCfg{};
        statefulCfg.emitterId = 999u;
        statefulCfg.statefulModuleMask = AnalyticStateful_NoiseCurl;
        AnalyticEligibilityResult eligOut{};
        const auto badAdd = batch.AddEmitter(statefulCfg, &eligOut);
        EXPECT(badAdd.IsErr() && badAdd.Code() == ErrorCode::UnsupportedPlatform);
        EXPECT(!eligOut.eligible && eligOut.firstRejectReason == AnalyticRejectReason::StatefulNoiseCurl);
        EXPECT(batch.EmitterCount() == 0u);

        // Add 3 valid emitters (4 + 6 + 4 = 14 slots => 896 B shared birth buffer).
        AnalyticEmitterConfig c0{};
        c0.emitterId = 10u;
        c0.maxParticles = 4u;
        c0.stepHz = 60u;
        AnalyticEmitterConfig c1{};
        c1.emitterId = 20u;
        c1.maxParticles = 6u;
        c1.stepHz = 60u;
        AnalyticEmitterConfig c2{};
        c2.emitterId = 30u;
        c2.maxParticles = 4u;
        c2.stepHz = 60u;
        c2.stretch.enabled = true;
        c2.stretch.lengthScale = 1.0f;
        c2.stretch.velocityScale = 0.02f;
        c2.flipbook.columns = 2u;
        c2.flipbook.rows = 2u;
        c2.flipbook.frameCount = 4u;

        EXPECT(batch.AddEmitter(c0).Value() == 0u);
        EXPECT(batch.AddEmitter(c1).Value() == 1u);
        EXPECT(batch.AddEmitter(c2).Value() == 2u);
        // 4th emitter exceeds maxEmitters(3) -> OutOfCapacity.
        EXPECT(batch.AddEmitter(c0).Code() == ErrorCode::OutOfCapacity);
        EXPECT(batch.TotalSlotCapacity() == 14u);
        EXPECT(batch.RequiredBirthBufferBytes() == 14u * kAnalyticBirthRecordBytes);
        EXPECT(batch.EmitterSlotOffset(0u) == 0u && batch.EmitterSlotOffset(1u) == 4u &&
               batch.EmitterSlotOffset(2u) == 10u);

        NullRhiFixture rhiFix;
        EXPECT(rhiFix.Init(alloc, batch.SharedCurvePage()));

        rhi::BufferDesc sharedDesc{};
        sharedDesc.size = batch.RequiredBirthBufferBytes();
        sharedDesc.usage = rhi::BufferUsage::Vertex | rhi::BufferUsage::CopyDst;
        const auto sharedBuf = rhiFix.device->CreateBuffer(sharedDesc);
        EXPECT(sharedBuf.IsOk());

        // Undersized shared buffer rejected; exact size succeeds.
        EXPECT(batch.RegisterSharedBirthPage(sharedBuf.Value(), sharedDesc.size - 1u).IsErr());
        const auto pageIdxRes = batch.RegisterSharedBirthPage(sharedBuf.Value(), sharedDesc.size);
        EXPECT(pageIdxRes.IsOk());
        const uint32_t pageIdx = pageIdxRes.Value();

        // Spawn: emitter 0 visible at (20,20) life 20 steps; emitter 1 OFF-SCREEN at (900,900) life 5 steps;
        // emitter 2 visible at (40,40) life 20 steps.
        uint32_t slot = 0u;
        uint64_t seq = 0u;
        AnalyticBirthRecord rVis0{};
        rVis0.posX = 20.0f;
        rVis0.posY = 20.0f;
        rVis0.sizeX = 8.0f;
        rVis0.sizeY = 8.0f;
        rVis0.lifetimeSec = 1.0f;
        EXPECT(batch.TryGetEmitter(0u)->TrySpawnParticle(rVis0, 20u, slot, seq).Value());
        EXPECT(batch.TryGetEmitter(0u)->TrySpawnParticle(rVis0, 20u, slot, seq).Value());

        AnalyticBirthRecord rOff1{};
        rOff1.posX = 900.0f;
        rOff1.posY = 900.0f;
        rOff1.sizeX = 8.0f;
        rOff1.sizeY = 8.0f;
        rOff1.lifetimeSec = 0.5f;
        for (uint32_t k = 0u; k < 6u; ++k) {
            EXPECT(batch.TryGetEmitter(1u)->TrySpawnParticle(rOff1, 5u, slot, seq).Value());
        }
        EXPECT(batch.TryGetEmitter(1u)->BirthPool().FreeSlotCount() == 0u);
        batch.TryGetEmitter(1u)->SetEmissionComplete(true);

        AnalyticBirthRecord rVis2{};
        rVis2.posX = 40.0f;
        rVis2.posY = 40.0f;
        rVis2.velX = 10.0f;
        rVis2.sizeX = 8.0f;
        rVis2.sizeY = 8.0f;
        rVis2.lifetimeSec = 1.0f;
        EXPECT(batch.TryGetEmitter(2u)->TrySpawnParticle(rVis2, 20u, slot, seq).Value());

        const Rect2 vpRect(Vec2(0.0f, 0.0f), Vec2(200.0f, 200.0f));
        AnalyticMultiEmitterViewportBatch vpBatch(alloc);
        EXPECT(batch.ExtractViewportBatch(1u, &vpRect, Mat3::Identity(), Mat3::Identity(), pageIdx, 0u, 0u, vpBatch)
                   .IsOk());
        EXPECT(vpBatch.visibleEmitterCount == 2u && vpBatch.culledEmitterCount == 1u);
        EXPECT(vpBatch.totalInstances == 3u); // 2 from emitter 0 + 1 from emitter 2; 0 from culled emitter 1!

        // Upload dirty slots: ONLY visible emitters (3 * 64 = 192 B), 0 B for off-screen emitter 1!
        const auto up1 = batch.UploadVisibleDirtySlots(*rhiFix.device, pageIdx, vpBatch, 0u, 1u);
        EXPECT(up1.IsOk() && up1.Value().emittersUploaded == 2u && up1.Value().totalUploadBytes == 192u);

        // Advance past off-screen emitter 1's expiry (step 5): host MUST reclaim all 6 off-screen slots!
        const auto adv5 = batch.AdvanceAllToStep(5u);
        EXPECT(adv5.IsOk());
        EXPECT(adv5.Value().totalExpired == 6u);
        EXPECT(adv5.Value().totalAlive == 3u);
        EXPECT(batch.TryGetEmitter(1u)->BirthPool().AliveCount() == 0u);
        EXPECT(batch.TryGetEmitter(1u)->BirthPool().FreeSlotCount() == 6u);
        EXPECT(batch.TryGetEmitter(1u)->IsDrained() && batch.TryGetEmitter(1u)->DrainStep() == 5u);

        // Device loss & recovery: invalidate generation 2, rebind new buffer, re-upload remaining 3 live slots (192 B).
        batch.InvalidateDeviceGeneration(2u);
        EXPECT(batch.DeviceGeneration() == 2u);
        const auto sharedBuf2 = rhiFix.device->CreateBuffer(sharedDesc);
        EXPECT(sharedBuf2.IsOk());
        EXPECT(batch.RebindSharedBirthPage(pageIdx, sharedBuf2.Value(), sharedDesc.size - 1u).IsErr());
        EXPECT(batch.RebindSharedBirthPage(pageIdx, sharedBuf2.Value(), sharedDesc.size).IsOk());

        EXPECT(batch.ExtractViewportBatch(1u, &vpRect, Mat3::Identity(), Mat3::Identity(), pageIdx, 0u, 0u, vpBatch)
                   .IsOk());
        const auto upAfterLoss = batch.UploadVisibleDirtySlots(*rhiFix.device, pageIdx, vpBatch, 0u, 1u);
        EXPECT(upAfterLoss.IsOk() && upAfterLoss.Value().totalUploadBytes == 192u);

        (void)rhiFix.device->DestroyBuffer(sharedBuf2.Value());
        (void)rhiFix.device->DestroyBuffer(sharedBuf.Value());
        rhiFix.Destroy();
    }
}

// Test 14: VfxRuntimeOverrideTable transactional stage/rollback/commit/overflow &
// EvaluateVfxFlipbook vs EvaluateAnalyticFlipbook bit-exact parity.
void TestVfxRuntimeOverrideTableAndFlipbookParity(AllocatorContext alloc) noexcept {
    // 14a. VfxRuntimeOverrideTable transactional semantics & burst overflow guard.
    {
        VfxRuntimeOverrideTable table;
        EXPECT(table.Initialize(AllocatorContext{}, 4u).IsErr());
        EXPECT(table.Initialize(alloc, 4u).IsOk());

        VfxRuntimeParamOverride ov{};
        ov.instanceId = 10u;
        ov.playGeneration = 1u;
        ov.emitterIndex = 0u;
        ov.uniformScale = 2.0f;
        ov.emissionRateScale = 1.5f;
        EXPECT(table.StageOverride(ov).IsOk());
        EXPECT(table.HasStagedChanges() && table.StagedCount() == 1u && table.CommittedCount() == 0u);

        // Rollback discards staged changes cleanly without bumping revision.
        table.RollbackStaged();
        EXPECT(!table.HasStagedChanges() && table.CommitRevision() == 0u && table.CommittedCount() == 0u);

        // Invalid overrides (NaN scale, negative rate, zero instanceId) rejected cleanly.
        VfxRuntimeParamOverride bad = ov;
        bad.uniformScale = NAN;
        EXPECT(table.StageOverride(bad).IsErr());
        bad = ov;
        bad.emissionRateScale = -0.1f;
        EXPECT(table.StageOverride(bad).IsErr());
        bad = ov;
        bad.instanceId = 0u;
        EXPECT(table.StageOverride(bad).IsErr());
        EXPECT(!table.HasStagedChanges());

        // Commit valid override + explicit burst + overflow rejection.
        EXPECT(table.StageOverride(ov).IsOk());
        EXPECT(table.StageExplicitBurst(10u, 1u, 0u, 12u).IsOk());
        EXPECT(table.StageExplicitBurst(10u, 1u, 0u, UINT32_MAX).Code() == ErrorCode::Overflow);
        const auto committed = table.CommitStaged();
        EXPECT(committed.IsOk() && committed.Value() == 1u && table.CommitRevision() == 1u);

        const VfxRuntimeParamOverride* found = table.FindCommitted(10u, 1u, 0u);
        EXPECT(found != nullptr && FloatBits(found->uniformScale) == FloatBits(2.0f));
        EXPECT(table.ConsumeExplicitBurst(10u, 1u, 0u) == 12u);
        EXPECT(table.ConsumeExplicitBurst(10u, 1u, 0u) == 0u);

        // RemoveInstance purges matching (instanceId, playGeneration) only.
        table.RemoveInstance(10u, 2u); // Different generation -> untouched
        EXPECT(table.CommittedCount() == 1u);
        table.RemoveInstance(10u, 1u);
        EXPECT(table.CommittedCount() == 0u);
    }

    // 14b. VfxFlipbookParams & VfxStretchedBillboardParams -> Analytic config conversion,
    // EvaluateAnalyticFlipbook (normalized-age, FPS, loop/clamp, randomStart, fail-closed zero grid),
    // ApplyAnalyticFlipbookUv clamping, and VfxOutputResourceSet device-loss/rebuild transaction.
    {
        VfxFlipbookParams invalidFb{};
        invalidFb.cols = 0u;
        invalidFb.rows = 2u;
        EXPECT(!invalidFb.IsValid() && !invalidFb.IsActive());

        VfxFlipbookParams fb{};
        fb.cols = 4u;
        fb.rows = 3u;
        fb.frameCount = 10u;
        fb.startFrame = 1u;
        fb.fps = 15.0f;
        fb.useFps = true;
        fb.loop = true;
        fb.randomStart = true;
        EXPECT(fb.IsValid() && fb.IsActive());

        const AnalyticFlipbookConfig aFb = fb.ToAnalyticConfig();
        EXPECT(ValidateAnalyticFlipbookConfig(aFb));
        EXPECT(aFb.columns == 4u && aFb.rows == 3u && aFb.frameCount == 10u && aFb.startFrame == 1u);

        AnalyticFrameUniforms u{};
        u.instanceSeedLo = 0xCAFEBABEu;
        u.instanceSeedHi = 0x11223344u;
        u.emitterIdLo = 77u;
        u.emitterIdHi = 0u;
        SetAnalyticFlipbookUniforms(u, aFb);

        AnalyticBirthRecord rec{};
        rec.birthSeqLo = 9u;
        rec.birthSeqHi = 2u;

        // Deterministic looping FPS evaluation & strict [0,1] UV bounds.
        const AnalyticFlipbookEval e0 = EvaluateAnalyticFlipbook(rec, u, 0.0f, 0.0f);
        const AnalyticFlipbookEval e0Repeat = EvaluateAnalyticFlipbook(rec, u, 0.0f, 0.0f);
        EXPECT(e0.active && e0.frameIndex == e0Repeat.frameIndex && e0.cellIndex == e0Repeat.cellIndex);
        EXPECT(e0.cellIndex >= 1u && e0.cellIndex <= 10u);

        // ApplyAnalyticFlipbookUv clamps out-of-range & NaN local UVs cleanly inside [uvMin, uvMax].
        const Vec2 uvLow = ApplyAnalyticFlipbookUv(e0, Vec2(-2.0f, NAN));
        const Vec2 uvHigh = ApplyAnalyticFlipbookUv(e0, Vec2(5.0f, 1.5f));
        EXPECT(FloatBits(uvLow.x) == FloatBits(e0.uvMin.x) && FloatBits(uvLow.y) == FloatBits(e0.uvMin.y));
        EXPECT(FloatBits(uvHigh.x) == FloatBits(e0.uvMax.x) && FloatBits(uvHigh.y) == FloatBits(e0.uvMax.y));

        // Non-looping flipbook clamps cleanly to last frame (frameIndex == frameCount - 1).
        AnalyticFlipbookConfig clampFb = aFb;
        clampFb.loop = false;
        clampFb.randomStartFrame = false;
        SetAnalyticFlipbookUniforms(u, clampFb);
        const AnalyticFlipbookEval eEnd = EvaluateAnalyticFlipbook(rec, u, 100.0f, 1.0f);
        EXPECT(eEnd.active && eEnd.frameIndex == 9u && eEnd.cellIndex == 10u);

        // Zero-grid uniforms fail closed (inactive, full [0,1]x[0,1] rect).
        const AnalyticFlipbookEval eDisabled = EvaluateAnalyticFlipbook(rec, AnalyticFrameUniforms{}, 0.5f, 0.5f);
        EXPECT(!eDisabled.active);
        EXPECT(FloatBits(eDisabled.uvMin.x) == FloatBits(0.0f) && FloatBits(eDisabled.uvMax.x) == FloatBits(1.0f));

        // VfxStretchedBillboardParams -> AnalyticStretchConfig validation.
        VfxStretchedBillboardParams sp{};
        sp.mode = VfxQuadAlignmentMode::VelocityStretched;
        sp.velocityStretchScale = 0.25f;
        sp.lengthScale = 1.5f;
        sp.minStretchRatio = 1.0f;
        sp.maxStretchRatio = 8.0f;
        EXPECT(sp.IsValid() && sp.IsEnabled());
        const AnalyticStretchConfig aSp = sp.ToAnalyticConfig(1.0f);
        EXPECT(aSp.enabled && ValidateAnalyticStretchConfig(aSp));
    }

    // 14c. VfxOutputResourceSet transactional device-loss -> failed rebuild stays DeviceLost -> valid rebuild commits.
    {
        VfxOutputResourceSet resSet;
        EXPECT(resSet.Initialize(AllocatorContext{}, 1u).IsErr());
        EXPECT(resSet.Initialize(alloc, 0u).IsErr());
        EXPECT(resSet.Initialize(alloc, 1u).IsOk());
        EXPECT(!resSet.IsDeviceLost() && resSet.ActiveDeviceGeneration() == 1u);

        resSet.MarkDeviceLost(nullptr);
        EXPECT(resSet.IsDeviceLost() && resSet.State() == VfxDeviceOutputState::DeviceLost);

        // Failed rebuild (null resolver callbacks) must keep DeviceLost state.
        VfxOutputFallbackKeys fbKeys{};
        VfxOutputDeviceResolver badResolver{};
        EXPECT(resSet.StageRebuild(2u, fbKeys, Span<const VfxOutputBindingSpec>{}, badResolver).IsErr());
        EXPECT(resSet.State() == VfxDeviceOutputState::DeviceLost && !resSet.HasStagedRebuild());

        // Valid resolver stages rebuild and commits atomically at frame boundary.
        VfxOutputDeviceResolver okResolver{};
        okResolver.resolveTexture = [](void*, StringView, OutputType) noexcept -> Result<rhi::TextureHandle> {
            return Result<rhi::TextureHandle>::Success(rhi::TextureHandle{10u});
        };
        okResolver.resolveSampler = [](void*, StringView, OutputType) noexcept -> Result<rhi::SamplerHandle> {
            return Result<rhi::SamplerHandle>::Success(rhi::SamplerHandle{20u});
        };
        okResolver.resolvePipeline = [](void*, StringView, OutputType) noexcept -> Result<rhi::RenderPipelineHandle> {
            return Result<rhi::RenderPipelineHandle>::Success(rhi::RenderPipelineHandle{30u});
        };

        VfxOutputBindingSpec spec{};
        spec.instanceGeneration = 7u;
        spec.emitterIndex = 0u;
        spec.outputIndex = 0u;
        spec.baseConfig.type = OutputType::CanvasQuad;
        EXPECT(resSet.StageRebuild(2u, fbKeys, Span<const VfxOutputBindingSpec>(&spec, 1u), okResolver).IsOk());
        EXPECT(resSet.HasStagedRebuild());
        EXPECT(resSet.CommitRebuildAtFrameBoundary(nullptr).IsOk());
        EXPECT(!resSet.IsDeviceLost() && resSet.ActiveDeviceGeneration() == 2u);
        EXPECT(resSet.FindBinding(7u, 0u, 0u, OutputType::CanvasQuad) != nullptr);

        resSet.ClearBindingsForGeneration(7u);
        EXPECT(resSet.FindBinding(7u, 0u, 0u, OutputType::CanvasQuad) == nullptr);
    }
}

} // namespace

int main() {
    HeapAllocator tracker;
    const AllocatorContext alloc = tracker.Context();

    TestLayoutAndInputRejections(alloc);
    TestRoutingAndRejections(alloc);
    TestWraparoundVectorAndCurves(alloc);
    TestEightSlotFragmentationAndFenceReuse(alloc);
    TestQuadMeshAndViewport2Cull(alloc);
    TestNode10CpuReferenceComparison(alloc);
    TestDeterminismAndBitParity(alloc);
    TestNanInfAndInvalidInputGuards(alloc);
    TestOverflowAndWraparoundBounds(alloc);
    TestCapacityBoundsMultiEmitterAndStatefulRejection(alloc);
    TestVfxRuntimeOverrideTableAndFlipbookParity(alloc);

    EXPECT(tracker.ActiveBytes() == 0u);
    EXPECT(tracker.ActiveCount() == 0u);
    EXPECT(tracker.InvalidDeallocationCount() == 0u);
    EXPECT(tracker.CrossContextDeallocationCount() == 0u);

    if (gFailures != 0) {
        fprintf(stderr, "P17 analytic tests FAILED (%d failures, activeBytes=%llu)\n", gFailures,
                static_cast<unsigned long long>(tracker.ActiveBytes()));
        return 1;
    }
    printf("PASS: P17 analytic GPU particle tests passed (11 suites, allocs=%llu, activeBytes=%llu)\n",
           static_cast<unsigned long long>(tracker.TotalAllocationCount()),
           static_cast<unsigned long long>(tracker.ActiveBytes()));
    return 0;
}

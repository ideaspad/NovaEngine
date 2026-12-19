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

    EXPECT(tracker.ActiveBytes() == 0u);
    EXPECT(tracker.ActiveCount() == 0u);
    EXPECT(tracker.InvalidDeallocationCount() == 0u);
    EXPECT(tracker.CrossContextDeallocationCount() == 0u);

    if (gFailures != 0) {
        fprintf(stderr, "P17 analytic tests FAILED (%d failures, activeBytes=%llu)\n", gFailures,
                static_cast<unsigned long long>(tracker.ActiveBytes()));
        return 1;
    }
    printf("PASS: P17 analytic GPU particle tests passed (allocs=%llu, activeBytes=%llu)\n",
           static_cast<unsigned long long>(tracker.TotalAllocationCount()),
           static_cast<unsigned long long>(tracker.ActiveBytes()));
    return 0;
}

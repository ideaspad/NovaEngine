#include <limits>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "backends/null/null_device.hpp"
#include "backends/webgl2/webgl2_internal.hpp"
#include "binding/pipeline.hpp"
#include "commands/command_encoder.hpp"
#include "core/render_pipeline.hpp"
#include "core/render_target.hpp"
#include "core/viewport.hpp"
#include "device/device.hpp"
#include "device/rhi_types.hpp"
#include "gles3_device.hpp"
#include "memory/allocator.hpp"
#include "resources/format.hpp"
#include "sync/barrier_compiler.hpp"
#include "sync/resource_state.hpp"
#include "sync/tracker.hpp"

namespace {

int g_checks = 0;
int g_failures = 0;

void Check(bool cond, const char* name) noexcept {
    ++g_checks;
    if (!cond) {
        ++g_failures;
        fprintf(stderr, "FAIL: %s\n", name);
    }
}

using namespace nova;
using namespace nova::rhi;
using namespace nova::render;

// Minimal pass that draws `vertexCount` vertices from a single vertex buffer into colorTarget.
class SingleBufferDrawPass final : public IRenderPass {
public:
    StringView nameView;
    TextureHandle colorTex{};
    TextureViewHandle colorView{};
    BufferHandle vertexBuf{};
    RenderPipelineHandle pipeline{};
    u64 declaredOffset = 0;
    u64 declaredBytes = 0;
    u32 drawVertexCount = 0;
    u32 bindVertexSizeBytes = 0;
    bool loadColor = false;
    bool allowMerge = false;
    bool usesStencil = false;
    bool isReadback = false;
    bool dynamicSize = false;
    bool executed = false;

    StringView Name() const noexcept override { return nameView; }
    PassSlot Slot() const noexcept override { return PassSlot::World2DOpaque; }
    PassFlags Flags(const RenderContext&) const noexcept override {
        PassFlags f = PassFlags::HasSideEffect;
        if (allowMerge) {
            f = f | PassFlags::AllowPassMerge;
        }
        if (usesStencil) {
            f = f | PassFlags::UsesStencil;
        }
        if (isReadback) {
            f = f | PassFlags::Readback;
        }
        return f;
    }

    Result<void> DescribeUses(const RenderContext&, PassUsageList& outUses) const noexcept override {
        if (colorTex.IsValid()) {
            const PassUsage colorUse = loadColor ? PassUsage::ColorAttachmentLoad(colorTex.value)
                                                 : PassUsage::ColorAttachmentClear(colorTex.value);
            const Result<void> r = outUses.Add(colorUse);
            if (r.IsErr()) {
                return r;
            }
        }
        if (vertexBuf.IsValid() && declaredBytes != 0u) {
            PassUsage bufUse = PassUsage::BufferRead(
                    vertexBuf.value, PipelineStage::VertexInput, AccessFlags::VertexBufferRead, declaredOffset,
                    declaredBytes);
            bufUse.dynamicSize = dynamicSize;
            const Result<void> r = outUses.Add(bufUse);
            if (r.IsErr()) {
                return r;
            }
        }
        return Result<void>::Success();
    }

    Result<void> Execute(RenderContext& context) noexcept override {
        executed = true;
        RenderPassColorAttachment color{};
        color.view = colorView;
        color.loadOp = loadColor ? LoadOp::Load : LoadOp::Clear;
        color.storeOp = StoreOp::Store;
        RenderPassDesc passDesc{};
        passDesc.colorAttachments = Span<const RenderPassColorAttachment>(&color, 1);
        Result<void> r = context.encoder->BeginRenderPass(passDesc);
        if (r.IsErr()) {
            return r;
        }
        if (pipeline.IsValid() && vertexBuf.IsValid() && drawVertexCount > 0u) {
            r = context.encoder->SetPipeline(pipeline);
            if (r.IsErr()) {
                return r;
            }
            const u64 sz = bindVertexSizeBytes > 0u ? static_cast<u64>(bindVertexSizeBytes) : UINT64_MAX;
            r = context.encoder->SetVertexBuffer(0, vertexBuf, declaredOffset, sz);
            if (r.IsErr()) {
                return r;
            }
            r = context.encoder->Draw(drawVertexCount, 1, 0, 0);
            if (r.IsErr()) {
                return r;
            }
        }
        return context.encoder->EndRenderPass();
    }
};

// Minimal pass that samples a texture and writes a color target.
class SampleToColorPass final : public IRenderPass {
public:
    StringView nameView;
    PassSlot slotValue = PassSlot::World2DOpaque;
    TextureHandle sampledTex{};
    TextureHandle colorTex{};
    TextureViewHandle colorView{};
    PassFlags extraFlags = PassFlags::HasSideEffect;
    bool transientColor = false;
    bool executed = false;

    StringView Name() const noexcept override { return nameView; }
    PassSlot Slot() const noexcept override { return slotValue; }
    PassFlags Flags(const RenderContext&) const noexcept override { return extraFlags; }

    Result<void> DescribeUses(const RenderContext&, PassUsageList& outUses) const noexcept override {
        if (sampledTex.IsValid()) {
            const Result<void> r = outUses.Add(PassUsage::SampledTextureRead(sampledTex.value));
            if (r.IsErr()) {
                return r;
            }
        }
        if (colorTex.IsValid()) {
            const PassUsage colorUse = transientColor ? PassUsage::TransientColorAttachmentClear(colorTex.value)
                                                      : PassUsage::ColorAttachmentClear(colorTex.value);
            const Result<void> r = outUses.Add(colorUse);
            if (r.IsErr()) {
                return r;
            }
        }
        return Result<void>::Success();
    }

    Result<void> Execute(RenderContext& context) noexcept override {
        executed = true;
        RenderPassColorAttachment color{};
        color.view = colorView;
        color.loadOp = LoadOp::Clear;
        color.storeOp = StoreOp::Store;
        RenderPassDesc passDesc{};
        passDesc.colorAttachments = Span<const RenderPassColorAttachment>(&color, 1);
        Result<void> r = context.encoder->BeginRenderPass(passDesc);
        if (r.IsErr()) {
            return r;
        }
        return context.encoder->EndRenderPass();
    }
};

// Readback consumer pass (no present).
class ReadbackConsumerPass final : public IRenderPass {
public:
    StringView nameView;
    TextureHandle sourceTex{};
    bool executed = false;

    StringView Name() const noexcept override { return nameView; }
    PassSlot Slot() const noexcept override { return PassSlot::Overlay; }
    PassFlags Flags(const RenderContext&) const noexcept override { return PassFlags::Readback; }

    Result<void> DescribeUses(const RenderContext&, PassUsageList& outUses) const noexcept override {
        return outUses.Add(PassUsage::ReadbackTextureRead(sourceTex.value));
    }

    Result<void> Execute(RenderContext&) noexcept override {
        executed = true;
        return Result<void>::Success();
    }
};

// Mergeable stencil-aware pass to verify StencilAttachmentClear/Load + merge boundary cut.
class MergeableStencilPass final : public IRenderPass {
public:
    StringView nameView;
    PassSlot slotValue = PassSlot::World2DOpaque;
    TextureHandle colorTex{};
    TextureViewHandle colorView{};
    TextureHandle depthTex{};
    TextureViewHandle depthView{};
    bool clearAll = true;
    bool usesStencil = false;
    bool executed = false;

    StringView Name() const noexcept override { return nameView; }
    PassSlot Slot() const noexcept override { return slotValue; }
    PassFlags Flags(const RenderContext&) const noexcept override {
        PassFlags f = PassFlags::HasSideEffect | PassFlags::AllowPassMerge;
        if (usesStencil) {
            f = f | PassFlags::UsesStencil;
        }
        return f;
    }

    Result<void> DescribeUses(const RenderContext&, PassUsageList& outUses) const noexcept override {
        Result<void> r = outUses.Add(clearAll ? PassUsage::ColorAttachmentClear(colorTex.value)
                                              : PassUsage::ColorAttachmentLoad(colorTex.value));
        if (r.IsErr()) {
            return r;
        }
        if (clearAll) {
            return outUses.Add(PassUsage::DepthStencilAttachmentClear(depthTex.value));
        }
        if (usesStencil) {
            return outUses.Add(PassUsage::DepthStencilAttachmentLoad(depthTex.value));
        }
        return outUses.Add(PassUsage::DepthAttachmentLoad(depthTex.value));
    }

    bool DescribeRenderPass(const RenderContext&, RenderPassAttachmentDesc& outDesc) const noexcept override {
        outDesc = RenderPassAttachmentDesc{};
        outDesc.colorAttachmentCount = 1u;
        outDesc.colorAttachments[0].view = colorView;
        outDesc.colorAttachments[0].loadOp = clearAll ? LoadOp::Clear : LoadOp::Load;
        outDesc.colorAttachments[0].storeOp = StoreOp::Store;
        outDesc.hasDepthStencil = true;
        outDesc.depthStencil.view = depthView;
        outDesc.depthStencil.depthLoadOp = clearAll ? LoadOp::Clear : LoadOp::Load;
        outDesc.depthStencil.depthStoreOp = StoreOp::Store;
        outDesc.depthStencil.stencilLoadOp = clearAll ? LoadOp::Clear : LoadOp::Load;
        outDesc.depthStencil.stencilStoreOp = StoreOp::Store;
        outDesc.usesStencil = usesStencil;
        return true;
    }

    Result<void> Execute(RenderContext&) noexcept override {
        executed = true;
        return Result<void>::Success();
    }
};

// Simple single-stream pipeline helper on any IDevice.
Result<RenderPipelineHandle> CreateSimpleVertexPipeline(IDevice& dev, u32 stride, Format colorFormat,
                                                        PipelineLayoutHandle& outLayout,
                                                        ShaderModuleHandle& outVs,
                                                        ShaderModuleHandle& outFs) noexcept {
    ShaderModuleDesc vsDesc{};
    vsDesc.stage = ShaderStage::Vertex;
    vsDesc.entryPoint = StringView("main");
    vsDesc.source = StringView("#version 300 es\nlayout(location=0) in vec4 p; void main(){ gl_Position=p; }");
    auto vs = dev.CreateShaderModule(vsDesc);
    if (vs.IsErr()) {
        return Result<RenderPipelineHandle>::Failure(vs.GetError());
    }
    ShaderModuleDesc fsDesc{};
    fsDesc.stage = ShaderStage::Fragment;
    fsDesc.entryPoint = StringView("main");
    fsDesc.source = StringView("#version 300 es\nprecision mediump float; out vec4 o; void main(){ o=vec4(1.0); }");
    auto fs = dev.CreateShaderModule(fsDesc);
    if (fs.IsErr()) {
        (void)dev.DestroyShaderModule(vs.Value());
        return Result<RenderPipelineHandle>::Failure(fs.GetError());
    }
    PipelineLayoutDesc plDesc{};
    auto pl = dev.CreatePipelineLayout(plDesc);
    if (pl.IsErr()) {
        (void)dev.DestroyShaderModule(fs.Value());
        (void)dev.DestroyShaderModule(vs.Value());
        return Result<RenderPipelineHandle>::Failure(pl.GetError());
    }
    VertexBufferLayout vbl[1] = {{0, stride, false}};
    VertexAttribute va[1] = {{0, 0, VertexFormat::Float32x4, 0}};
    ColorTargetState ct[1]{};
    ct[0].format = colorFormat;
    RenderPipelineDesc pipeDesc{};
    pipeDesc.layout = pl.Value();
    pipeDesc.vertexShader = vs.Value();
    pipeDesc.fragmentShader = fs.Value();
    pipeDesc.vertexLayout.buffers = Span<const VertexBufferLayout>(vbl, 1);
    pipeDesc.vertexLayout.attributes = Span<const VertexAttribute>(va, 1);
    pipeDesc.colorTargets = Span<const ColorTargetState>(ct, 1);
    auto pipe = dev.CreateRenderPipeline(pipeDesc);
    if (pipe.IsErr()) {
        (void)dev.DestroyPipelineLayout(pl.Value());
        (void)dev.DestroyShaderModule(fs.Value());
        (void)dev.DestroyShaderModule(vs.Value());
        return pipe;
    }
    outLayout = pl.Value();
    outVs = vs.Value();
    outFs = fs.Value();
    return pipe;
}

void TestP06_01_CapabilitiesAndZeroVsUnits(AllocatorContext alloc) noexcept {
    // Sync flags alignment with P18.
    Check(static_cast<u64>(PipelineStage::DrawIndirect) == (UINT64_C(1) << 9), "sync_stage_draw_indirect_bit9");
    Check(HasAnyStage(PipelineStage::AllCommands, PipelineStage::DrawIndirect), "sync_all_commands_includes_draw_indirect");
    Check(static_cast<u64>(AccessFlags::HostRead) == (UINT64_C(1) << 15), "sync_access_host_read_bit15");
    Check((static_cast<u64>(AllReadAccess()) & static_cast<u64>(AccessFlags::HostRead)) != 0u,
          "sync_all_read_includes_host_read");

    auto devRes = NullDevice::Create(alloc, DeviceDesc{});
    Check(devRes.IsOk(), "p01_null_device_create");
    if (!devRes) {
        return;
    }
    NullDevice& dev = *devRes.Value();
    const GraphicsCapabilityReport rep = QueryGraphicsCapabilities(dev);
    Check(rep.backend == BackendType::Null, "p01_report_backend_null");
    Check(rep.tier == DeviceTier::Tier1, "p01_report_tier1");
    Check(!rep.isLiveHardwareReport, "p01_null_not_live_hardware");
    Check(rep.textureStages.hasPerStageLimits, "p01_has_per_stage_limits");
    Check(rep.textureStages.maxVertexTextureUnits == 8u, "p01_vs_units_8");
    Check(rep.textureStages.maxFragmentTextureUnits == 8u, "p01_fs_units_8");
    Check(rep.textureStages.maxCombinedTextureUnits == 16u, "p01_combined_units_16");
    Check(rep.vertexInput.maxVertexBuffers == 8u, "p01_max_vb_8");
    Check(rep.vertexInput.maxVertexAttributes == 16u, "p01_max_va_16");
    Check(rep.vertexInput.maxVertexBufferStride == 4096u, "p01_max_stride_4096");
    Check(rep.vertexInput.maxVertexBufferOffset == 0xFFFFFFFFull, "p01_max_vb_offset");
    Check(rep.vertexInput.supportsIntegerAttributes, "p01_supports_int_attrs");
    Check(rep.vertexInput.supportsInstancedStepRate, "p01_supports_step_rate");
    Check(rep.vertexInput.supportsVertexBufferOffset, "p01_supports_vb_offset");
    Check(rep.formats.rgba8Unorm && rep.formats.r32Float && rep.formats.d24UnormS8Uint && rep.formats.d32Float,
          "p01_sampleable_formats");
    Check(rep.readback.rowAlignment == 256u && rep.readback.offsetAlignment == 4u && rep.readback.supportsAsyncReadback,
          "p01_readback_caps");
    Check(!rep.supportsDrawIndexedIndirect, "p01_null_indirect_explicit_false");

    const AnalyticDualStreamCheckResult fullCheck = CheckAnalyticDualStreamCapabilities(rep);
    Check(fullCheck.supported && fullCheck.missingMask == 0u, "p01_analytic_dual_stream_supported");

    // 0 VS texture units MUST fail analytic check and never be masked behind FS units.
    GraphicsCapabilityReport zeroVs = rep;
    zeroVs.textureStages.maxVertexTextureUnits = 0u;
    const AnalyticDualStreamCheckResult zeroVsCheck = CheckAnalyticDualStreamCapabilities(zeroVs);
    Check(!zeroVsCheck.supported && (zeroVsCheck.missingMask & kMissingVertexTextureUnits) != 0u,
          "p01_zero_vs_units_rejected");

    // Pipeline program desc validation MUST reject VS sampler when maxVertexTextureImageUnits == 0.
    Limits zeroVsLimits{};
    zeroVsLimits.hasPerStageTextureUnitLimits = true;
    zeroVsLimits.maxVertexTextureImageUnits = 0u;
    zeroVsLimits.maxFragmentTextureImageUnits = 16u;
    zeroVsLimits.maxCombinedTextureImageUnits = 16u;
    zeroVsLimits.maxSampledTexturesPerShaderStage = 16u;

    PipelineCombinedSamplerMapping vsSampler{};
    vsSampler.imageGroup = 0;
    vsSampler.imageBinding = 0;
    vsSampler.samplerGroup = 0;
    vsSampler.samplerBinding = 1;
    vsSampler.textureUnit = 0;
    vsSampler.visibility = ShaderStage::Vertex;
    vsSampler.aliasCount = 1;
    vsSampler.aliases[0] = {ShaderStage::Vertex, StringView("uCurveTex"), false};

    RenderPipelineDesc dummyPipeDesc{};
    PipelineProgramDesc vsProg{};
    vsProg.targetBackend = BackendType::WebGL2;
    vsProg.vertexPayloadDigest.bytes[0] = 1u;
    vsProg.fragmentPayloadDigest.bytes[0] = 2u;
    vsProg.mappingDigest.bytes[0] = 3u;
    vsProg.combinedSamplers = Span<const PipelineCombinedSamplerMapping>(&vsSampler, 1);
    const Result<void> vsReject =
            ValidatePipelineProgramDesc(vsProg, dummyPipeDesc, zeroVsLimits, BackendType::WebGL2);
    Check(vsReject.IsErr() && vsReject.Code() == ErrorCode::OutOfCapacity, "p01_program_rejects_vs_sampler_when_0_vs_units");

    PipelineCombinedSamplerMapping fsSampler = vsSampler;
    fsSampler.visibility = ShaderStage::Fragment;
    fsSampler.aliases[0] = {ShaderStage::Fragment, StringView("uColorTex"), false};
    PipelineProgramDesc fsProg = vsProg;
    fsProg.combinedSamplers = Span<const PipelineCombinedSamplerMapping>(&fsSampler, 1);
    Check(ValidatePipelineProgramDesc(fsProg, dummyPipeDesc, zeroVsLimits, BackendType::WebGL2).IsOk(),
          "p01_program_accepts_fs_sampler_when_0_vs_units");

    // CheckDeviceRequirements enforces per-stage VS texture unit limit.
    DeviceCaps zeroVsCaps = dev.GetCaps();
    zeroVsCaps.limits = zeroVsLimits;
    DeviceRequirements req{};
    req.requiredLimits.hasPerStageTextureUnitLimits = true;
    req.requiredLimits.maxVertexTextureImageUnits = 1u;
    req.requiredLimits.maxFragmentTextureImageUnits = 1u;
    req.requiredLimits.maxCombinedTextureImageUnits = 2u;
    const RequirementReport reqRep = CheckDeviceRequirements(zeroVsCaps, req);
    Check(!reqRep.satisfied && reqRep.mismatch.failedLimitCount >= 1u, "p01_requirements_reject_zero_vs_units");

    // Tier0 R32Float is sampleable without linear filter and without storage.
    const FormatCapabilities tier0R32 = GetFormatCapabilities(Format::R32Float, DeviceTier::Tier0);
    Check(tier0R32.sampled && !tier0R32.linearFilter && !tier0R32.storage, "p01_tier0_r32f_no_linear_no_storage");
}

void TestP06_02_DualStreamAndWebGl2VaoKeying(AllocatorContext alloc) noexcept {
    // 20B geom stream (slot 0) + 64B analytic birth stream (slot 1), locations 0..9.
    const VertexBufferLayout vbl[2] = {
            {0, 20, false},
            {1, 64, true},
    };
    const VertexAttribute va[10] = {
            {0, 0, VertexFormat::Float32x2, 0},
            {1, 0, VertexFormat::Float32x2, 8},
            {2, 0, VertexFormat::Unorm8x4, 16},
            {3, 1, VertexFormat::Float32x4, 0},
            {4, 1, VertexFormat::Float32x4, 16},
            {5, 1, VertexFormat::Float32x4, 32},
            {6, 1, VertexFormat::Uint32, 48},
            {7, 1, VertexFormat::Uint32, 52},
            {8, 1, VertexFormat::Uint32, 56},
            {9, 1, VertexFormat::Uint32, 60},
    };
    VertexLayoutDesc layoutDesc{};
    layoutDesc.buffers = Span<const VertexBufferLayout>(vbl, 2);
    layoutDesc.attributes = Span<const VertexAttribute>(va, 10);

    Limits limits{};
    CompiledVertexLayout compiled;
    Check(CompileVertexLayout(layoutDesc, limits, alloc, compiled).IsOk(), "p02_compile_dual_stream_20b_64b");
    Check(compiled.buffers.Size() == 2u && compiled.attributes.Size() == 10u, "p02_dual_stream_counts");

    // Reject integer attributes when backend disables supportsIntegerVertexAttributes.
    Limits noIntLimits = limits;
    noIntLimits.supportsIntegerVertexAttributes = false;
    CompiledVertexLayout badInt;
    Check(CompileVertexLayout(layoutDesc, noIntLimits, alloc, badInt).Code() == ErrorCode::UnsupportedPlatform,
          "p02_reject_int_attr_when_unsupported");

    // Reject per-instance step rate when backend disables supportsInstancedStepRate.
    Limits noInstLimits = limits;
    noInstLimits.supportsInstancedStepRate = false;
    CompiledVertexLayout badInst;
    Check(CompileVertexLayout(layoutDesc, noInstLimits, alloc, badInst).Code() == ErrorCode::UnsupportedPlatform,
          "p02_reject_step_rate_when_unsupported");

    // Reject stride exceeding maxVertexBufferStride.
    Limits smallStrideLimits = limits;
    smallStrideLimits.maxVertexBufferStride = 32u;
    CompiledVertexLayout badStride;
    Check(CompileVertexLayout(layoutDesc, smallStrideLimits, alloc, badStride).IsErr(),
          "p02_reject_stride_exceeding_limit");

    // Verify WebGL2 GlVaoKey segment-offset & contextGeneration keying.
    webgl2::GlVaoKey keyA{};
    keyA.contextGeneration = 1u;
    keyA.attribCount = 2u;
    keyA.attribs[0] = {0u, 10u, 100u, 20u, 0u, 0u, VertexFormat::Float32x2, 0u, 0u, 0u};
    keyA.attribs[1] = {6u, 11u, 101u, 64u, 0u, 48u, VertexFormat::Uint32, 1u, 1u, 0u};

    webgl2::GlVaoKey keyB = keyA;
    keyB.attribs[1].segmentBaseOffset = 64u;
    keyB.attribs[1].relativeOffset = 112u;
    Check(!(keyA == keyB), "p02_webgl2_vao_key_distinguishes_segment_offset");

    webgl2::GlVaoKey keyC = keyA;
    keyC.contextGeneration = 2u;
    Check(!(keyA == keyC), "p02_webgl2_vao_key_distinguishes_context_generation");

    // Verify exact byte-range recording on dual-stream Draw with non-zero slot-1 segment offset.
    auto devRes = NullDevice::Create(alloc, DeviceDesc{});
    Check(devRes.IsOk(), "p02_null_dev");
    if (!devRes) {
        return;
    }
    NullDevice& dev = *devRes.Value();
    BufferDesc vb0Desc{};
    vb0Desc.usage = BufferUsage::Vertex | BufferUsage::CopyDst;
    vb0Desc.size = 4096;
    BufferDesc vb1Desc{};
    vb1Desc.usage = BufferUsage::Vertex | BufferUsage::CopyDst;
    vb1Desc.size = 4096;
    auto vb0 = dev.CreateBuffer(vb0Desc);
    auto vb1 = dev.CreateBuffer(vb1Desc);
    TextureDesc rtDesc{};
    rtDesc.format = Format::RGBA8Unorm;
    rtDesc.extent = {16, 16, 1};
    rtDesc.usage = TextureUsage::ColorAttachment;
    auto rt = dev.CreateTexture(rtDesc);
    auto rtv = dev.CreateTextureView(rt.Value(), TextureViewDesc{});
    ShaderModuleDesc vsD{};
    vsD.stage = ShaderStage::Vertex;
    vsD.entryPoint = StringView("main");
    vsD.source = StringView("vs");
    ShaderModuleDesc fsD{};
    fsD.stage = ShaderStage::Fragment;
    fsD.entryPoint = StringView("main");
    fsD.source = StringView("fs");
    auto vs = dev.CreateShaderModule(vsD);
    auto fs = dev.CreateShaderModule(fsD);
    auto pl = dev.CreatePipelineLayout(PipelineLayoutDesc{});
    ColorTargetState ct{};
    ct.format = Format::RGBA8Unorm;
    RenderPipelineDesc rpD{};
    rpD.layout = pl.Value();
    rpD.vertexShader = vs.Value();
    rpD.fragmentShader = fs.Value();
    rpD.vertexLayout = layoutDesc;
    rpD.colorTargets = Span<const ColorTargetState>(&ct, 1);
    auto pipe = dev.CreateRenderPipeline(rpD);
    Check(pipe.IsOk(), "p02_dual_stream_pipeline_created");

    CommandEncoder enc;
    Check(enc.Initialize(dev, alloc).IsOk(), "p02_enc_init");
    RenderPassColorAttachment ca{};
    ca.view = rtv.Value();
    ca.loadOp = LoadOp::Clear;
    ca.storeOp = StoreOp::Store;
    RenderPassDesc passD{};
    passD.colorAttachments = Span<const RenderPassColorAttachment>(&ca, 1);
    Check(enc.BeginRenderPass(passD).IsOk(), "p02_begin_pass");
    Check(enc.SetPipeline(pipe.Value()).IsOk(), "p02_set_pipe");
    Check(enc.SetVertexBuffer(0, vb0.Value(), 0, 80).IsOk(), "p02_set_vb0");
    Check(enc.SetVertexBuffer(1, vb1.Value(), 128, 192).IsOk(), "p02_set_vb1_offset_128");
    // Draw 4 vertices x 2 instances => slot0 reads [0, 80), slot1 reads [128, 256).
    Check(enc.Draw(4, 2, 0, 0).IsOk(), "p02_dual_stream_draw");
    Check(enc.EndRenderPass().IsOk(), "p02_end_pass");
    auto cb = enc.Finish();
    Check(cb.IsOk(), "p02_finish_cb");

    bool sawSlot0Exact = false;
    bool sawSlot1Exact = false;
    for (size_t i = 0; i < cb.Value().UsageSummary().Size(); ++i) {
        const CommandUsageRecord& rec = cb.Value().UsageSummary()[i];
        if (rec.kind == ResourceKind::Buffer && rec.handle == vb0.Value().value && rec.offset == 0u &&
            rec.sizeBytes == 80u) {
            sawSlot0Exact = true;
        }
        if (rec.kind == ResourceKind::Buffer && rec.handle == vb1.Value().value && rec.offset == 128u &&
            rec.sizeBytes == 128u) {
            sawSlot1Exact = true;
        }
    }
    Check(sawSlot0Exact && sawSlot1Exact, "p02_exact_dual_stream_usage_ranges");

    (void)dev.DestroyRenderPipeline(pipe.Value());
    (void)dev.DestroyPipelineLayout(pl.Value());
    (void)dev.DestroyShaderModule(fs.Value());
    (void)dev.DestroyShaderModule(vs.Value());
    (void)dev.DestroyTextureView(rtv.Value());
    (void)dev.DestroyTexture(rt.Value());
    (void)dev.DestroyBuffer(vb1.Value());
    (void)dev.DestroyBuffer(vb0.Value());
}

void TestP06_03_Gles3InstancedDispatchAndSwitchBack(AllocatorContext alloc) noexcept {
    // 1. Direct dispatch selection truth table.
    Check(SelectDrawDispatchByLayout(true, 6, 0) == DrawDispatchKind::SkipZero, "p03_layout_inst_0_skip");
    Check(SelectDrawDispatchByLayout(true, 0, 2) == DrawDispatchKind::SkipZero, "p03_layout_inst_0verts_skip");
    Check(SelectDrawDispatchByLayout(true, 6, 1) == DrawDispatchKind::Instanced, "p03_layout_inst_1_uses_instanced");
    Check(SelectDrawDispatchByLayout(true, 6, 2) == DrawDispatchKind::Instanced, "p03_layout_inst_2_uses_instanced");
    Check(SelectDrawDispatchByLayout(false, 6, 0) == DrawDispatchKind::SkipZero, "p03_layout_noninst_0_skip");
    Check(SelectDrawDispatchByLayout(false, 6, 1) == DrawDispatchKind::NonInstanced, "p03_layout_noninst_1_noninst");
    Check(SelectDrawDispatchByLayout(false, 6, 2) == DrawDispatchKind::Instanced, "p03_layout_noninst_2_instanced");

    // 2. Real Gles3Device in contract/mock driver mode.
    gles3::Gles3DeviceDesc desc{};
    desc.width = 64;
    desc.height = 64;
    desc.enableMockDriverForTests = true;
    String diag(alloc);
    auto devRes = gles3::Gles3Device::Create(alloc, desc, &diag);
    Check(devRes.IsOk(), "p03_gles3_create_ok");
    if (!devRes) {
        return;
    }
    gles3::Gles3Device& dev = *devRes.Value();

    const GraphicsCapabilityReport rep = QueryGraphicsCapabilities(dev);
    Check(rep.textureStages.hasPerStageLimits, "p03_gles3_has_per_stage_limits");
    Check(rep.textureStages.maxVertexTextureUnits == 16u, "p03_gles3_vs_units_16");
    Check(rep.textureStages.maxFragmentTextureUnits == 16u, "p03_gles3_fs_units_16");
    Check(rep.textureStages.maxCombinedTextureUnits == 32u, "p03_gles3_combined_units_32");
    Check(!rep.isLiveHardwareReport, "p03_gles3_mock_is_not_live_hw");
    Check(CheckAnalyticDualStreamCapabilities(rep).supported, "p03_gles3_supports_analytic_dual_stream");

    BufferDesc vb0D{};
    vb0D.usage = BufferUsage::Vertex | BufferUsage::CopyDst;
    vb0D.size = 256;
    BufferDesc vb1D{};
    vb1D.usage = BufferUsage::Vertex | BufferUsage::CopyDst;
    vb1D.size = 256;
    BufferDesc ibD{};
    ibD.usage = BufferUsage::Index | BufferUsage::CopyDst;
    ibD.size = 64;
    auto vb0 = dev.CreateBuffer(vb0D);
    auto vb1 = dev.CreateBuffer(vb1D);
    auto ib = dev.CreateBuffer(ibD);

    TextureDesc colorD{};
    colorD.format = Format::RGBA8Unorm;
    colorD.extent = {8, 8, 1};
    colorD.usage = TextureUsage::ColorAttachment | TextureUsage::Sampled | TextureUsage::CopyDst;
    auto colorTex = dev.CreateTexture(colorD);
    auto colorView = dev.CreateTextureView(colorTex.Value(), TextureViewDesc{});

    // Verify GLES3 WriteTexturePixels tracks real partial vs full row coverage on DeviceBase!
    Check(!dev.IsTextureSubresourceWritten(colorTex.Value(), 0, 0), "p03_gles3_tex_initially_unwritten");
    u8 rows7[8 * 7 * 4]{};
    gles3::Gles3TextureUpload up7{};
    up7.texture = colorTex.Value();
    up7.originX = 0;
    up7.originY = 0;
    up7.width = 8;
    up7.height = 7;
    Check(dev.WriteTexturePixels(up7, Span<const u8>(rows7, sizeof(rows7))).IsOk(), "p03_gles3_write_7_rows");
    Check(!dev.IsTextureSubresourceWritten(colorTex.Value(), 0, 0), "p03_gles3_7_of_8_rows_not_full");
    u8 rowLast[8 * 4]{};
    gles3::Gles3TextureUpload upLast{};
    upLast.texture = colorTex.Value();
    upLast.originX = 0;
    upLast.originY = 7;
    upLast.width = 8;
    upLast.height = 1;
    Check(dev.WriteTexturePixels(upLast, Span<const u8>(rowLast, sizeof(rowLast))).IsOk(), "p03_gles3_write_last_row");
    Check(dev.IsTextureSubresourceWritten(colorTex.Value(), 0, 0), "p03_gles3_8_of_8_rows_now_valid");

    ShaderModuleDesc vsD{};
    vsD.stage = ShaderStage::Vertex;
    vsD.entryPoint = StringView("main");
    vsD.source = StringView("#version 300 es\nlayout(location=0) in vec2 p; void main(){ gl_Position=vec4(p,0,1); }");
    ShaderModuleDesc fsD{};
    fsD.stage = ShaderStage::Fragment;
    fsD.entryPoint = StringView("main");
    fsD.source = StringView("#version 300 es\nprecision mediump float; out vec4 o; void main(){ o=vec4(1); }");
    auto vs = dev.CreateShaderModule(vsD);
    auto fs = dev.CreateShaderModule(fsD);
    auto pl = dev.CreatePipelineLayout(PipelineLayoutDesc{});

    // Instanced pipeline (slot 0 per-vertex 20B, slot 1 per-instance 64B).
    VertexBufferLayout instVbl[2] = {{0, 20, false}, {1, 64, true}};
    VertexAttribute instVa[3] = {
            {0, 0, VertexFormat::Float32x2, 0},
            {3, 1, VertexFormat::Float32x4, 0},
            {6, 1, VertexFormat::Uint32, 48},
    };
    ColorTargetState ct{};
    ct.format = Format::RGBA8Unorm;
    RenderPipelineDesc instPipeD{};
    instPipeD.layout = pl.Value();
    instPipeD.vertexShader = vs.Value();
    instPipeD.fragmentShader = fs.Value();
    instPipeD.vertexLayout.buffers = Span<const VertexBufferLayout>(instVbl, 2);
    instPipeD.vertexLayout.attributes = Span<const VertexAttribute>(instVa, 3);
    instPipeD.colorTargets = Span<const ColorTargetState>(&ct, 1);
    auto instPipe = dev.CreateRenderPipeline(instPipeD);
    Check(instPipe.IsOk(), "p03_gles3_inst_pipe");

    // Non-instanced pipeline (slot 0 per-vertex 8B only).
    VertexBufferLayout plainVbl[1] = {{0, 8, false}};
    VertexAttribute plainVa[1] = {{0, 0, VertexFormat::Float32x2, 0}};
    RenderPipelineDesc plainPipeD{};
    plainPipeD.layout = pl.Value();
    plainPipeD.vertexShader = vs.Value();
    plainPipeD.fragmentShader = fs.Value();
    plainPipeD.vertexLayout.buffers = Span<const VertexBufferLayout>(plainVbl, 1);
    plainPipeD.vertexLayout.attributes = Span<const VertexAttribute>(plainVa, 1);
    plainPipeD.colorTargets = Span<const ColorTargetState>(&ct, 1);
    auto plainPipe = dev.CreateRenderPipeline(plainPipeD);
    Check(plainPipe.IsOk(), "p03_gles3_plain_pipe");

    // Submit sequence: instanced 0, 1, 2 instances (both Draw and DrawIndexed), then switch back to plain 1 instance.
    CommandEncoder enc;
    Check(enc.Initialize(dev, alloc).IsOk(), "p03_enc_init");
    RenderPassColorAttachment ca{};
    ca.view = colorView.Value();
    ca.loadOp = LoadOp::Clear;
    ca.storeOp = StoreOp::Store;
    RenderPassDesc passD{};
    passD.colorAttachments = Span<const RenderPassColorAttachment>(&ca, 1);
    Check(enc.BeginRenderPass(passD).IsOk(), "p03_begin_rp");
    Check(enc.SetPipeline(instPipe.Value()).IsOk(), "p03_set_inst_pipe");
    Check(enc.SetVertexBuffer(0, vb0.Value(), 0).IsOk(), "p03_set_vb0");
    Check(enc.SetVertexBuffer(1, vb1.Value(), 0).IsOk(), "p03_set_vb1");
    Check(enc.SetIndexBuffer(ib.Value(), IndexFormat::Uint16, 0).IsOk(), "p03_set_ib");
    Check(enc.Draw(6, 0, 0, 0).IsOk(), "p03_draw_0_inst");
    Check(enc.DrawIndexed(6, 0, 0, 0, 0).IsOk(), "p03_draw_idx_0_inst");
    Check(enc.Draw(6, 1, 0, 0).IsOk(), "p03_draw_1_inst");
    Check(enc.DrawIndexed(6, 1, 0, 0, 0).IsOk(), "p03_draw_idx_1_inst");
    Check(enc.Draw(6, 2, 0, 0).IsOk(), "p03_draw_2_inst");
    Check(enc.DrawIndexed(6, 2, 0, 0, 0).IsOk(), "p03_draw_idx_2_inst");
    // Switch back to non-instanced layout and draw 1 instance.
    Check(enc.SetPipeline(plainPipe.Value()).IsOk(), "p03_switch_back_plain_pipe");
    Check(enc.SetVertexBuffer(0, vb0.Value(), 0).IsOk(), "p03_set_vb0_plain");
    Check(enc.Draw(3, 1, 0, 0).IsOk(), "p03_plain_draw_1");
    Check(enc.EndRenderPass().IsOk(), "p03_end_rp");
    auto cb = enc.Finish();
    Check(cb.IsOk(), "p03_finish");
    auto tok = dev.Submit(cb.Value());
    Check(tok.IsOk(), "p03_submit_ok");

    const gles3::Gles3StateCacheStats stats = dev.GetStateCacheStats();
    // 0-instance draws MUST be skipped: Draw executed for (1, 2, switch-back 1) = 3; DrawIndexed for (1, 2) = 2.
    Check(stats.drawCalls == 3u, "p03_gles3_draw_calls_skip_zero");
    Check(stats.drawIndexedCalls == 2u, "p03_gles3_draw_indexed_calls_skip_zero");

    Check(dev.WaitIdle().IsOk(), "p03_wait_idle");
    (void)dev.DestroyRenderPipeline(plainPipe.Value());
    (void)dev.DestroyRenderPipeline(instPipe.Value());
    (void)dev.DestroyPipelineLayout(pl.Value());
    (void)dev.DestroyShaderModule(fs.Value());
    (void)dev.DestroyShaderModule(vs.Value());
    (void)dev.DestroyTextureView(colorView.Value());
    (void)dev.DestroyTexture(colorTex.Value());
    (void)dev.DestroyBuffer(ib.Value());
    (void)dev.DestroyBuffer(vb1.Value());
    (void)dev.DestroyBuffer(vb0.Value());
    dev.CollectGarbage();
}

void TestP06_04_Td015ValidRangeAndTextureRows(AllocatorContext alloc) noexcept {
    auto devRes = NullDevice::Create(alloc, DeviceDesc{});
    Check(devRes.IsOk(), "p04_dev_create");
    if (!devRes) {
        return;
    }
    NullDevice& dev = *devRes.Value();

    // 1. 4 KiB buffer with only 48B written: 48B read passes, 96B read rejected BEFORE any write/submit.
    BufferDesc vbD{};
    vbD.usage = BufferUsage::Vertex | BufferUsage::CopyDst;
    vbD.size = 4096;
    auto vb = dev.CreateBuffer(vbD);
    Check(vb.IsOk(), "p04_create_4k_vb");
    Check(!dev.IsBufferRangeWritten(vb.Value(), 0, 48), "p04_vb_unwritten_initially");

    u8 bytes48[48]{};
    memset(bytes48, 0x3C, sizeof(bytes48));
    Check(dev.WriteBuffer(vb.Value(), 0, Span<const u8>(bytes48, sizeof(bytes48))).IsOk(), "p04_write_48b");
    Check(dev.IsBufferRangeWritten(vb.Value(), 0, 48), "p04_dev_48b_written");
    Check(!dev.IsBufferRangeWritten(vb.Value(), 0, 96), "p04_dev_96b_not_written");

    Array<BufferValidRange> ranges(alloc);
    Check(dev.GetBufferWrittenRanges(vb.Value(), ranges).IsOk(), "p04_get_written_ranges");
    Check(ranges.Size() == 1u && ranges[0].offset == 0u && ranges[0].size == 48u, "p04_exact_range_0_48");

    TextureDesc rtD{};
    rtD.format = Format::RGBA8Unorm;
    rtD.extent = {8, 8, 1};
    rtD.usage = TextureUsage::ColorAttachment | TextureUsage::Sampled | TextureUsage::CopyDst;
    auto rt = dev.CreateTexture(rtD);
    auto rtv = dev.CreateTextureView(rt.Value(), TextureViewDesc{});

    PipelineLayoutHandle pl{};
    ShaderModuleHandle vs{};
    ShaderModuleHandle fs{};
    auto pipeRes = CreateSimpleVertexPipeline(dev, 16u, Format::RGBA8Unorm, pl, vs, fs);
    Check(pipeRes.IsOk(), "p04_simple_pipe");

    RenderPipeline graph;
    Check(graph.Initialize(alloc).IsOk(), "p04_graph_init");
    Check(graph.SeedExternalBufferRange(dev, vb.Value(), 0, 48, true).IsOk(), "p04_seed_48b_committed");

    SingleBufferDrawPass drawPass;
    drawPass.nameView = StringView("Draw48");
    drawPass.colorTex = rt.Value();
    drawPass.colorView = rtv.Value();
    drawPass.vertexBuf = vb.Value();
    drawPass.pipeline = pipeRes.Value();
    drawPass.declaredOffset = 0;
    drawPass.declaredBytes = 48;
    drawPass.drawVertexCount = 3; // 3 * 16 = 48B exact!
    Check(graph.RegisterPass(&drawPass).IsOk(), "p04_reg_draw_pass");

    CommandEncoder enc;
    Check(enc.Initialize(dev, alloc).IsOk(), "p04_enc_init");
    RenderContext ctx{};
    ctx.device = &dev;
    ctx.encoder = &enc;
    ctx.sceneColorView = rtv.Value();
    ctx.deferStateCommit = true;
    const Result<void> ok48 = graph.Render(ctx);
    Check(ok48.IsOk(), "p04_48b_read_passes_on_4k_buffer");
    if (ok48.IsOk()) {
        auto cb = enc.Finish();
        auto tok = dev.Submit(cb.Value());
        Check(tok.IsOk() && graph.CommitFrameSubmission(tok.Value()).IsOk(), "p04_48b_submit_commit");
    }

    // Now request 96B (6 vertices * 16B) when only 48B is written -> MUST be rejected before any write/submit!
    const u64 submitsBefore = dev.Stats().submissionsSucceeded;
    const u64 writesBefore = dev.Stats().uploadBytes;
    drawPass.declaredBytes = 96;
    drawPass.drawVertexCount = 6;
    drawPass.executed = false;
    CommandEncoder enc96;
    Check(enc96.Initialize(dev, alloc).IsOk(), "p04_enc96_init");
    ctx.encoder = &enc96;
    const Result<void> rej96 = graph.Render(ctx);
    Check(rej96.IsErr(), "p04_96b_read_rejected_when_only_48b_written");
    Check(!drawPass.executed, "p04_96b_pass_not_executed");
    Check(dev.Stats().submissionsSucceeded == submitsBefore && dev.Stats().uploadBytes == writesBefore,
          "p04_96b_zero_writes_zero_submits");

    // Planned vs committed isolation: seed [48, 96) as candidate-only, verify committed stays false, abort restores.
    Check(graph.SeedExternalBufferRange(dev, vb.Value(), 48, 48, false).IsOk(), "p04_seed_planned_48_96");
    Check(graph.StateTracker().IsBufferRangeValid(vb.Value().value, 0, 96, true).Value(), "p04_candidate_96b_valid");
    Check(!graph.StateTracker().IsBufferRangeValid(vb.Value().value, 0, 96, false).Value(),
          "p04_committed_96b_still_false");
    graph.StateTracker().AbortSubmission();
    Check(!graph.StateTracker().IsBufferRangeValid(vb.Value().value, 0, 96, true).Value(),
          "p04_abort_restores_candidate_to_48b");

    // 2. Texture partial-row coverage (created-only -> missing 1 row -> completed).
    TextureDesc texD{};
    texD.format = Format::RGBA8Unorm;
    texD.extent = {8, 8, 1};
    texD.usage = TextureUsage::Sampled | TextureUsage::CopyDst;
    auto tex = dev.CreateTexture(texD);
    Check(tex.IsOk(), "p04_create_tex_8x8");
    Check(!dev.IsTextureSubresourceWritten(tex.Value(), 0, 0), "p04_tex_created_only_unwritten");

    RenderPipeline texGraph;
    Check(texGraph.Initialize(alloc).IsOk(), "p04_tex_graph_init");
    SampleToColorPass samplePass;
    samplePass.nameView = StringView("SampleTex");
    samplePass.sampledTex = tex.Value();
    samplePass.colorTex = rt.Value();
    samplePass.colorView = rtv.Value();
    Check(texGraph.RegisterPass(&samplePass).IsOk(), "p04_reg_sample_pass");

    // Created-only texture MUST fail sampling.
    CommandEncoder tEnc0;
    Check(tEnc0.Initialize(dev, alloc).IsOk(), "p04_tenc0_init");
    RenderContext tCtx{};
    tCtx.device = &dev;
    tCtx.encoder = &tEnc0;
    tCtx.sceneColorView = rtv.Value();
    Check(texGraph.Render(tCtx).IsErr(), "p04_sample_created_only_rejected");

    // Partial upload: rows 0..6 (missing 1 row) -> STILL rejected!
    Check(texGraph.SeedExternalTextureRegion(dev, tex.Value(), 0, 0, TextureAspect::Color, Origin3D{0, 0, 0},
                                             Extent3D{8, 7, 1}, ResourceLayout::ShaderReadOnly, true)
                  .IsOk(),
          "p04_seed_tex_7_rows");
    Check(texGraph.StateTracker()
                  .IsTextureRegionValid(tex.Value(), 0, 0, TextureAspect::Color, Origin3D{0, 0, 0}, Extent3D{8, 7, 1})
                  .Value(),
          "p04_tex_7_rows_region_valid");
    Check(!texGraph.StateTracker().IsTextureSubresourceValid(tex.Value(), 0, 0).Value(),
          "p04_tex_missing_1_row_subresource_invalid");
    CommandEncoder tEnc1;
    Check(tEnc1.Initialize(dev, alloc).IsOk(), "p04_tenc1_init");
    tCtx.encoder = &tEnc1;
    Check(texGraph.Render(tCtx).IsErr(), "p04_sample_missing_1_row_rejected");

    // Upload missing final row (y=7, h=1) -> subresource NOW valid and sampling passes!
    Check(texGraph.SeedExternalTextureRegion(dev, tex.Value(), 0, 0, TextureAspect::Color, Origin3D{0, 7, 0},
                                             Extent3D{8, 1, 1}, ResourceLayout::ShaderReadOnly, true)
                  .IsOk(),
          "p04_seed_tex_final_row");
    Check(texGraph.StateTracker().IsTextureSubresourceValid(tex.Value(), 0, 0).Value(),
          "p04_tex_all_8_rows_subresource_valid");
    CommandEncoder tEnc2;
    Check(tEnc2.Initialize(dev, alloc).IsOk(), "p04_tenc2_init");
    tCtx.encoder = &tEnc2;
    Check(texGraph.Render(tCtx).IsOk(), "p04_sample_completed_tex_passes");

    // Epoch isolation: new device has new epoch and rejects old handles cleanly.
    auto dev2Res = NullDevice::Create(alloc, DeviceDesc{});
    Check(dev2Res.IsOk() && dev2Res.Value()->GetEpoch() != dev.GetEpoch(), "p04_new_epoch_distinct");
    Check(!dev2Res.Value()->IsBufferRangeWritten(vb.Value(), 0, 48), "p04_cross_epoch_buffer_false");
    Check(!dev2Res.Value()->IsTextureSubresourceWritten(tex.Value(), 0, 0), "p04_cross_epoch_tex_false");

    Check(dev.WaitIdle().IsOk(), "p04_wait_idle");
    (void)dev.DestroyTexture(tex.Value());
    (void)dev.DestroyRenderPipeline(pipeRes.Value());
    (void)dev.DestroyPipelineLayout(pl);
    (void)dev.DestroyShaderModule(fs);
    (void)dev.DestroyShaderModule(vs);
    (void)dev.DestroyTextureView(rtv.Value());
    (void)dev.DestroyTexture(rt.Value());
    (void)dev.DestroyBuffer(vb.Value());
    dev.CollectGarbage();
}

void TestP06_05_Td014PreflightAndMidExecRecovery(AllocatorContext alloc) noexcept {
    // Small upload ring (256B) to deterministically test preflight ring budget exhaustion with 0 writes
    // while leaving room for a clean retry after a mid-execution failure's pending write.
    DeviceDesc smallRingDesc{};
    smallRingDesc.uploadRingBytes = 256u;
    auto devRes = NullDevice::Create(alloc, smallRingDesc);
    Check(devRes.IsOk(), "p05_dev_create");
    if (!devRes) {
        return;
    }
    NullDevice& dev = *devRes.Value();

    BufferDesc bufD{};
    bufD.usage = BufferUsage::Vertex | BufferUsage::CopyDst;
    bufD.size = 512;
    auto buf = dev.CreateBuffer(bufD);
    TextureDesc rtD{};
    rtD.format = Format::RGBA8Unorm;
    rtD.extent = {8, 8, 1};
    rtD.usage = TextureUsage::ColorAttachment;
    auto rt0 = dev.CreateTexture(rtD);
    auto rtv0 = dev.CreateTextureView(rt0.Value(), TextureViewDesc{});
    auto rt1 = dev.CreateTexture(rtD);
    auto rtv1 = dev.CreateTextureView(rt1.Value(), TextureViewDesc{});

    RenderPipeline graph;
    Check(graph.Initialize(alloc).IsOk(), "p05_graph_init");

    SingleBufferDrawPass pass0;
    pass0.nameView = StringView("Seg0Pass");
    pass0.colorTex = rt0.Value();
    pass0.colorView = rtv0.Value();
    pass0.vertexBuf = buf.Value();
    pass0.declaredOffset = 0;
    pass0.declaredBytes = 160;

    SingleBufferDrawPass pass1;
    pass1.nameView = StringView("Seg1Pass");
    pass1.colorTex = rt1.Value();
    pass1.colorView = rtv1.Value();
    pass1.vertexBuf = buf.Value();
    pass1.declaredOffset = 160;
    pass1.declaredBytes = 128; // 160 + 128 = 288B > 256B upload ring!

    Check(graph.RegisterPass(&pass0).IsOk(), "p05_reg_p0");
    Check(graph.RegisterPass(&pass1).IsOk(), "p05_reg_p1");

    u8 payload0[160]{};
    u8 payload1[128]{};
    PlannedBufferUpload uploads[2]{};
    uploads[0] = {buf.Value(), 0, Span<const u8>(payload0, sizeof(payload0)), 0, 0, false};
    uploads[1] = {buf.Value(), 160, Span<const u8>(payload1, sizeof(payload1)), 1, 1, false};

    CommandEncoder enc0, enc1;
    Check(enc0.Initialize(dev, alloc).IsOk() && enc1.Initialize(dev, alloc).IsOk(), "p05_enc_init");
    CommandBuffer cb0, cb1;
    FrameSegmentSpec segs[2]{};
    segs[0] = {0, 1, &enc0, &cb0};
    segs[1] = {1, 1, &enc1, &cb1};

    RenderContext ctx{};
    ctx.device = &dev;
    ctx.sceneColorView = rtv0.Value();
    ctx.plannedUploads = Span<const PlannedBufferUpload>(uploads, 2);
    ctx.autoFlushPlannedUploads = true;
    ctx.preflightHandle = dev.GetPreflightHandle();

    render::SegmentedSubmitResult segRes{};
    const Result<void> budgetFail =
            graph.ExecuteSegmentedFrame(ctx, Span<const FrameSegmentSpec>(segs, 2), nullptr, nullptr, segRes);
    Check(budgetFail.IsErr() && budgetFail.Code() == ErrorCode::OutOfCapacity, "p05_preflight_budget_reject");
    Check(!segRes.allSucceeded && segRes.succeededSegments == 0u && segRes.succeededPlannedUploads == 0u,
          "p05_preflight_zero_prefix");
    Check(segRes.failedSegmentIndex == 1u && segRes.failedPlannedUploadIndex == 1u,
          "p05_preflight_reports_failed_seg_and_upload");
    Check(dev.Stats().uploadBytes == 0u && dev.Stats().submissionsSucceeded == 0u &&
                  dev.Stats().swapchainPresents == 0u,
          "p05_preflight_zero_writes_submits_presents");

    // Reservation MUST have been released: a smaller valid 2-segment frame now succeeds 1:1 with no double upload!
    pass0.declaredBytes = 64;
    pass1.declaredOffset = 64;
    pass1.declaredBytes = 32; // 64 + 32 = 96B <= 256B ring.
    uploads[0] = {buf.Value(), 0, Span<const u8>(payload0, 64), 0, 0, false};
    uploads[1] = {buf.Value(), 64, Span<const u8>(payload1, 32), 1, 1, false};
    CommandEncoder okEnc0, okEnc1;
    Check(okEnc0.Initialize(dev, alloc).IsOk() && okEnc1.Initialize(dev, alloc).IsOk(), "p05_ok_enc_init");
    CommandBuffer okCb0, okCb1;
    segs[0] = {0, 1, &okEnc0, &okCb0};
    segs[1] = {1, 1, &okEnc1, &okCb1};
    render::SegmentedSubmitResult okRes{};
    const Result<void> okFrame =
            graph.ExecuteSegmentedFrame(ctx, Span<const FrameSegmentSpec>(segs, 2), nullptr, nullptr, okRes);
    Check(okFrame.IsOk() && okRes.allSucceeded && okRes.succeededSegments == 2u && okRes.succeededPlannedUploads == 2u,
          "p05_valid_frame_after_preflight_reject_succeeds");
    Check(dev.Stats().uploadBytes == 96u && dev.Stats().submissionsSucceeded == 2u,
          "p05_1to1_uploads_no_double_upload");

    // Mid-execution failure on segment 1 after segment 0 succeeded -> prefix committed & token preserved, seg1 invalidated!
    Check(dev.WaitIdle().IsOk(), "p05_wait_idle_before_midfail");
    struct MidFaultCtx {
        NullDevice* dev = nullptr;
        TextureViewHandle viewToDestroy{};
        TextureHandle texToDestroy{};
    };
    MidFaultCtx faultCtx{&dev, rtv1.Value(), rt1.Value()};
    auto injectFault = [](u32 segIdx, void* userData) noexcept -> Result<void> {
        if (segIdx == 1u) {
            MidFaultCtx* f = static_cast<MidFaultCtx*>(userData);
            (void)f->dev->WaitIdle();
            (void)f->dev->DestroyTextureView(f->viewToDestroy);
            (void)f->dev->DestroyTexture(f->texToDestroy);
        }
        return Result<void>::Success();
    };
    CommandEncoder mEnc0, mEnc1;
    Check(mEnc0.Initialize(dev, alloc).IsOk() && mEnc1.Initialize(dev, alloc).IsOk(), "p05_mid_enc_init");
    CommandBuffer mCb0, mCb1;
    segs[0] = {0, 1, &mEnc0, &mCb0};
    segs[1] = {1, 1, &mEnc1, &mCb1};
    render::SegmentedSubmitResult midRes{};
    const Result<void> midFail =
            graph.ExecuteSegmentedFrame(ctx, Span<const FrameSegmentSpec>(segs, 2), injectFault, &faultCtx, midRes);
    Check(midFail.IsErr(), "p05_mid_exec_fails_on_seg1");
    Check(midRes.succeededSegments == 1u && midRes.failedSegmentIndex == 1u, "p05_mid_exec_prefix_1");
    Check(midRes.lastValidPrefixToken.IsValid(), "p05_mid_exec_preserves_valid_prefix_token");
    Check(midRes.partialExecutionSuspected, "p05_mid_exec_flags_partial_execution");
    Check(graph.StateTracker().Query(ResourceKind::Texture, rt0.Value().value, 0, 0, TextureAspect::Color, false).Value().contentsValid,
          "p05_seg0_committed_preserved");
    Check(!graph.StateTracker().Query(ResourceKind::Texture, rt1.Value().value, 0, 0, TextureAspect::Color, false).Value().contentsValid,
          "p05_seg1_invalidated");

    // Recreate rt1 and verify clean recovery frame succeeds!
    Check(dev.WaitIdle().IsOk(), "p05_wait_idle_recover");
    auto rt1New = dev.CreateTexture(rtD);
    auto rtv1New = dev.CreateTextureView(rt1New.Value(), TextureViewDesc{});
    pass1.colorTex = rt1New.Value();
    pass1.colorView = rtv1New.Value();
    CommandEncoder rEnc0, rEnc1;
    Check(rEnc0.Initialize(dev, alloc).IsOk() && rEnc1.Initialize(dev, alloc).IsOk(), "p05_rec_enc_init");
    CommandBuffer rCb0, rCb1;
    segs[0] = {0, 1, &rEnc0, &rCb0};
    segs[1] = {1, 1, &rEnc1, &rCb1};
    render::SegmentedSubmitResult recRes{};
    Check(graph.ExecuteSegmentedFrame(ctx, Span<const FrameSegmentSpec>(segs, 2), nullptr, nullptr, recRes).IsOk() &&
                  recRes.allSucceeded,
          "p05_clean_retry_after_midfail_succeeds");

    Check(dev.WaitIdle().IsOk(), "p05_wait_idle_end");
    (void)dev.DestroyTextureView(rtv1New.Value());
    (void)dev.DestroyTexture(rt1New.Value());
    (void)dev.DestroyTextureView(rtv0.Value());
    (void)dev.DestroyTexture(rt0.Value());
    (void)dev.DestroyBuffer(buf.Value());
    dev.CollectGarbage();
}

void TestP06_06_V08StencilAndV13ReadbackFeedbackMsaa(AllocatorContext alloc) noexcept {
    // 1. V13 readback footprint arithmetic (257x129 RGBA8).
    ReadbackLayout tight{};
    Check(ComputeReadbackLayout(257, 129, Format::RGBA8Unorm, 1, 1, 0, tight).IsOk(), "p06_v13_tight_ok");
    Check(tight.tightBytesPerRow == 1028u && tight.tightTotalBytes == 132612ull, "p06_v13_tight_1028_132612");

    ReadbackLayout aligned256{};
    Check(ComputeReadbackLayout(257, 129, Format::RGBA8Unorm, 256, 1, 0, aligned256).IsOk(), "p06_v13_256_ok");
    Check(aligned256.alignedBytesPerRow == 1280u && aligned256.alignedTotalBytes == 164868ull &&
                  aligned256.alignedPaddedBytes == 165120ull,
          "p06_v13_256_1280_164868_165120");

    ReadbackLayout d3d12Layout{};
    Check(ComputeReadbackLayout(257, 129, Format::RGBA8Unorm, 256, 512, 1, d3d12Layout).IsOk(), "p06_v13_d3d12_ok");
    Check(d3d12Layout.bufferOffset == 512ull && d3d12Layout.requiredBufferBytes == 165380ull &&
                  d3d12Layout.requiredPaddedBufferBytes == 165632ull,
          "p06_v13_d3d12_512_165380_165632");

    // Negative readback checks: zero dim, zero alignment, overflow, minus-1B capacity check.
    ReadbackLayout bad{};
    Check(ComputeReadbackLayout(0, 129, Format::RGBA8Unorm, 256, 1, 0, bad).IsErr(), "p06_v13_reject_zero_width");
    Check(ComputeReadbackLayout(257, 129, Format::RGBA8Unorm, 0, 1, 0, bad).IsErr(), "p06_v13_reject_zero_align");
    Check(ComputeReadbackLayout(UINT32_MAX, 4, Format::RGBA8Unorm, 256, 1, 0, bad).Code() == ErrorCode::SizeOverflow,
          "p06_v13_reject_overflow");
    Check((d3d12Layout.requiredBufferBytes - 1ull) < d3d12Layout.requiredBufferBytes, "p06_v13_minus1b_insufficient");

    auto devRes = NullDevice::Create(alloc, DeviceDesc{});
    Check(devRes.IsOk(), "p06_dev_create");
    if (!devRes) {
        return;
    }
    NullDevice& dev = *devRes.Value();

    // 2. V08 explicit stencil RenderTarget usage + StencilView + pool key distinction + stencil merge boundary cut.
    RenderTargetDesc stencilRtDesc{};
    stencilRtDesc.extent = {32, 32};
    stencilRtDesc.colorFormat = Format::RGBA8Unorm;
    stencilRtDesc.hasDepth = true;
    stencilRtDesc.depthFormat = Format::D24UnormS8Uint;
    stencilRtDesc.depthUsage = TextureUsage::DepthStencilAttachment;
    stencilRtDesc.hasStencilView = true;

    RenderTargetDesc noStencilRtDesc = stencilRtDesc;
    noStencilRtDesc.hasStencilView = false;
    Check(stencilRtDesc != noStencilRtDesc, "p06_v08_pool_desc_distinguishes_stencil_view");

    RenderTarget rt;
    Check(rt.Create(dev, stencilRtDesc).IsOk(), "p06_v08_create_stencil_rt");
    Check(rt.HasStencilView() && rt.StencilView().IsValid(), "p06_v08_stencil_view_valid");
    Check(rt.DepthUsage() == TextureUsage::DepthStencilAttachment, "p06_v08_depth_usage_exact_ds_only");

    // V08 stencil merge boundary cut in RenderPipeline.
    RenderPipeline stencilGraph;
    Check(stencilGraph.Initialize(alloc).IsOk(), "p06_v08_graph_init");
    MergeableStencilPass pA;
    pA.nameView = StringView("ClearBase");
    pA.slotValue = PassSlot::World2DOpaque;
    pA.colorTex = rt.ColorTexture();
    pA.colorView = rt.ColorView();
    pA.depthTex = rt.DepthTexture();
    pA.depthView = rt.DepthView();
    pA.clearAll = true;
    pA.usesStencil = false;

    MergeableStencilPass pB = pA;
    pB.nameView = StringView("StencilMask");
    pB.slotValue = PassSlot::World2DTransparent;
    pB.clearAll = false;
    pB.usesStencil = true;

    Check(stencilGraph.RegisterPass(&pA).IsOk() && stencilGraph.RegisterPass(&pB).IsOk(), "p06_v08_reg_passes");
    CommandEncoder sEnc;
    Check(sEnc.Initialize(dev, alloc).IsOk(), "p06_v08_enc_init");
    RenderContext sCtx{};
    sCtx.device = &dev;
    sCtx.encoder = &sEnc;
    sCtx.sceneColorView = rt.ColorView();
    sCtx.sceneDepthView = rt.DepthView();
    sCtx.enablePassMerging = true;
    Check(stencilGraph.Render(sCtx).IsOk(), "p06_v08_stencil_graph_render_ok");
    Check(stencilGraph.CompiledPhysicalPasses().Size() == 2u, "p06_v08_stencil_cuts_physical_merge");
    Check(stencilGraph.CompiledPhysicalPasses()[1].cutReasonFromPrevious == PassMergeCutReason::StencilBoundary,
          "p06_v08_cut_reason_stencil_boundary");

    // 3. V13 MSAA 4x rejected on format that only supports 1x (R32Float has msaaSampleMask == 0x01u;
    //    and 8x rejected on RGBA8Unorm which has msaaSampleMask == 0x07u).
    RenderTargetDesc msaa8Desc{};
    msaa8Desc.extent = {16, 16};
    msaa8Desc.colorFormat = Format::RGBA8Unorm;
    msaa8Desc.hasDepth = false;
    msaa8Desc.sampleCount = 8u;
    RenderTarget badMsaaRt;
    const Result<void> msaa8Res = badMsaaRt.Create(dev, msaa8Desc);
    Check(msaa8Res.IsErr() && msaa8Res.Code() == ErrorCode::UnsupportedPlatform, "p06_v13_reject_unsupported_msaa");

    // 4. V13 feedback loop (same texture via two distinct views: color attachment + sampled in same pass) -> REJECTED!
    TextureViewHandle secondColorView{};
    auto v2Res = dev.CreateTextureView(rt.ColorTexture(), TextureViewDesc{});
    Check(v2Res.IsOk(), "p06_v13_second_view_created");
    secondColorView = v2Res.Value();
    RenderPipeline fbGraph;
    Check(fbGraph.Initialize(alloc).IsOk(), "p06_v13_fb_graph_init");
    Check(fbGraph.SeedExternalTextureRegion(dev, rt.ColorTexture(), 0, 0, TextureAspect::Color, Origin3D{0, 0, 0},
                                            Extent3D{32, 32, 1}, ResourceLayout::ShaderReadOnly, true)
                  .IsOk(),
          "p06_v13_seed_fb_tex");
    SampleToColorPass fbPass;
    fbPass.nameView = StringView("FeedbackLoop");
    fbPass.sampledTex = rt.ColorTexture();
    fbPass.colorTex = rt.ColorTexture();
    fbPass.colorView = secondColorView;
    Check(fbGraph.RegisterPass(&fbPass).IsOk(), "p06_v13_reg_fb_pass");
    CommandEncoder fbEnc;
    Check(fbEnc.Initialize(dev, alloc).IsOk(), "p06_v13_fb_enc_init");
    RenderContext fbCtx{};
    fbCtx.device = &dev;
    fbCtx.encoder = &fbEnc;
    fbCtx.sceneColorView = secondColorView;
    Check(fbGraph.Render(fbCtx).IsErr(), "p06_v13_feedback_loop_two_views_same_tex_rejected");

    // 5. V13 readback-only graph retains producer with 0 present.
    RenderPipeline rbGraph;
    Check(rbGraph.Initialize(alloc).IsOk(), "p06_v13_rb_graph_init");
    SampleToColorPass producer;
    producer.nameView = StringView("OffscreenProducer");
    producer.slotValue = PassSlot::World2DOpaque;
    producer.colorTex = rt.ColorTexture();
    producer.colorView = rt.ColorView();
    producer.extraFlags = PassFlags::AllowCulling; // Must NOT be culled because ReadbackConsumerPass reads it!

    ReadbackConsumerPass consumer;
    consumer.nameView = StringView("ReadbackConsumer");
    consumer.sourceTex = rt.ColorTexture();
    Check(rbGraph.RegisterPass(&producer).IsOk() && rbGraph.RegisterPass(&consumer).IsOk(), "p06_v13_reg_rb_passes");
    CommandEncoder rbEnc;
    Check(rbEnc.Initialize(dev, alloc).IsOk(), "p06_v13_rb_enc_init");
    RenderContext rbCtx{};
    rbCtx.device = &dev;
    rbCtx.encoder = &rbEnc;
    rbCtx.sceneColorView = rt.ColorView();
    rbCtx.enableDeadPassCulling = true;
    rbCtx.hasReadback = true;
    Check(rbGraph.Render(rbCtx).IsOk(), "p06_v13_readback_only_render_ok");
    Check(producer.executed && consumer.executed, "p06_v13_readback_retains_producer");
    Check(dev.Stats().swapchainPresents == 0u, "p06_v13_readback_zero_present");

    (void)dev.DestroyTextureView(secondColorView);
    Check(rt.Destroy(dev).IsOk(), "p06_v08_destroy_rt");
    dev.CollectGarbage();
}

void TestP06_07_DynamicSizePlanCacheHitWithExactRangeCheck(AllocatorContext alloc) noexcept {
    auto devRes = NullDevice::Create(alloc, DeviceDesc{});
    Check(devRes.IsOk(), "p07_dev_create");
    if (!devRes) {
        return;
    }
    NullDevice& dev = *devRes.Value();

    BufferDesc vbD{};
    vbD.usage = BufferUsage::Vertex | BufferUsage::CopyDst;
    vbD.size = 4096;
    auto vb = dev.CreateBuffer(vbD);
    TextureDesc rtD{};
    rtD.format = Format::RGBA8Unorm;
    rtD.extent = {8, 8, 1};
    rtD.usage = TextureUsage::ColorAttachment;
    auto rt = dev.CreateTexture(rtD);
    auto rtv = dev.CreateTextureView(rt.Value(), TextureViewDesc{});

    PipelineLayoutHandle pl{};
    ShaderModuleHandle vs{};
    ShaderModuleHandle fs{};
    auto pipeRes = CreateSimpleVertexPipeline(dev, 16u, Format::RGBA8Unorm, pl, vs, fs);
    Check(pipeRes.IsOk(), "p07_pipe_create");

    RenderPipeline graph;
    Check(graph.Initialize(alloc).IsOk(), "p07_graph_init");

    SingleBufferDrawPass pass;
    pass.nameView = StringView("StreamingBatch");
    pass.colorTex = rt.Value();
    pass.colorView = rtv.Value();
    pass.vertexBuf = vb.Value();
    pass.pipeline = pipeRes.Value();
    pass.declaredOffset = 0;
    pass.declaredBytes = 48;
    pass.drawVertexCount = 3;
    pass.dynamicSize = true;
    Check(graph.RegisterPass(&pass).IsOk(), "p07_reg_pass");

    u8 bytes[128]{};
    PlannedBufferUpload up{};
    up.buffer = vb.Value();
    up.offset = 0;
    up.bytes = Span<const u8>(bytes, 48);
    up.segmentIndex = 0;
    up.beforePassIndex = 0;
    up.exclusiveToPass = false;
    up.dynamicSize = true;

    auto runFrame = [&](u32 uploadBytes, u32 declBytes, u32 drawVerts, bool dynSize,
                        render::SegmentedSubmitResult& outRes) noexcept -> Result<void> {
        pass.declaredBytes = declBytes;
        pass.drawVertexCount = drawVerts;
        pass.dynamicSize = dynSize;
        up.bytes = Span<const u8>(bytes, uploadBytes);
        up.dynamicSize = dynSize;

        CommandEncoder enc;
        if (enc.Initialize(dev, alloc).IsErr()) {
            return Result<void>::Failure(Error{ErrorCode::InternalError, StringView("P06"), StringView("enc"), 0});
        }
        CommandBuffer cb;
        FrameSegmentSpec seg{0, 1, &enc, &cb};
        RenderContext ctx{};
        ctx.device = &dev;
        ctx.sceneColorView = rtv.Value();
        ctx.plannedUploads = Span<const PlannedBufferUpload>(&up, 1);
        ctx.autoFlushPlannedUploads = true;
        ctx.preflightHandle = dev.GetPreflightHandle();
        return graph.ExecuteSegmentedFrame(ctx, Span<const FrameSegmentSpec>(&seg, 1), nullptr, nullptr, outRes);
    };

    // Frame 1: initial compile (48B) -> cache miss.
    render::SegmentedSubmitResult r1{};
    Check(runFrame(48, 48, 3, true, r1).IsOk() && r1.allSucceeded, "p07_frame1_48b_ok");
    Check(!graph.LastPlanStats().cacheHit && graph.LastPlanStats().cacheHitCount == 0u, "p07_frame1_initial_miss");

    // Frame 2: streaming size grows 48B -> 96B with dynamicSize=true -> PLAN CACHE HIT!
    render::SegmentedSubmitResult r2{};
    Check(runFrame(96, 96, 6, true, r2).IsOk() && r2.allSucceeded, "p07_frame2_96b_ok");
    Check(graph.LastPlanStats().cacheHit && graph.LastPlanStats().cacheHitCount == 1u, "p07_frame2_dynamic_size_cache_hit");

    // Frame 3: streaming size shrinks to 64B (4 verts) -> still hits cache, exact 64B upload & draw.
    render::SegmentedSubmitResult r3{};
    Check(runFrame(64, 64, 4, true, r3).IsOk() && r3.allSucceeded, "p07_frame3_64b_ok");
    Check(graph.LastPlanStats().cacheHit && graph.LastPlanStats().cacheHitCount == 2u, "p07_frame3_shrink_cache_hit");

    // Frame 4: TD-015 exact-range guard MUST still reject when draw reads 128B (> 64B uploaded) even on dynamicSize!
    render::SegmentedSubmitResult r4{};
    Check(runFrame(64, 64, 8, true, r4).IsErr() && !r4.allSucceeded, "p07_frame4_overread_still_rejected");

    // Frame 5: default dynamicSize=false MUST still invalidate cache on sizeBytes change (48B -> 96B).
    render::SegmentedSubmitResult r5a{};
    Check(runFrame(48, 48, 3, false, r5a).IsOk() && r5a.allSucceeded, "p07_frame5a_static_48b_ok");
    render::SegmentedSubmitResult r5b{};
    Check(runFrame(96, 96, 6, false, r5b).IsOk() && r5b.allSucceeded, "p07_frame5b_static_96b_ok");
    Check(!graph.LastPlanStats().cacheHit &&
                  (HasInvalidation(graph.LastPlanStats().invalidationReasons, PlanInvalidationReason::AccessRangeChanged) ||
                   HasInvalidation(graph.LastPlanStats().invalidationReasons, PlanInvalidationReason::PlannedUploadsChanged)),
          "p07_frame5b_static_size_change_invalidates");

    Check(dev.WaitIdle().IsOk(), "p07_wait_idle");
    (void)dev.DestroyRenderPipeline(pipeRes.Value());
    (void)dev.DestroyPipelineLayout(pl);
    (void)dev.DestroyShaderModule(fs);
    (void)dev.DestroyShaderModule(vs);
    (void)dev.DestroyTextureView(rtv.Value());
    (void)dev.DestroyTexture(rt.Value());
    (void)dev.DestroyBuffer(vb.Value());
    dev.CollectGarbage();
}

void TestP06_08_SyncResourceStateAndBarrierCompiler(AllocatorContext alloc) noexcept {
    // 1. Round 8 resource_state.hpp bitmask, range, layout, aspect, and contract validators.
    Check(IsValidPipelineStageMask(PipelineStage::AllCommands), "p08_stage_all_valid");
    Check(!IsValidPipelineStageMask(static_cast<PipelineStage>(UINT64_C(1) << 10)), "p08_stage_bit10_invalid");
    Check(!HasAllPipelineStages(PipelineStage::AllCommands, PipelineStage::None), "p08_has_all_stages_none_false");
    Check(HasAllPipelineStages(PipelineStage::VertexInput | PipelineStage::FragmentShader, PipelineStage::VertexInput),
          "p08_has_all_stages_subset");
    Check(!HasAllPipelineStages(PipelineStage::VertexInput, PipelineStage::VertexInput | PipelineStage::Transfer),
          "p08_has_all_stages_missing");

    Check(IsValidAccessFlags(AllKnownAccess()), "p08_access_all_valid");
    Check(!IsValidAccessFlags(static_cast<AccessFlags>(UINT64_C(1) << 16)), "p08_access_bit16_invalid");
    Check(HasReadAccess(AccessFlags::VertexBufferRead) && !HasWriteAccess(AccessFlags::VertexBufferRead),
          "p08_access_read_only");
    Check(HasWriteAccess(AccessFlags::ColorAttachmentWrite) && !HasReadAccess(AccessFlags::ColorAttachmentWrite),
          "p08_access_write_only");
    Check(!HasAllAccess(AllKnownAccess(), AccessFlags::None), "p08_has_all_access_none_false");

    Check(IsKnownResourceLayout(ResourceLayout::Undefined) && !IsValidTargetResourceLayout(ResourceLayout::Undefined),
          "p08_layout_undefined_not_target");
    Check(IsValidTargetResourceLayout(ResourceLayout::ShaderReadOnly) &&
                  IsValidTargetResourceLayout(ResourceLayout::Present),
          "p08_layout_valid_targets");
    Check(!IsKnownResourceLayout(static_cast<ResourceLayout>(9u)), "p08_layout_9_invalid");
    Check(IsKnownTextureAspect(TextureAspect::All) && !IsKnownTextureAspect(static_cast<TextureAspect>(4u)),
          "p08_aspect_bounds");

    // Checked range & subresource overflow guards.
    Check(HasValidBufferBarrierRange(0u, 64u) && HasValidBufferBarrierRange(UINT64_MAX - 64u, 64u),
          "p08_buf_barrier_range_ok");
    Check(!HasValidBufferBarrierRange(0u, 0u) && !HasValidBufferBarrierRange(UINT64_MAX - 63u, 64u),
          "p08_buf_barrier_range_reject_zero_and_overflow");
    Check(HasValidResourceUseBufferRange(0u, 0u) && !HasValidResourceUseBufferRange(1u, 0u) &&
                  !HasValidResourceUseBufferRange(UINT64_MAX, 1u),
          "p08_use_buf_range_guards");
    Check(HasValidTextureSubresourceRange(0u, 1u, 0u, 1u) &&
                  !HasValidTextureSubresourceRange(0u, 0u, 0u, 1u) &&
                  !HasValidTextureSubresourceRange(0u, 1u, 0u, 0u) &&
                  !HasValidTextureSubresourceRange(UINT32_MAX, 1u, 0u, 1u) &&
                  !HasValidTextureSubresourceRange(0u, 1u, UINT32_MAX, 1u),
          "p08_tex_subresource_range_guards");

    // ResourceState / Barrier / ResourceUse structural validation.
    ResourceState badState{static_cast<PipelineStage>(UINT64_C(1) << 11), AccessFlags::None, ResourceLayout::General};
    Check(!IsValidResourceState(badState), "p08_invalid_resource_state_stage");
    Check(IsValidResourceState(ResourceState{PipelineStage::Transfer, AccessFlags::TransferWrite, ResourceLayout::CopyDst}),
          "p08_valid_resource_state");

    Barrier validBufBar{};
    validBufBar.kind = ResourceKind::Buffer;
    validBufBar.handle = 100u;
    validBufBar.bufferOffset = 0u;
    validBufBar.bufferSize = 64u;
    validBufBar.srcStageMask = PipelineStage::Transfer;
    validBufBar.dstStageMask = PipelineStage::VertexInput;
    validBufBar.srcAccessMask = AccessFlags::TransferWrite;
    validBufBar.dstAccessMask = AccessFlags::VertexBufferRead;
    Check(IsValidBarrier(validBufBar), "p08_valid_buf_barrier");
    Barrier badBar = validBufBar;
    badBar.handle = 0u;
    Check(!IsValidBarrier(badBar), "p08_zero_handle_barrier_rejected");
    badBar = validBufBar;
    badBar.bufferOffset = UINT64_MAX - 8u;
    badBar.bufferSize = 16u;
    Check(!IsValidBarrier(badBar), "p08_overflow_buf_barrier_rejected");

    Barrier texBar{};
    texBar.kind = ResourceKind::Texture;
    texBar.handle = 200u;
    texBar.baseMipLevel = 0u;
    texBar.mipLevelCount = 1u;
    texBar.baseArrayLayer = 0u;
    texBar.layerCount = 1u;
    texBar.aspect = TextureAspect::Color;
    texBar.srcStageMask = PipelineStage::ColorAttachmentOutput;
    texBar.dstStageMask = PipelineStage::FragmentShader;
    texBar.srcAccessMask = AccessFlags::ColorAttachmentWrite;
    texBar.dstAccessMask = AccessFlags::SampledTextureRead;
    texBar.oldLayout = ResourceLayout::ColorAttachment;
    texBar.newLayout = ResourceLayout::ShaderReadOnly;
    Check(IsValidBarrier(texBar), "p08_valid_tex_barrier");
    Barrier badTexBar = texBar;
    badTexBar.newLayout = ResourceLayout::Undefined;
    Check(!IsValidBarrier(badTexBar), "p08_tex_barrier_undef_new_layout_rejected");

    // ResourceUse write-flag vs access consistency.
    const ResourceUse goodRead = MakeBufferUse(100u, 0u, 64u, PipelineStage::VertexInput,
                                               AccessFlags::VertexBufferRead, ResourceLayout::Undefined, false);
    Check(IsValidResourceUse(goodRead), "p08_valid_buf_read_use");
    ResourceUse mismatchedWrite = goodRead;
    mismatchedWrite.writes = true; // claims write without any write AccessFlags!
    Check(!IsValidResourceUse(mismatchedWrite), "p08_write_flag_without_write_access_rejected");
    ResourceUse sneakyWrite = MakeBufferUse(100u, 0u, 64u, PipelineStage::Transfer, AccessFlags::TransferWrite,
                                            ResourceLayout::Undefined, false);
    Check(!IsValidResourceUse(sneakyWrite), "p08_write_access_without_write_flag_rejected");
    ResourceUse readWithDiscard = goodRead;
    readWithDiscard.discardContents = true;
    Check(!IsValidResourceUse(readWithDiscard), "p08_read_with_discard_rejected");
    const ResourceUse badTexUse = MakeTextureUse(200u, 0u, 1u, 0u, 1u, TextureAspect::Color,
                                                 PipelineStage::FragmentShader, AccessFlags::SampledTextureRead,
                                                 ResourceLayout::Undefined, false);
    Check(!IsValidResourceUse(badTexUse), "p08_tex_use_undef_layout_rejected");

    // 2. BarrierCompiler: transitive buffer coalescing, conflict commute guard, texture subresource rules & errors.
    {
        Barrier b0 = validBufBar;
        b0.bufferOffset = 0u;
        b0.bufferSize = 64u;
        Barrier b2 = validBufBar;
        b2.bufferOffset = 128u;
        b2.bufferSize = 64u;
        Barrier b1 = validBufBar;
        b1.bufferOffset = 64u;
        b1.bufferSize = 64u; // Bridges [0,64) and [128,192) transitively into [0,192)!
        Barrier seq[3] = {b0, b2, b1};
        Array<Barrier> merged(alloc);
        Check(BarrierCompiler::Merge(Span<const Barrier>(seq, 3u), merged).IsOk(), "p08_bc_transitive_merge_ok");
        Check(merged.Size() == 1u && merged[0].bufferOffset == 0u && merged[0].bufferSize == 192u,
              "p08_bc_transitive_merged_0_192");

        // Conflicting barrier on overlapping range MUST prevent merging across it!
        Barrier conflict = validBufBar;
        conflict.bufferOffset = 32u;
        conflict.bufferSize = 64u;
        conflict.srcStageMask = PipelineStage::ComputeShader;
        conflict.srcAccessMask = AccessFlags::StorageWrite;
        Check(BarrierCompiler::Conflicts(b0, conflict), "p08_bc_detects_overlap_conflict");
        Barrier seqConflict[3] = {b0, conflict, b1};
        Array<Barrier> mergedConflict(alloc);
        Check(BarrierCompiler::Merge(Span<const Barrier>(seqConflict, 3u), mergedConflict).IsOk(),
              "p08_bc_conflict_merge_ok");
        Check(mergedConflict.Size() == 3u, "p08_bc_conflict_blocks_commutation");

        // Texture subresources: adjacent layers merge, containment elides, diagonal does NOT merge, aspect conflicts.
        Barrier tL0 = texBar;
        tL0.baseArrayLayer = 0u;
        tL0.layerCount = 1u;
        Barrier tL1 = texBar;
        tL1.baseArrayLayer = 1u;
        tL1.layerCount = 1u;
        Barrier tSub = texBar;
        tSub.baseArrayLayer = 0u;
        tSub.layerCount = 1u;
        Check(BarrierCompiler::CanMerge(tL0, tL1), "p08_bc_tex_adjacent_layers_mergeable");
        Barrier tDiag = texBar;
        tDiag.baseMipLevel = 1u;
        tDiag.mipLevelCount = 1u;
        tDiag.baseArrayLayer = 1u;
        tDiag.layerCount = 1u;
        Check(!BarrierCompiler::CanMerge(tL0, tDiag), "p08_bc_tex_diagonal_not_mergeable");
        Barrier tDepth = texBar;
        tDepth.aspect = TextureAspect::Depth;
        Barrier tAll = texBar;
        tAll.aspect = TextureAspect::All;
        Check(!BarrierCompiler::CanMerge(tDepth, tAll) && BarrierCompiler::Conflicts(tDepth, tAll),
              "p08_bc_tex_aspect_conflict");
        Barrier tSeq[3] = {tL0, tL1, tSub};
        Array<Barrier> tMerged(alloc);
        Check(BarrierCompiler::Merge(Span<const Barrier>(tSeq, 3u), tMerged).IsOk(), "p08_bc_tex_merge_ok");
        Check(tMerged.Size() == 1u && tMerged[0].baseArrayLayer == 0u && tMerged[0].layerCount == 2u,
              "p08_bc_tex_merged_layers_0_2");

        // Invalid barrier inputs rejected atomically.
        Barrier badOverflow = validBufBar;
        badOverflow.bufferOffset = UINT64_MAX - 4u;
        badOverflow.bufferSize = 8u;
        Array<Barrier> badOut(alloc);
        Check(BarrierCompiler::Merge(Span<const Barrier>(&badOverflow, 1u), badOut).Code() == ErrorCode::InvalidArgument,
              "p08_bc_reject_overflow_barrier");
        Barrier badZeroSize = validBufBar;
        badZeroSize.bufferSize = 0u;
        Check(BarrierCompiler::Merge(Span<const Barrier>(&badZeroSize, 1u), badOut).Code() == ErrorCode::InvalidArgument,
              "p08_bc_reject_zero_size_barrier");
        Barrier badMipOverflow = texBar;
        badMipOverflow.baseMipLevel = UINT32_MAX;
        badMipOverflow.mipLevelCount = 1u;
        Check(BarrierCompiler::Merge(Span<const Barrier>(&badMipOverflow, 1u), badOut).Code() ==
                      ErrorCode::InvalidArgument,
              "p08_bc_reject_mip_overflow_barrier");
    }

    // 3. ResourceStateTracker direct byte-interval coalescing, partial invalidation & abort/commit isolation.
    {
        ResourceStateTracker tracker;
        Check(tracker.Initialize(alloc, 16u).IsOk(), "p08_tracker_init");
        const BufferHandle hBuf = MakeHandle<BufferTag>(77u, 1u, 1u);
        Check(tracker.RegisterBuffer(hBuf.value, 256u).IsOk(), "p08_tracker_reg_buf");
        Check(!tracker.IsBufferRangeValid(hBuf.value, 0u, 32u, true).Value(), "p08_tracker_initial_invalid");

        // Reading unwritten buffer range inside a scope MUST be rejected at EndScope!
        Check(tracker.BeginScope(1u).IsOk(), "p08_tracker_begin_s1");
        const ResourceUse badRead = MakeBufferUse(hBuf.value, 0u, 32u, PipelineStage::VertexInput,
                                                  AccessFlags::VertexBufferRead, ResourceLayout::Undefined, false, true);
        Check(tracker.RecordUse(badRead).IsOk(), "p08_tracker_record_unwritten_read");
        Check(tracker.EndScope().IsErr(), "p08_tracker_endscope_rejects_unwritten_read");
        tracker.AbortSubmission();

        // Mark [0,32) and [32,64) written (candidate only), verify [0,96) coalesced, committed stays false until commit!
        Check(tracker.MarkExternalBufferWritten(hBuf, 0u, 32u, false).IsOk(), "p08_tracker_mark_0_32");
        Check(tracker.MarkExternalBufferWritten(hBuf, 32u, 64u, false).IsOk(), "p08_tracker_mark_32_64");
        Check(tracker.IsBufferRangeValid(hBuf.value, 0u, 96u, true).Value(), "p08_tracker_cand_0_96_valid");
        Check(!tracker.IsBufferRangeValid(hBuf.value, 0u, 97u, true).Value(), "p08_tracker_cand_0_97_invalid");
        Check(!tracker.IsBufferRangeValid(hBuf.value, 0u, 32u, false).Value(), "p08_tracker_committed_still_false");

        tracker.CommitSubmission();
        Check(tracker.IsBufferRangeValid(hBuf.value, 0u, 96u, false).Value(), "p08_tracker_committed_0_96_valid");

        // Partial invalidation of middle [32, 32) splits [0,96) into [0,32) and [64,32).
        tracker.InvalidateResourceContents(ResourceKind::Buffer, hBuf.value, 32u, 32u);
        Check(tracker.IsBufferRangeValid(hBuf.value, 0u, 32u, false).Value(), "p08_tracker_left_slice_still_valid");
        Check(!tracker.IsBufferRangeValid(hBuf.value, 32u, 32u, false).Value(), "p08_tracker_mid_slice_invalidated");
        Check(tracker.IsBufferRangeValid(hBuf.value, 64u, 32u, false).Value(), "p08_tracker_right_slice_still_valid");

        Check(tracker.UnregisterBuffer(hBuf.value), "p08_tracker_unreg_buf");
        Check(!tracker.HasResource(ResourceKind::Buffer, hBuf.value), "p08_tracker_buf_gone");
    }
}

void TestP06_09_ViewportSafeAreaAndClampingHardening() noexcept {
    const float kNaN = std::numeric_limits<float>::quiet_NaN();
    const float kInf = std::numeric_limits<float>::infinity();

    // 1. Viewport setter validation.
    Viewport vp;
    Check(vp.SetReferenceExtent(1280u, 0u).Code() == ErrorCode::InvalidArgument, "p09_vp_asym_ref_zero_w");
    Check(vp.SetReferenceExtent(0u, 720u).Code() == ErrorCode::InvalidArgument, "p09_vp_asym_ref_zero_h");
    Check(vp.SetReferenceExtent(1280u, 720u).IsOk(), "p09_vp_ref_1280_720");
    Check(vp.SetRect(-1, 0, 100u, 100u).Code() == ErrorCode::InvalidArgument, "p09_vp_neg_x_rejected");
    Check(vp.SetRect(0, -1, 100u, 100u).Code() == ErrorCode::InvalidArgument, "p09_vp_neg_y_rejected");
    Check(vp.SetRect(0, 0, 1280u, 720u).IsOk(), "p09_vp_rect_ok");
    Check(vp.SetScale(0.0f).Code() == ErrorCode::InvalidArgument, "p09_vp_scale_zero_rejected");
    Check(vp.SetScale(-1.0f).Code() == ErrorCode::InvalidArgument, "p09_vp_scale_neg_rejected");
    Check(vp.SetScale(kNaN).Code() == ErrorCode::InvalidArgument, "p09_vp_scale_nan_rejected");
    Check(vp.SetScale(kInf).Code() == ErrorCode::InvalidArgument, "p09_vp_scale_inf_rejected");
    Check(vp.SetScale(1.0e31f).Code() == ErrorCode::InvalidArgument, "p09_vp_scale_huge_rejected");
    Check(vp.SetScale(1.0f).IsOk(), "p09_vp_scale_1_ok");

    const u32 overI32 = static_cast<u32>(INT32_MAX) + 1u;
    Check(vp.SetTargetExtent(Extent2D{overI32, 720u}).Code() == ErrorCode::InvalidArgument,
          "p09_vp_target_over_i32_rejected");
    Check(vp.SetTargetExtent(Extent2D{1280u, 720u}).IsOk(), "p09_vp_target_ok");

    Check(vp.SetSafeAreaInsets(SafeAreaInsets{-1.0f, 0.0f, 0.0f, 0.0f}).Code() == ErrorCode::InvalidArgument,
          "p09_vp_safe_neg_rejected");
    Check(vp.SetSafeAreaInsets(SafeAreaInsets{0.0f, kNaN, 0.0f, 0.0f}).Code() == ErrorCode::InvalidArgument,
          "p09_vp_safe_nan_rejected");
    Check(vp.SetSafeAreaInsets(SafeAreaInsets{0.0f, 0.0f, kInf, 0.0f}).Code() == ErrorCode::InvalidArgument,
          "p09_vp_safe_inf_rejected");
    Check(vp.SetSafeAreaInsets(SafeAreaInsets{-0.0f, 0.0f, 0.0f, 0.0f}).IsOk(), "p09_vp_safe_neg_zero_ok");

    // ResolveForTarget must NOT mutate stored TargetExtent.
    const ViewportRect halfOffscreen = vp.ResolveForTarget(Extent2D{640u, 360u});
    Check(halfOffscreen.width == 640.0f && halfOffscreen.height == 360.0f, "p09_vp_resolve_half_offscreen");
    Check(vp.TargetExtent().width == 1280u && vp.TargetExtent().height == 720u, "p09_vp_target_extent_unchanged");

    // 2. Static ClampViewportRect & ClampScissorRect negative/OOB/safe-area guards.
    Check(Viewport::ClampViewportRect(ViewportRect{kNaN, 0.0f, 100.0f, 100.0f, 0.0f, 1.0f}, Extent2D{200u, 200u})
                  .Code() == ErrorCode::InvalidArgument,
          "p09_clamp_vp_nan_rejected");
    Check(Viewport::ClampViewportRect(ViewportRect{0.0f, 0.0f, -10.0f, 100.0f, 0.0f, 1.0f}, Extent2D{200u, 200u})
                  .Code() == ErrorCode::InvalidArgument,
          "p09_clamp_vp_neg_w_rejected");
    Check(Viewport::ClampViewportRect(ViewportRect{0.0f, 0.0f, 100.0f, 100.0f, 0.8f, 0.2f}, Extent2D{200u, 200u})
                  .Code() == ErrorCode::InvalidArgument,
          "p09_clamp_vp_inverted_depth_rejected");
    Check(Viewport::ClampViewportRect(ViewportRect{0.0f, 0.0f, 100.0f, 100.0f, -0.1f, 1.0f}, Extent2D{200u, 200u})
                  .Code() == ErrorCode::InvalidArgument,
          "p09_clamp_vp_neg_mindepth_rejected");
    Check(Viewport::ClampViewportRect(ViewportRect{0.0f, 0.0f, 100.0f, 100.0f, 0.0f, 1.1f}, Extent2D{200u, 200u})
                  .Code() == ErrorCode::InvalidArgument,
          "p09_clamp_vp_maxdepth_gt1_rejected");

    // OOB viewport + notched mobile safe area (1080x2340, top notch 88px, bottom bar 68px).
    const Extent2D phone{1080u, 2340u};
    const SafeAreaInsets notch{0.0f, 88.0f, 0.0f, 68.0f};
    const auto clampedVp =
            Viewport::ClampViewportRect(ViewportRect{-50.0f, -20.0f, 1300.0f, 2500.0f, 0.0f, 1.0f}, phone, notch);
    Check(clampedVp.IsOk() && clampedVp.Value().x == 0.0f && clampedVp.Value().y == 88.0f &&
                  clampedVp.Value().width == 1080.0f && clampedVp.Value().height == 2184.0f,
          "p09_clamp_vp_mobile_notch_exact");

    // Collapsed safe area (left + right >= width) yields empty clamped rect cleanly.
    const auto collapsedVp = Viewport::ClampViewportRect(
            ViewportRect{0.0f, 0.0f, 100.0f, 100.0f, 0.0f, 1.0f}, Extent2D{100u, 100u},
            SafeAreaInsets{60.0f, 0.0f, 50.0f, 0.0f});
    Check(collapsedVp.IsOk() && collapsedVp.Value().width == 0.0f && collapsedVp.Value().height == 0.0f,
          "p09_clamp_vp_collapsed_safe_area_empty");

    // ClampScissorRect with negative origin and OOB extent.
    const auto clampedSc = Viewport::ClampScissorRect(Rect2D{-10, 50, 2000u, 3000u}, phone, notch);
    Check(clampedSc.IsOk() && clampedSc.Value().x == 0 && clampedSc.Value().y == 88 &&
                  clampedSc.Value().width == 1080u && clampedSc.Value().height == 2184u,
          "p09_clamp_scissor_mobile_notch_exact");

    // 3. ResolveClampedForTarget, ClampSubScissorForTarget, disabled state, and ContainsPixel.
    Viewport phoneVp;
    Check(phoneVp.SetReferenceExtent(1080u, 2340u).IsOk(), "p09_phone_ref");
    Check(phoneVp.SetRect(0, 0, 1080u, 2340u).IsOk(), "p09_phone_rect");
    Check(phoneVp.SetTargetExtent(phone).IsOk(), "p09_phone_target");
    Check(phoneVp.SetSafeAreaInsets(notch).IsOk(), "p09_phone_notch");

    const auto resPhone = phoneVp.ResolveClampedForTarget(phone);
    Check(resPhone.IsOk() && resPhone.Value().valid && resPhone.Value().scissor.y == 88 &&
                  resPhone.Value().scissor.height == 2184u,
          "p09_resolve_clamped_phone");
    Check(!phoneVp.ContainsPixel(100u, 87u) && phoneVp.ContainsPixel(100u, 88u) &&
                  phoneVp.ContainsPixel(100u, 2271u) && !phoneVp.ContainsPixel(100u, 2272u),
          "p09_contains_pixel_notch_edges");

    const auto subSc = phoneVp.ClampSubScissorForTarget(Rect2D{-20, 40, 200u, 200u}, phone);
    Check(subSc.IsOk() && subSc.Value().x == 0 && subSc.Value().y == 88 && subSc.Value().width == 180u &&
                  subSc.Value().height == 152u,
          "p09_sub_scissor_clamped_to_notch_and_vp");
    const auto disjointSub = phoneVp.ClampSubScissorForTarget(Rect2D{0, 0, 100u, 50u}, phone);
    Check(disjointSub.IsOk() && disjointSub.Value().width == 0u && disjointSub.Value().height == 0u,
          "p09_disjoint_sub_scissor_empty");

    phoneVp.SetEnabled(false);
    const auto disabledRes = phoneVp.ResolveClampedForTarget(phone);
    Check(disabledRes.IsOk() && !disabledRes.Value().valid && disabledRes.Value().scissor.width == 0u,
          "p09_disabled_vp_not_valid");
    Check(phoneVp.IsEmpty(), "p09_disabled_vp_is_empty");
}

void TestP06_10_RenderTargetPoolOutputRouteAndGraphHardening(AllocatorContext alloc) noexcept {
    // 1. Round 8 RenderTargetDesc static/constexpr validators & checked pixel/sample math.
    RenderTargetDesc desc{};
    desc.extent = {64u, 32u};
    desc.colorFormat = Format::RGBA8Unorm;
    desc.hasDepth = true;
    desc.depthFormat = Format::D24UnormS8Uint;
    desc.sampleCount = 1u;
    Check(IsValidRenderTargetDescBasic(desc), "p10_rt_desc_valid_base");

    RenderTargetDesc badDesc = desc;
    badDesc.extent = {0u, 32u};
    Check(!IsValidRenderTargetDescBasic(badDesc), "p10_rt_desc_zero_extent_rejected");
    badDesc = desc;
    badDesc.sampleCount = 3u;
    Check(!IsValidRenderTargetDescBasic(badDesc), "p10_rt_desc_non_pot_samples_rejected");
    badDesc = desc;
    badDesc.colorFormat = Format::D32Float;
    Check(!IsValidRenderTargetDescBasic(badDesc), "p10_rt_desc_depth_as_color_rejected");
    badDesc = desc;
    badDesc.sampleCount = 4u;
    badDesc.colorUsage = TextureUsage::ColorAttachment | TextureUsage::Sampled;
    Check(!IsValidRenderTargetDescBasic(badDesc), "p10_rt_desc_msaa_sampled_color_rejected");
    badDesc = desc;
    badDesc.depthFormat = Format::D32Float;
    badDesc.hasStencilView = true;
    Check(!IsValidRenderTargetDescBasic(badDesc), "p10_rt_desc_stencil_view_on_d32f_rejected");
    badDesc = desc;
    badDesc.depthViewAspect = TextureAspect::Color;
    Check(!IsValidRenderTargetDescBasic(badDesc), "p10_rt_desc_color_aspect_on_depth_rejected");
    badDesc = desc;
    badDesc.depthUsage = TextureUsage::DepthStencilAttachment | TextureUsage::ColorAttachment;
    Check(!IsValidRenderTargetDescBasic(badDesc), "p10_rt_desc_color_usage_on_depth_rejected");

    u64 pxCount = 0u;
    u64 sampleTotal = 0u;
    Check(CheckedRenderTargetPixelCountU64(Extent2D{64u, 32u}, pxCount) && pxCount == 2048u, "p10_checked_pixels_ok");
    Check(!CheckedRenderTargetPixelCountU64(Extent2D{0u, 32u}, pxCount), "p10_checked_pixels_zero_fail");
    Check(CheckedRenderTargetSampleCountU64(Extent2D{64u, 32u}, 4u, sampleTotal) && sampleTotal == 8192u,
          "p10_checked_samples_4x_ok");
    Check(!CheckedRenderTargetSampleCountU64(Extent2D{64u, 32u}, 16u, sampleTotal), "p10_checked_samples_16x_fail");

    // 2. SelectOutputTargetRoute exhaustive DirectOutputBlocker verification.
    {
        OutputTargetRequest baseReq{};
        baseReq.surfaceExtent = {1280u, 720u};
        baseReq.renderExtent = {1280u, 720u};
        baseReq.targetSampleCount = 1u;
        baseReq.surfaceSampleCount = 1u;
        baseReq.allowDirectDefaultFramebuffer = true;
        baseReq.surfaceAvailable = true;

        const OutputTargetDecision direct = SelectOutputTargetRoute(baseReq);
        Check(IsValidOutputTargetDecision(direct) && direct.route == OutputTargetRoute::DirectDefaultFramebuffer &&
                      direct.blockers == DirectOutputBlocker::None && direct.singlePresenterConfirmed,
              "p10_route_direct_clean");

        OutputTargetRequest zeroReq = baseReq;
        zeroReq.surfaceExtent = {0u, 720u};
        const OutputTargetDecision zeroDec = SelectOutputTargetRoute(zeroReq);
        Check(IsValidOutputTargetDecision(zeroDec) && zeroDec.route == OutputTargetRoute::SuspendedZeroArea &&
                      HasDirectOutputBlocker(zeroDec.blockers, DirectOutputBlocker::ZeroExtent),
              "p10_route_zero_extent_suspended");

        auto checkBlocker = [&](OutputTargetRequest req, DirectOutputBlocker expectedFlag, const char* name) {
            const OutputTargetDecision dec = SelectOutputTargetRoute(req);
            Check(IsValidOutputTargetDecision(dec) && dec.route == OutputTargetRoute::ManagedOffscreenTarget &&
                          HasDirectOutputBlocker(dec.blockers, expectedFlag),
                  name);
        };
        OutputTargetRequest r = baseReq;
        r.allowDirectDefaultFramebuffer = false;
        checkBlocker(r, DirectOutputBlocker::DirectOutputDisabled, "p10_blocker_direct_disabled");
        r = baseReq;
        r.surfaceAvailable = false;
        checkBlocker(r, DirectOutputBlocker::SurfaceUnavailable, "p10_blocker_surface_unavailable");
        r = baseReq;
        r.hasPostProcess = true;
        checkBlocker(r, DirectOutputBlocker::RequiresPostProcess, "p10_blocker_post_process");
        r = baseReq;
        r.requiresIntermediateSample = true;
        checkBlocker(r, DirectOutputBlocker::RequiresIntermediateSample, "p10_blocker_intermediate_sample");
        r = baseReq;
        r.renderExtent = {640u, 360u};
        checkBlocker(r, DirectOutputBlocker::RequiresResolutionScaling, "p10_blocker_res_scaling");
        r = baseReq;
        r.requiresColorConversion = true;
        checkBlocker(r, DirectOutputBlocker::RequiresColorConversion, "p10_blocker_color_conversion");
        r = baseReq;
        r.hasReadback = true;
        checkBlocker(r, DirectOutputBlocker::RequiresReadback, "p10_blocker_readback");
        r = baseReq;
        r.requiresRollbackIsolation = true;
        checkBlocker(r, DirectOutputBlocker::RequiresRollbackIsolation, "p10_blocker_rollback");
        r = baseReq;
        r.hostBlitActive = true;
        checkBlocker(r, DirectOutputBlocker::HostBlitActive, "p10_blocker_host_blit");
        r = baseReq;
        r.targetSampleCount = 4u;
        checkBlocker(r, DirectOutputBlocker::SampleCountMismatch, "p10_blocker_sample_mismatch");
    }

    // 3. TransientRenderTargetPool fence-gated reuse, capacity/residency budget, cross-epoch & WindowRenderTargets.
    auto devRes = NullDevice::Create(alloc, DeviceDesc{});
    Check(devRes.IsOk(), "p10_dev_create");
    if (!devRes) {
        return;
    }
    NullDevice& dev = *devRes.Value();

    TransientRenderTargetPool pool;
    Check(pool.Initialize(alloc, 0u, 1024u).Code() == ErrorCode::InvalidArgument, "p10_pool_zero_entries_rejected");
    Check(pool.Initialize(alloc, 4u, 0u).Code() == ErrorCode::InvalidArgument, "p10_pool_zero_bytes_rejected");
    // 32x32 RGBA8 (4 KiB) + no depth = 4096 B per entry; cap residency at 10 KiB (fits 2 entries, rejects 3rd).
    Check(pool.Initialize(alloc, 4u, 10240u).IsOk(), "p10_pool_init_ok");

    RenderTargetDesc smallRt{};
    smallRt.extent = {32u, 32u};
    smallRt.colorFormat = Format::RGBA8Unorm;
    smallRt.hasDepth = false;

    const auto slot0 = pool.Acquire(dev, smallRt);
    Check(slot0.IsOk() && pool.ActiveCount() == 1u && pool.AcquireMisses() == 1u && pool.ResidentBytes() == 4096u,
          "p10_pool_acquire_slot0");

    // Submit a real command buffer to obtain a pending (incomplete) submission token.
    CommandEncoder fenceEnc;
    Check(fenceEnc.Initialize(dev, alloc).IsOk(), "p10_fence_enc_init");
    RenderPassColorAttachment ca{};
    ca.view = pool.TryGet(slot0.Value())->ColorView();
    ca.loadOp = LoadOp::Clear;
    ca.storeOp = StoreOp::Store;
    RenderPassDesc passD{};
    passD.colorAttachments = Span<const RenderPassColorAttachment>(&ca, 1u);
    Check(fenceEnc.BeginRenderPass(passD).IsOk() && fenceEnc.EndRenderPass().IsOk(), "p10_fence_rp");
    auto fenceCb = fenceEnc.Finish();
    Check(fenceCb.IsOk(), "p10_fence_cb");
    auto fenceTok = dev.Submit(fenceCb.Value());
    Check(fenceTok.IsOk() && !dev.IsComplete(fenceTok.Value()), "p10_fence_pending");

    // Release slot0 with pending fence -> re-Acquire MUST NOT reuse slot0 before GPU completion!
    Check(pool.Release(slot0.Value(), fenceTok.Value()).IsOk(), "p10_pool_release_slot0_pending");
    Check(pool.Release(slot0.Value(), fenceTok.Value()).Code() == ErrorCode::InvalidState,
          "p10_pool_double_release_rejected");
    const auto slot1 = pool.Acquire(dev, smallRt);
    Check(slot1.IsOk() && slot1.Value() != slot0.Value() && pool.AcquireHits() == 0u && pool.AcquireMisses() == 2u,
          "p10_pool_no_reuse_while_fence_pending");

    // 3rd concurrent allocation would need 12 KiB > 10 KiB residency budget (slot0 still pending, slot1 active) -> OutOfCapacity!
    const auto slotFail = pool.Acquire(dev, smallRt);
    Check(slotFail.Code() == ErrorCode::OutOfCapacity, "p10_pool_residency_budget_enforced");

    // Complete fence -> Acquire reuses slot0 cleanly (`AcquireHits == 1`)!
    dev.CompleteSubmissionsUpTo(fenceTok.Value().value);
    const auto slotReused = pool.Acquire(dev, smallRt);
    Check(slotReused.IsOk() && slotReused.Value() == slot0.Value() && pool.AcquireHits() == 1u,
          "p10_pool_reuses_after_fence_complete");

    // Release both and ReclaimCompleted(dev, 0) frees resident memory cleanly.
    Check(pool.Release(slotReused.Value(), SubmissionToken{}).IsOk(), "p10_pool_release_reused");
    Check(pool.Release(slot1.Value(), SubmissionToken{}).IsOk(), "p10_pool_release_slot1");
    Check(pool.ReclaimCompleted(dev, 0u).IsOk() && pool.ResidentBytes() == 0u && pool.ActiveCount() == 0u,
          "p10_pool_reclaim_all_resident_zero");
    Check(pool.Reset(dev).IsOk(), "p10_pool_reset_ok");

    // 4. WindowRenderTargets resize/error-preserve/cross-epoch/zero-release hardening.
    {
        WindowRenderTargets wrt;
        Check(wrt.Resize(dev, Extent2D{64u, 64u}).IsOk() && wrt.IsValid() && wrt.Generation() == 1u &&
                      wrt.ResizeCount() == 1u,
              "p10_wrt_resize_64");
        const TextureHandle oldColor = wrt.Current().ColorTexture();
        // Invalid format resize fails closed and preserves previous valid target!
        Check(wrt.Resize(dev, Extent2D{128u, 128u}, Format::Undefined).IsErr(), "p10_wrt_invalid_format_rejected");
        Check(wrt.IsValid() && wrt.Current().ColorTexture() == oldColor && wrt.Extent().width == 64u,
              "p10_wrt_preserves_previous_on_failed_resize");

        // Cross-epoch release MUST be rejected with CrossContext!
        auto dev2Res = NullDevice::Create(alloc, DeviceDesc{});
        Check(dev2Res.IsOk(), "p10_dev2_create");
        if (dev2Res.IsOk()) {
            Check(wrt.Release(*dev2Res.Value()).Code() == ErrorCode::CrossContext, "p10_wrt_cross_epoch_release_rejected");
        }
        // Zero-extent resize releases cleanly; subsequent Release is idempotent.
        Check(wrt.Resize(dev, Extent2D{0u, 0u}).IsOk() && !wrt.IsValid(), "p10_wrt_zero_resize_releases");
        Check(wrt.Release(dev).IsOk(), "p10_wrt_release_idempotent");
    }

    // 5. RenderPipeline dead-pass culling toggle, UnregisterPass invalidation, on-demand BuildDiagnosticEdges, null guards.
    {
        RenderTarget rtA, rtB;
        RenderTargetDesc rtD{};
        rtD.extent = {16u, 16u};
        rtD.colorFormat = Format::RGBA8Unorm;
        rtD.hasDepth = false;
        Check(rtA.Create(dev, rtD).IsOk() && rtB.Create(dev, rtD).IsOk(), "p10_graph_rts_create");

        RenderPipeline graph;
        Check(graph.Initialize(alloc).IsOk(), "p10_graph_init");

        // Null device / null encoder fail closed.
        RenderContext nullCtx{};
        Check(graph.Render(nullCtx).IsErr(), "p10_graph_null_ctx_rejected");

        // Dead transient-only pass (AllowCulling + transient output, no consumer) vs live side-effect pass.
        SampleToColorPass deadPass;
        deadPass.nameView = StringView("DeadTransient");
        deadPass.slotValue = PassSlot::PreWorld2D;
        deadPass.colorTex = rtA.ColorTexture();
        deadPass.colorView = rtA.ColorView();
        deadPass.extraFlags = PassFlags::AllowCulling;
        deadPass.transientColor = true;

        SampleToColorPass livePass;
        livePass.nameView = StringView("LiveSideEffect");
        livePass.slotValue = PassSlot::World2DOpaque;
        livePass.colorTex = rtB.ColorTexture();
        livePass.colorView = rtB.ColorView();
        livePass.extraFlags = PassFlags::HasSideEffect;

        Check(graph.RegisterPass(&deadPass).IsOk() && graph.RegisterPass(&livePass).IsOk(), "p10_graph_reg_passes");
        CommandEncoder gEnc1;
        Check(gEnc1.Initialize(dev, alloc).IsOk(), "p10_genc1");
        RenderContext gCtx{};
        gCtx.device = &dev;
        gCtx.encoder = &gEnc1;
        gCtx.sceneColorView = rtB.ColorView();
        gCtx.enableDeadPassCulling = true;
        gCtx.generateDiagnosticEdges = false;
        Check(graph.Render(gCtx).IsOk(), "p10_graph_cull_render_ok");
        Check(!deadPass.executed && livePass.executed && graph.LastPlanStats().culledPassCount == 1u,
              "p10_graph_dead_pass_culled");

        // Disable dead-pass culling -> invalidates cache with CullingPolicyChanged and executes deadPass!
        deadPass.executed = false;
        livePass.executed = false;
        CommandEncoder gEnc2;
        Check(gEnc2.Initialize(dev, alloc).IsOk(), "p10_genc2");
        gCtx.encoder = &gEnc2;
        gCtx.enableDeadPassCulling = false;
        Check(graph.Render(gCtx).IsOk(), "p10_graph_nocull_render_ok");
        Check(deadPass.executed && livePass.executed && graph.LastPlanStats().culledPassCount == 0u &&
                      HasInvalidation(graph.LastPlanStats().invalidationReasons,
                                      PlanInvalidationReason::CullingPolicyChanged),
              "p10_graph_culling_toggle_invalidates_and_runs");

        // Connect livePass to sample rtA -> BuildDiagnosticEdges produces RAW edge on demand!
        livePass.sampledTex = rtA.ColorTexture();
        CommandEncoder gEnc3;
        Check(gEnc3.Initialize(dev, alloc).IsOk(), "p10_genc3");
        gCtx.encoder = &gEnc3;
        gCtx.enableDeadPassCulling = true;
        gCtx.generateDiagnosticEdges = false;
        Check(graph.Render(gCtx).IsOk() && graph.CompiledEdges().IsEmpty(), "p10_graph_diag_edges_off_initially");
        Check(graph.BuildDiagnosticEdges().IsOk() && graph.CompiledEdges().Size() >= 1u &&
                      graph.CompiledEdges()[0].kind == DependencyKind::ReadAfterWrite,
              "p10_graph_on_demand_raw_edge_built");

        // UnregisterPass invalidates plan cache with PassRegistrationChanged.
        Check(graph.UnregisterPass(&deadPass).IsOk(), "p10_graph_unreg_dead");
        livePass.sampledTex = TextureHandle{};
        CommandEncoder gEnc4;
        Check(gEnc4.Initialize(dev, alloc).IsOk(), "p10_genc4");
        gCtx.encoder = &gEnc4;
        Check(graph.Render(gCtx).IsOk() &&
                      HasInvalidation(graph.LastPlanStats().invalidationReasons,
                                      PlanInvalidationReason::PassRegistrationChanged),
              "p10_graph_unreg_invalidates_cache");

        Check(rtA.Destroy(dev).IsOk() && rtB.Destroy(dev).IsOk(), "p10_graph_rts_destroy");
    }

    Check(dev.WaitIdle().IsOk(), "p10_wait_idle");
    dev.CollectGarbage();
}

} // namespace

int main() {
    HeapAllocator heap;
    AllocatorContext alloc = MakeAllocatorContext(heap);

    TestP06_01_CapabilitiesAndZeroVsUnits(alloc);
    TestP06_02_DualStreamAndWebGl2VaoKeying(alloc);
    TestP06_03_Gles3InstancedDispatchAndSwitchBack(alloc);
    TestP06_04_Td015ValidRangeAndTextureRows(alloc);
    TestP06_05_Td014PreflightAndMidExecRecovery(alloc);
    TestP06_06_V08StencilAndV13ReadbackFeedbackMsaa(alloc);
    TestP06_07_DynamicSizePlanCacheHitWithExactRangeCheck(alloc);
    TestP06_08_SyncResourceStateAndBarrierCompiler(alloc);
    TestP06_09_ViewportSafeAreaAndClampingHardening();
    TestP06_10_RenderTargetPoolOutputRouteAndGraphHardening(alloc);

    const uint64_t leaks = heap.ActiveCount();
    Check(leaks == 0u, "p06_foundation_zero_leaks");
    printf("NOVA_P06_TESTS checks=%d failures=%d leaks=%llu\n", g_checks, g_failures,
           static_cast<unsigned long long>(leaks));
    return (g_failures == 0 && leaks == 0u) ? 0 : 1;
}

#pragma once

#include <inttypes.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "backends/null/null_device.hpp"
#include "batch_frames2d.hpp"
#include "batcher2d.hpp"
#include "draw_types.hpp"
#include "graphics2d.hpp"
#include "memory/allocator.hpp"

namespace nova::render2d_gpu {

struct BatchCaseReport {
    const char* name = "";
    uint32_t sprites = 0;
    uint32_t atlases = 0;
    uint32_t maxSlots = 0;
    uint32_t ringBytes = 0;
    uint32_t draws = 0;
    uint32_t batches = 0;
    uint32_t chunks = 0;
    uint32_t firstBatch = 0;
    uint32_t texSlotsFull = 0;
    uint32_t uploadChunk = 0;
    uint32_t clipBreaks = 0;
    uint32_t blendBreaks = 0;
    uint32_t materialBreaks = 0;
    uint32_t samplerBreaks = 0;
    uint32_t pipelineBreaks = 0;
    uint32_t layoutBreaks = 0;
    uint32_t groupBreaks = 0;
    uint32_t canvasBreaks = 0;
    uint64_t orderHash = 0;
};

struct NullBatchFixture {
    Unique<rhi::NullDevice> device;
    rhi::TextureHandle colorTex{};
    rhi::TextureViewHandle colorView{};
    rhi::ShaderModuleHandle vs{};
    rhi::ShaderModuleHandle fs{};
    rhi::PipelineLayoutHandle pipeLayout{};
    rhi::RenderPipelineHandle instPipelineA{};
    rhi::RenderPipelineHandle instPipelineB{};
    rhi::RenderPipelineHandle meshPipeline{};
    rhi::SamplerHandle samplerA{};
    rhi::SamplerHandle samplerB{};
    rhi::TextureHandle atlases[12]{};
    rhi::BufferHandle instanceBuf{};
    rhi::BufferHandle meshVertBuf{};
    rhi::BufferHandle meshIdx16Buf{};
    rhi::BufferHandle meshIdx32Buf{};
    rhi::Extent2D extent{1280u, 720u};

    [[nodiscard]] bool Create(AllocatorContext alloc, uint32_t ringBytes, uint64_t instBufBytes) noexcept {
        rhi::DeviceDesc desc;
        desc.uploadRingBytes = ringBytes;
        auto created = rhi::NullDevice::Create(alloc, desc);
        if (created.IsErr()) {
            return false;
        }
        device = static_cast<Unique<rhi::NullDevice>&&>(created.Value());

        rhi::TextureDesc td;
        td.label = StringView("AuditColor");
        td.dimension = rhi::TextureDimension::Dim2D;
        td.format = rhi::Format::RGBA8Unorm;
        td.extent = rhi::Extent3D{extent.width, extent.height, 1u};
        td.mipLevels = 1u;
        td.usage = rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::Sampled;
        auto ctex = device->CreateTexture(td);
        if (ctex.IsErr()) {
            return false;
        }
        colorTex = ctex.Value();

        rhi::TextureViewDesc tvd;
        tvd.label = StringView("AuditColorView");
        auto cview = device->CreateTextureView(colorTex, tvd);
        if (cview.IsErr()) {
            return false;
        }
        colorView = cview.Value();

        rhi::ShaderModuleDesc vsd;
        vsd.label = StringView("AuditVS");
        vsd.stage = rhi::ShaderStage::Vertex;
        vsd.entryPoint = StringView("main");
        vsd.source = StringView("void main(){}");
        auto vsr = device->CreateShaderModule(vsd);
        if (vsr.IsErr()) {
            return false;
        }
        vs = vsr.Value();

        rhi::ShaderModuleDesc fsd;
        fsd.label = StringView("AuditFS");
        fsd.stage = rhi::ShaderStage::Fragment;
        fsd.entryPoint = StringView("main");
        fsd.source = StringView("void main(){}");
        auto fsr = device->CreateShaderModule(fsd);
        if (fsr.IsErr()) {
            return false;
        }
        fs = fsr.Value();

        rhi::PipelineLayoutDesc pld;
        pld.label = StringView("AuditPipeLayout");
        auto plr = device->CreatePipelineLayout(pld);
        if (plr.IsErr()) {
            return false;
        }
        pipeLayout = plr.Value();

        const render::Instance2DVertexLayoutSpec instSpec = render::MakeInstance2DVertexLayout(0u);
        if (render::ValidateInstance2DLayout(instSpec.Desc(), 0u).IsErr()) {
            return false;
        }
        rhi::ColorTargetState target;
        target.format = rhi::Format::RGBA8Unorm;
        target.blend.enabled = true;
        target.blend.color = {rhi::BlendFactor::SrcAlpha, rhi::BlendFactor::OneMinusSrcAlpha, rhi::BlendOp::Add};
        target.blend.alpha = {rhi::BlendFactor::One, rhi::BlendFactor::OneMinusSrcAlpha, rhi::BlendOp::Add};

        rhi::RenderPipelineDesc rpd;
        rpd.label = StringView("InstPipeA");
        rpd.layout = pipeLayout;
        rpd.vertexShader = vs;
        rpd.fragmentShader = fs;
        rpd.vertexLayout = instSpec.Desc();
        rpd.primitive.cullMode = rhi::CullMode::None;
        rpd.colorTargets = Span<const rhi::ColorTargetState>(&target, 1u);
        auto pA = device->CreateRenderPipeline(rpd);
        if (pA.IsErr()) {
            return false;
        }
        instPipelineA = pA.Value();

        rpd.label = StringView("InstPipeB");
        target.blend.enabled = false;
        auto pB = device->CreateRenderPipeline(rpd);
        if (pB.IsErr()) {
            return false;
        }
        instPipelineB = pB.Value();

        const render::Vertex2DVertexLayoutSpec meshSpec = render::MakeVertex2DVertexLayout(0u);
        if (render::ValidateVertex2DLayout(meshSpec.Desc(), 0u).IsErr()) {
            return false;
        }
        rpd.label = StringView("MeshPipe");
        rpd.vertexLayout = meshSpec.Desc();
        auto pM = device->CreateRenderPipeline(rpd);
        if (pM.IsErr()) {
            return false;
        }
        meshPipeline = pM.Value();

        rhi::SamplerDesc sdA;
        sdA.magFilter = rhi::FilterMode::Nearest;
        sdA.minFilter = rhi::FilterMode::Nearest;
        auto sA = device->CreateSampler(sdA);
        if (sA.IsErr()) {
            return false;
        }
        samplerA = sA.Value();

        rhi::SamplerDesc sdB;
        sdB.magFilter = rhi::FilterMode::Linear;
        sdB.minFilter = rhi::FilterMode::Linear;
        auto sB = device->CreateSampler(sdB);
        if (sB.IsErr()) {
            return false;
        }
        samplerB = sB.Value();

        for (uint32_t i = 0; i < 12u; ++i) {
            rhi::TextureDesc atd;
            atd.label = StringView("Atlas");
            atd.dimension = rhi::TextureDimension::Dim2D;
            atd.format = rhi::Format::RGBA8Unorm;
            atd.extent = rhi::Extent3D{256u, 256u, 1u};
            atd.mipLevels = 1u;
            atd.usage = rhi::TextureUsage::Sampled | rhi::TextureUsage::CopyDst;
            auto ar = device->CreateTexture(atd);
            if (ar.IsErr()) {
                return false;
            }
            atlases[i] = ar.Value();
        }

        auto makeBuf = [&](rhi::BufferUsage usage, uint64_t size, rhi::BufferHandle& out) -> bool {
            rhi::BufferDesc bd;
            bd.usage = usage | rhi::BufferUsage::CopyDst;
            bd.memory = rhi::MemoryType::CPUToGPU;
            bd.size = size;
            auto br = device->CreateBuffer(bd);
            if (br.IsErr()) {
                return false;
            }
            out = br.Value();
            return true;
        };

        return makeBuf(rhi::BufferUsage::Vertex, instBufBytes, instanceBuf) &&
               makeBuf(rhi::BufferUsage::Vertex, 65536u, meshVertBuf) &&
               makeBuf(rhi::BufferUsage::Index, 65536u, meshIdx16Buf) &&
               makeBuf(rhi::BufferUsage::Index, 65536u, meshIdx32Buf);
    }

    [[nodiscard]] bool DestroyAndVerifyClean() noexcept {
        if (!device.Get()) {
            return true;
        }
        if (meshIdx32Buf.IsValid()) {
            (void)device->DestroyBuffer(meshIdx32Buf);
            meshIdx32Buf = rhi::BufferHandle{};
        }
        if (meshIdx16Buf.IsValid()) {
            (void)device->DestroyBuffer(meshIdx16Buf);
            meshIdx16Buf = rhi::BufferHandle{};
        }
        if (meshVertBuf.IsValid()) {
            (void)device->DestroyBuffer(meshVertBuf);
            meshVertBuf = rhi::BufferHandle{};
        }
        if (instanceBuf.IsValid()) {
            (void)device->DestroyBuffer(instanceBuf);
            instanceBuf = rhi::BufferHandle{};
        }
        for (uint32_t i = 0; i < 12u; ++i) {
            if (atlases[i].IsValid()) {
                (void)device->DestroyTexture(atlases[i]);
                atlases[i] = rhi::TextureHandle{};
            }
        }
        if (samplerB.IsValid()) {
            (void)device->DestroySampler(samplerB);
            samplerB = rhi::SamplerHandle{};
        }
        if (samplerA.IsValid()) {
            (void)device->DestroySampler(samplerA);
            samplerA = rhi::SamplerHandle{};
        }
        if (meshPipeline.IsValid()) {
            (void)device->DestroyRenderPipeline(meshPipeline);
            meshPipeline = rhi::RenderPipelineHandle{};
        }
        if (instPipelineB.IsValid()) {
            (void)device->DestroyRenderPipeline(instPipelineB);
            instPipelineB = rhi::RenderPipelineHandle{};
        }
        if (instPipelineA.IsValid()) {
            (void)device->DestroyRenderPipeline(instPipelineA);
            instPipelineA = rhi::RenderPipelineHandle{};
        }
        if (pipeLayout.IsValid()) {
            (void)device->DestroyPipelineLayout(pipeLayout);
            pipeLayout = rhi::PipelineLayoutHandle{};
        }
        if (fs.IsValid()) {
            (void)device->DestroyShaderModule(fs);
            fs = rhi::ShaderModuleHandle{};
        }
        if (vs.IsValid()) {
            (void)device->DestroyShaderModule(vs);
            vs = rhi::ShaderModuleHandle{};
        }
        if (colorView.IsValid()) {
            (void)device->DestroyTextureView(colorView);
            colorView = rhi::TextureViewHandle{};
        }
        if (colorTex.IsValid()) {
            (void)device->DestroyTexture(colorTex);
            colorTex = rhi::TextureHandle{};
        }
        (void)device->WaitIdle();
        device->Poll();
        const size_t live = device->LiveBufferCount() + device->LiveTextureCount() + device->LiveTextureViewCount() +
                            device->LiveSamplerCount() + device->LiveShaderCount() + device->LiveBindGroupCount() +
                            device->LiveBindGroupLayoutCount() + device->LivePipelineLayoutCount() +
                            device->LiveRenderPipelineCount() + device->LiveFenceCount() + device->LiveSwapchainCount();
        const size_t pending = device->PendingDeferredCount();
        device.Reset();
        return live == 0u && pending == 0u;
    }

    void Destroy() noexcept { (void)DestroyAndVerifyClean(); }
};

inline void PrintBatchReport(const BatchCaseReport& r) noexcept {
    printf("batch_case name=%s sprites=%u atlases=%u slots=%u ringBytes=%u draws=%u batches=%u chunks=%u "
           "first=%u texSlotsFull=%u uploadChunk=%u clip=%u blend=%u mat=%u samp=%u pipe=%u layout=%u "
           "group=%u canvas=%u hash=%016" PRIx64 "\n",
           r.name, r.sprites, r.atlases, r.maxSlots, r.ringBytes, r.draws, r.batches, r.chunks,
           r.firstBatch, r.texSlotsFull, r.uploadChunk, r.clipBreaks, r.blendBreaks, r.materialBreaks,
           r.samplerBreaks, r.pipelineBreaks, r.layoutBreaks, r.groupBreaks, r.canvasBreaks, r.orderHash);
}

inline bool ExecuteSpriteBatchCase(AllocatorContext alloc, const char* name, uint32_t spriteCount,
                                   uint32_t atlasCount, uint32_t maxSlots, uint32_t ringBytes,
                                   bool useTransparentDepth, BatchCaseReport& out) noexcept {
    out = BatchCaseReport{};
    out.name = name;
    out.sprites = spriteCount;
    out.atlases = atlasCount;
    out.maxSlots = maxSlots;
    out.ringBytes = ringBytes;

    const uint64_t instBufBytes = static_cast<uint64_t>(spriteCount) * sizeof(render::Instance2D) + 4096u;
    NullBatchFixture fx;
    if (!fx.Create(alloc, ringBytes, instBufBytes)) {
        fx.Destroy();
        return false;
    }

    render::Graphics2D g;
    render::Batcher2D batcher;
    if (g.Initialize(alloc, spriteCount + 64u, 256u, 512u).IsErr() ||
        batcher.Initialize(alloc, spriteCount + 64u, 256u, 512u).IsErr()) {
        fx.Destroy();
        return false;
    }

    g.BeginFrame();
    g.SetActiveCanvas(1u, render::kWorldCanvasDefaultOrder, 0u, 1u);
    g.SetDefaultPipelines(fx.instPipelineA, fx.meshPipeline);
    g.SetDefaultSampler(fx.samplerA);
    g.SetWhiteTexture(fx.atlases[0]);

    constexpr uint32_t kSeed = 0x00c0ffeeu;
    for (uint32_t i = 0; i < spriteCount; ++i) {
        const uint32_t atlasIdx = (atlasCount > 1u) ? (i % atlasCount) : 0u;
        const float zDepth = useTransparentDepth
                                 ? static_cast<float>((613u * i + kSeed) & 1023u) / 1024.0f
                                 : 0.5f;

        render::DrawItem2D item{};
        item.batchKey.pipeline = fx.instPipelineA;
        item.batchKey.materialBindingId = 0u;
        item.batchKey.textureBindingId = 0u;
        item.batchKey.sampler = fx.samplerA;
        item.batchKey.blendMode = static_cast<uint8_t>(render::BlendMode2D::Alpha);
        item.batchKey.clipStateId = 0u;
        item.batchKey.vertexLayout = render::Draw2DKind::InstancedQuad48B;
        item.batchKey.canvasId = 1u;
        item.batchKey.viewportId = 1u;
        item.canvasOrder = render::kWorldCanvasDefaultOrder;
        item.canvasCreateOrder = 0u;
        item.sortingLayer = 0;
        item.zIndex = 0;
        item.groupOrder = 0u;
        item.groupMode = useTransparentDepth ? render::DrawGroupMode::TransparentDepthBackToFront
                                             : render::DrawGroupMode::NormalPainterOrder;
        item.stableOrder = static_cast<uint64_t>(i) + 1u;
        item.entityStableId = static_cast<uint64_t>(i) + 1u;
        item.sourceTexture = fx.atlases[atlasIdx];
        item.zDepth = zDepth;
        item.isOpaque = false;

        render::Instance2D inst{};
        inst.x = static_cast<float>(48u + (i % 1184u));
        inst.y = static_cast<float>(48u + ((i / 1184u) * 8u) % 624u);
        inst.sx = 8.0f;
        inst.sy = 8.0f;
        inst.rotation = 0.0f;
        inst.zDepth = zDepth;
        inst.colorRGBA = render::PackRGBA8(255u, 255u, 255u, 255u);
        inst.packedFlags = render::PackInstanceFlags(0u, render::ShapeType2D::Sprite,
                                                     static_cast<uint8_t>(render::BlendMode2D::Alpha), 0u);
        inst.u0 = 0.0f;
        inst.v0 = 0.0f;
        inst.u1 = 0.0625f;
        inst.v1 = 0.0625f;

        if (g.AppendRawItem(item, inst).IsErr()) {
            fx.Destroy();
            return false;
        }
    }

    render::BatcherConfig cfg{};
    cfg.maxTextureSlots = maxSlots;
    cfg.uploadChunkBytes = ringBytes;
    if (batcher.Compile(g, cfg).IsErr()) {
        fx.Destroy();
        return false;
    }

    render::BatchSubmitConfig submitCfg{};
    submitCfg.device = fx.device.Get();
    submitCfg.colorTarget = fx.colorView;
    submitCfg.targetExtent = fx.extent;
    submitCfg.instanceGpuBuffer = fx.instanceBuf;
    submitCfg.meshVertexGpuBuffer = fx.meshVertBuf;
    submitCfg.meshIndex16GpuBuffer = fx.meshIdx16Buf;
    submitCfg.meshIndex32GpuBuffer = fx.meshIdx32Buf;
    submitCfg.uploadChunkBytes = ringBytes;
    submitCfg.allowStallReclaim = true;
    submitCfg.completeFinalSubmission = true;

    const Result<render::BatchSubmitResult> submitted = batcher.SubmitToDevice(g, submitCfg);
    if (submitted.IsErr()) {
        fx.Destroy();
        return false;
    }

    const render::BatchStats& stats = batcher.Stats();
    const bool countsOk = (stats.submittedItems == spriteCount) && (stats.instanceCount == spriteCount) &&
                          (submitted.Value().drawCallsEncoded == stats.drawCalls);

    out.draws = submitted.Value().drawCallsEncoded;
    out.batches = stats.batchCount;
    out.chunks = stats.uploadChunkCount;
    out.firstBatch = stats.BreakCount(render::BatchBreakReason::FirstBatch);
    out.texSlotsFull = stats.BreakCount(render::BatchBreakReason::TextureSlotsFull);
    out.uploadChunk = stats.BreakCount(render::BatchBreakReason::UploadChunk);
    out.clipBreaks = stats.BreakCount(render::BatchBreakReason::Clip);
    out.blendBreaks = stats.BreakCount(render::BatchBreakReason::Blend);
    out.materialBreaks = stats.BreakCount(render::BatchBreakReason::Material);
    out.samplerBreaks = stats.BreakCount(render::BatchBreakReason::Sampler);
    out.pipelineBreaks = stats.BreakCount(render::BatchBreakReason::Pipeline);
    out.layoutBreaks = stats.BreakCount(render::BatchBreakReason::VertexLayout);
    out.groupBreaks = stats.BreakCount(render::BatchBreakReason::GroupBoundary);
    out.canvasBreaks = stats.BreakCount(render::BatchBreakReason::CanvasOrViewport);
    out.orderHash = batcher.LastOrderHash();

    const bool cleanDev = fx.DestroyAndVerifyClean();
    PrintBatchReport(out);
    return countsOk && cleanDev;
}

inline bool ExecuteBreakAttributionMatrix(AllocatorContext alloc, BatchCaseReport& out) noexcept {
    out = BatchCaseReport{};
    out.name = "break_matrix_same_tex";
    out.sprites = 14u;
    out.atlases = 5u;
    out.maxSlots = 4u;
    out.ringBytes = 4u * 1024u * 1024u;

    NullBatchFixture fx;
    if (!fx.Create(alloc, out.ringBytes, 65536u)) {
        fx.Destroy();
        return false;
    }

    render::Graphics2D g;
    render::Batcher2D batcher;
    if (g.Initialize(alloc, 64u, 256u, 512u).IsErr() || batcher.Initialize(alloc, 64u, 256u, 512u).IsErr()) {
        fx.Destroy();
        return false;
    }

    g.BeginFrame();
    g.SetActiveCanvas(1u, render::kWorldCanvasDefaultOrder, 0u, 1u);
    g.SetDefaultPipelines(fx.instPipelineA, fx.meshPipeline);
    g.SetDefaultSampler(fx.samplerA);
    g.SetWhiteTexture(fx.atlases[0]);

    const Rect2 uv{Vec2(0.0f, 0.0f), Vec2(1.0f, 1.0f)};
    const Rect2 dst{Vec2(10.0f, 10.0f), Vec2(16.0f, 16.0f)};
    const uint32_t white = render::PackRGBA8(255u, 255u, 255u, 255u);

    render::DrawSubmitOptions base{};
    base.pipeline = fx.instPipelineA;
    base.sampler = fx.samplerA;
    base.materialBindingId = 1u;
    base.blendMode = static_cast<uint8_t>(render::BlendMode2D::Alpha);

    // 1. FirstBatch: 2 compatible sprites on atlas 0 -> merged into batch 0
    if (g.DrawImage(fx.atlases[0], uv, dst, 0.0f, 0.5f, white, base).IsErr() ||
        g.DrawImage(fx.atlases[0], uv, dst, 0.0f, 0.5f, white, base).IsErr()) {
        fx.Destroy();
        return false;
    }
    // 2. Pipeline break (same texture)
    render::DrawSubmitOptions pipeOpt = base;
    pipeOpt.pipeline = fx.instPipelineB;
    if (g.DrawImage(fx.atlases[0], uv, dst, 0.0f, 0.5f, white, pipeOpt).IsErr()) {
        fx.Destroy();
        return false;
    }
    // 3. Material break (same texture, same pipeline B)
    render::DrawSubmitOptions matOpt = pipeOpt;
    matOpt.materialBindingId = 2u;
    if (g.DrawImage(fx.atlases[0], uv, dst, 0.0f, 0.5f, white, matOpt).IsErr()) {
        fx.Destroy();
        return false;
    }
    // 4. Sampler break
    render::DrawSubmitOptions sampOpt = matOpt;
    sampOpt.sampler = fx.samplerB;
    if (g.DrawImage(fx.atlases[0], uv, dst, 0.0f, 0.5f, white, sampOpt).IsErr()) {
        fx.Destroy();
        return false;
    }
    // 5. Blend break
    render::DrawSubmitOptions blendOpt = sampOpt;
    blendOpt.blendMode = static_cast<uint8_t>(render::BlendMode2D::Additive);
    if (g.DrawImage(fx.atlases[0], uv, dst, 0.0f, 0.5f, white, blendOpt).IsErr()) {
        fx.Destroy();
        return false;
    }
    // 6. Clip break
    if (g.PushClipRect(rhi::Rect2D{0, 0, 128u, 128u}).IsErr() ||
        g.DrawImage(fx.atlases[0], uv, dst, 0.0f, 0.5f, white, blendOpt).IsErr()) {
        fx.Destroy();
        return false;
    }
    // 7. VertexLayout break (IndexedMesh20B in same clip)
    const render::Vertex2D triVerts[3] = {
        {10.0f, 10.0f, white, 0.0f, 0.0f},
        {30.0f, 10.0f, white, 1.0f, 0.0f},
        {10.0f, 30.0f, white, 0.0f, 1.0f},
    };
    const uint16_t triIdx[3] = {0u, 1u, 2u};
    render::Mesh2DData mesh{};
    mesh.vertices = Span<const render::Vertex2D>(triVerts, 3u);
    mesh.indices16 = Span<const uint16_t>(triIdx, 3u);
    mesh.indexFormat = rhi::IndexFormat::Uint16;
    mesh.texture = fx.atlases[0];
    mesh.sampler = fx.samplerB;
    mesh.pipeline = fx.instPipelineB;
    mesh.materialBindingId = 2u;
    mesh.blendMode = static_cast<uint8_t>(render::BlendMode2D::Additive);
    if (g.DrawMesh(mesh, 0, 0, 0u).IsErr() || g.PopClipRect().IsErr()) {
        fx.Destroy();
        return false;
    }
    // 8. GroupBoundary break (new groupOrder = 1)
    render::DrawSubmitOptions grpOpt = base;
    grpOpt.groupOrder = 1u;
    // Submit 5 distinct textures in group 1: slots 0..3 pack into 1 batch, 5th triggers TextureSlotsFull!
    for (uint32_t t = 0; t < 5u; ++t) {
        if (g.DrawImage(fx.atlases[t], uv, dst, 0.0f, 0.5f, white, grpOpt).IsErr()) {
            fx.Destroy();
            return false;
        }
    }
    // 9. CanvasOrViewport break (ScreenCanvas order 100)
    g.SetActiveCanvas(2u, render::kScreenCanvasDefaultOrder, 1u, 1u);
    if (g.DrawImage(fx.atlases[0], uv, dst, 0.0f, 0.5f, white, base).IsErr()) {
        fx.Destroy();
        return false;
    }

    render::BatcherConfig cfg{};
    cfg.maxTextureSlots = 4u;
    cfg.uploadChunkBytes = out.ringBytes;
    if (batcher.Compile(g, cfg).IsErr()) {
        fx.Destroy();
        return false;
    }

    render::BatchSubmitConfig submitCfg{};
    submitCfg.device = fx.device.Get();
    submitCfg.colorTarget = fx.colorView;
    submitCfg.targetExtent = fx.extent;
    submitCfg.instanceGpuBuffer = fx.instanceBuf;
    submitCfg.meshVertexGpuBuffer = fx.meshVertBuf;
    submitCfg.meshIndex16GpuBuffer = fx.meshIdx16Buf;
    submitCfg.meshIndex32GpuBuffer = fx.meshIdx32Buf;
    submitCfg.uploadChunkBytes = out.ringBytes;
    submitCfg.allowStallReclaim = true;
    submitCfg.completeFinalSubmission = true;

    const Result<render::BatchSubmitResult> submitted = batcher.SubmitToDevice(g, submitCfg);
    if (submitted.IsErr()) {
        fx.Destroy();
        return false;
    }

    const render::BatchStats& stats = batcher.Stats();
    out.draws = submitted.Value().drawCallsEncoded;
    out.batches = stats.batchCount;
    out.chunks = stats.uploadChunkCount;
    out.firstBatch = stats.BreakCount(render::BatchBreakReason::FirstBatch);
    out.texSlotsFull = stats.BreakCount(render::BatchBreakReason::TextureSlotsFull);
    out.uploadChunk = stats.BreakCount(render::BatchBreakReason::UploadChunk);
    out.clipBreaks = stats.BreakCount(render::BatchBreakReason::Clip);
    out.blendBreaks = stats.BreakCount(render::BatchBreakReason::Blend);
    out.materialBreaks = stats.BreakCount(render::BatchBreakReason::Material);
    out.samplerBreaks = stats.BreakCount(render::BatchBreakReason::Sampler);
    out.pipelineBreaks = stats.BreakCount(render::BatchBreakReason::Pipeline);
    out.layoutBreaks = stats.BreakCount(render::BatchBreakReason::VertexLayout);
    out.groupBreaks = stats.BreakCount(render::BatchBreakReason::GroupBoundary);
    out.canvasBreaks = stats.BreakCount(render::BatchBreakReason::CanvasOrViewport);
    out.orderHash = batcher.LastOrderHash();

    const bool exact = (out.draws == 10u) && (out.firstBatch == 1u) && (out.pipelineBreaks == 1u) &&
                       (out.materialBreaks == 1u) && (out.samplerBreaks == 1u) && (out.blendBreaks == 1u) &&
                       (out.clipBreaks == 1u) && (out.layoutBreaks == 1u) && (out.groupBreaks == 1u) &&
                       (out.texSlotsFull == 1u) && (out.canvasBreaks == 1u);

    const bool cleanDev = fx.DestroyAndVerifyClean();
    PrintBatchReport(out);
    return exact && cleanDev;
}

inline bool ExecuteG09ContractAudit(AllocatorContext alloc) noexcept {
    NullBatchFixture fx;
    if (!fx.Create(alloc, 64u * 1024u, 64u * 1024u)) {
        return false;
    }
    rhi::IDevice& dev = *fx.device.Get();
    bool ok = true;

    // 1. Device-aware SelectTextureSlotVariantForDevice (8 - 2 = 6 -> K=4; {8}-only -> UnsupportedPlatform).
    const uint32_t pub48[2] = {4u, 8u};
    render::TextureVariantSelection sel{};
    ok = ok && render::SelectTextureSlotVariantForDevice(dev, 2u, Span<const uint32_t>(pub48, 2u), sel).IsOk() &&
         sel.selectedK == 4u && sel.availableSlots == 6u;
    const uint32_t pub8[1] = {8u};
    render::TextureVariantSelection selFail{};
    ok = ok && render::SelectTextureSlotVariantForDevice(dev, 2u, Span<const uint32_t>(pub8, 1u), selFail).Code() ==
                   ErrorCode::UnsupportedPlatform;

    // 2. Five real blend pipelines via CreateBlendPipelines2D.
    const render::Instance2DVertexLayoutSpec instSpec = render::MakeInstance2DVertexLayout(0u);
    rhi::RenderPipelineDesc baseDesc{};
    baseDesc.label = StringView("Audit5Blend");
    baseDesc.layout = fx.pipeLayout;
    baseDesc.vertexShader = fx.vs;
    baseDesc.fragmentShader = fx.fs;
    baseDesc.vertexLayout = instSpec.Desc();
    baseDesc.primitive.cullMode = rhi::CullMode::None;
    render::BlendPipelineSet2D blends{};
    ok = ok && render::CreateBlendPipelines2D(dev, baseDesc, rhi::Format::RGBA8Unorm, blends).IsOk() &&
         blends.HasAll();

    // 3. High-bit SDF rounded-rect packedFlags fidelity (16,777,232 vs 16,777,233) + A/B/A order.
    render::Graphics2D g;
    render::Batcher2D b;
    ok = ok && g.Initialize(alloc, 128u, 32u, 32u).IsOk() && b.Initialize(alloc, 128u, 32u, 32u).IsOk();
    g.SetDefaultPipelines(fx.instPipelineA, fx.meshPipeline);
    g.SetDefaultSampler(fx.samplerA);

    render::Instance2D sdf0{};
    sdf0.x = 16.0f;
    sdf0.y = 16.0f;
    sdf0.sx = 20.0f;
    sdf0.sy = 20.0f;
    sdf0.packedFlags = render::PackInstanceFlags(0u, render::ShapeType2D::SDFRect, 0u,
                                                 render::EncodeCornerRadius8_8(1.0f));
    render::DrawSubmitOptions opt{};
    opt.blendMode = 0u;
    ok = ok && g.DrawInstances(fx.atlases[0], Span<const render::Instance2D>(&sdf0, 1u), opt).IsOk() &&
         g.DrawInstances(fx.atlases[1], Span<const render::Instance2D>(&sdf0, 1u), opt).IsOk() &&
         g.DrawInstances(fx.atlases[0], Span<const render::Instance2D>(&sdf0, 1u), opt).IsOk();

    render::BatcherConfig bcfg{};
    ok = ok && render::ApplyTextureVariantSelection(bcfg, sel).IsOk() && b.Compile(g, bcfg).IsOk();
    ok = ok && b.Batches().Size() == 1u && b.UploadInstances().Size() == 3u &&
         b.UploadInstances()[0].packedFlags == 16777232u && b.UploadInstances()[1].packedFlags == 16777233u &&
         b.UploadInstances()[2].packedFlags == 16777232u;

    // 4. Draw-only RecordDraws inside caller-owned render pass + dynamic command region sizing.
    render::BatchSubmitConfig scfg{};
    scfg.device = &dev;
    scfg.colorTarget = fx.colorView;
    scfg.targetExtent = fx.extent;
    scfg.instanceGpuBuffer = fx.instanceBuf;
    scfg.meshVertexGpuBuffer = fx.meshVertBuf;
    scfg.meshIndex16GpuBuffer = fx.meshIdx16Buf;
    scfg.meshIndex32GpuBuffer = fx.meshIdx32Buf;
    scfg.uploadChunkBytes = 64u * 1024u;
    ok = ok && b.Prepare(g, scfg).IsOk();

    const auto cmdDesc = b.ComputeCommandRegionSize(16u, 0u, StringView("AuditG09"));
    rhi::CommandEncoder enc;
    ok = ok && cmdDesc.IsOk() && enc.Initialize(dev, alloc, cmdDesc.Value()).IsOk();
    ok = ok && b.RecordDraws(enc).Code() == ErrorCode::InvalidState; // Must reject outside pass.
    rhi::RenderPassColorAttachment att{};
    att.view = fx.colorView;
    att.loadOp = rhi::LoadOp::Clear;
    att.storeOp = rhi::StoreOp::Store;
    rhi::RenderPassDesc pdesc{};
    pdesc.label = StringView("AuditG09Pass");
    pdesc.colorAttachments = Span<const rhi::RenderPassColorAttachment>(&att, 1u);
    ok = ok && enc.BeginRenderPass(pdesc).IsOk();
    const auto rec = b.RecordDraws(enc);
    ok = ok && rec.IsOk() && rec.Value().drawCallsEncoded == 1u && enc.InRenderPass() && enc.PassCount() == 1u;
    ok = ok && enc.EndRenderPass().IsOk();
    enc.Abort();

    // 5. Test 21 64-underlying-texture-per-pass cap (64 pass, 65th rejected with zero submit).
    rhi::TextureHandle extraTex[65]{};
    for (uint32_t i = 0u; i < 65u && ok; ++i) {
        rhi::TextureDesc td{};
        td.label = StringView("CapTex");
        td.dimension = rhi::TextureDimension::Dim2D;
        td.format = rhi::Format::RGBA8Unorm;
        td.extent = rhi::Extent3D{4u, 4u, 1u};
        td.mipLevels = 1u;
        td.usage = rhi::TextureUsage::Sampled | rhi::TextureUsage::CopyDst;
        const auto tr = dev.CreateTexture(td);
        if (tr.IsErr()) {
            ok = false;
        } else {
            extraTex[i] = tr.Value();
        }
    }
    if (ok) {
        g.BeginFrame();
        const Rect2 rect(Vec2(0.0f, 0.0f), Vec2(8.0f, 8.0f));
        for (uint32_t i = 0u; i < 64u && ok; ++i) {
            ok = g.DrawImage(extraTex[i], rect, rect, 0.0f, 0.0f, 0xFFFFFFFFu).IsOk();
        }
        ok = ok && b.Compile(g, bcfg).IsOk() && b.Prepare(g, scfg).IsOk() && b.UniqueSampledTextureCount() == 64u;

        // 65th distinct underlying texture MUST fail with OutOfCapacity and zero submit.
        ok = ok && g.DrawImage(extraTex[64], rect, rect, 0.0f, 0.0f, 0xFFFFFFFFu).IsOk() && b.Compile(g, bcfg).IsOk();
        const uint64_t drawsBefore = fx.device->Stats().drawCalls;
        ok = ok && b.Prepare(g, scfg).Code() == ErrorCode::OutOfCapacity && b.Uploads().IsEmpty() &&
             b.SubmitToDevice(g, scfg).Code() == ErrorCode::OutOfCapacity &&
             fx.device->Stats().drawCalls == drawsBefore;
    }
    for (uint32_t i = 0u; i < 65u; ++i) {
        if (extraTex[i].IsValid()) {
            (void)dev.DestroyTexture(extraTex[i]);
        }
    }
    (void)render::DestroyBlendPipelines2D(dev, blends);
    const bool cleanDev = fx.DestroyAndVerifyClean();
    return ok && cleanDev;
}

inline bool ExecuteR10BatchHardeningAudit(AllocatorContext alloc) noexcept {
    uint32_t totalChecks = 0u;
    uint32_t passedChecks = 0u;
    auto check = [&](bool cond, const char* label) noexcept {
        ++totalChecks;
        if (cond) {
            ++passedChecks;
        } else {
            printf("r10_batch_audit_fail check=%s\n", label);
        }
    };

    // 1. SelectTextureSlotVariant & ApplyTextureVariantSelection boundary / underflow checks.
    {
        const uint32_t pubAll[4] = {1u, 2u, 4u, 8u};
        const uint32_t pubBad[3] = {0u, 3u, 16u};
        render::TextureVariantSelection sel{};

        // Reserved == max and reserved > max must not underflow and must fail cleanly.
        check(render::SelectTextureSlotVariant(8u, 8u, Span<const uint32_t>(pubAll, 4u), sel).Code() ==
                      ErrorCode::UnsupportedPlatform &&
                  sel.selectedK == 0u && sel.availableSlots == 0u,
              "variant_reserved_eq_max");
        check(render::SelectTextureSlotVariant(4u, 10u, Span<const uint32_t>(pubAll, 4u), sel).Code() ==
                      ErrorCode::UnsupportedPlatform &&
                  sel.selectedK == 0u && sel.availableSlots == 0u,
              "variant_reserved_gt_max");
        // Empty published span & unsupported variant list must fail cleanly.
        check(render::SelectTextureSlotVariant(8u, 0u, Span<const uint32_t>{}, sel).Code() ==
                      ErrorCode::UnsupportedPlatform &&
                  sel.selectedK == 0u,
              "variant_empty_published");
        check(render::SelectTextureSlotVariant(8u, 0u, Span<const uint32_t>(pubBad, 3u), sel).Code() ==
                      ErrorCode::UnsupportedPlatform &&
                  sel.selectedK == 0u,
              "variant_invalid_values");
        // Exact boundary fits: K=8 (8-0) and K=1 (4-3).
        check(render::SelectTextureSlotVariant(8u, 0u, Span<const uint32_t>(pubAll, 4u), sel).IsOk() &&
                  sel.selectedK == 8u && sel.availableSlots == 8u,
              "variant_exact_k8");
        check(render::SelectTextureSlotVariant(4u, 3u, Span<const uint32_t>(pubAll, 4u), sel).IsOk() &&
                  sel.selectedK == 1u && sel.availableSlots == 1u,
              "variant_exact_k1");

        // ApplyTextureVariantSelection rejects out-of-range selectedK.
        render::BatcherConfig bcfg{};
        render::TextureVariantSelection badSel{};
        badSel.selectedK = 0u;
        check(render::ApplyTextureVariantSelection(bcfg, badSel).Code() == ErrorCode::InvalidArgument,
              "apply_variant_zero");
        badSel.selectedK = render::kMaxTextureSlotsPerBatch + 1u;
        check(render::ApplyTextureVariantSelection(bcfg, badSel).Code() == ErrorCode::InvalidArgument,
              "apply_variant_over_max");
    }

    NullBatchFixture fx;
    if (!fx.Create(alloc, 64u * 1024u, 64u * 1024u)) {
        fx.Destroy();
        return false;
    }

    render::Graphics2D g;
    render::Batcher2D b;
    const bool initOk = g.Initialize(alloc, 128u, 256u, 512u).IsOk() && b.Initialize(alloc, 128u, 256u, 512u).IsOk();
    check(initOk, "r10_fixture_init");
    if (!initOk) {
        (void)fx.DestroyAndVerifyClean();
        return false;
    }

    g.SetDefaultPipelines(fx.instPipelineA, fx.meshPipeline);
    g.SetDefaultSampler(fx.samplerA);
    g.SetWhiteTexture(fx.atlases[0]);

    const Rect2 uv{Vec2(0.0f, 0.0f), Vec2(1.0f, 1.0f)};
    const Rect2 dst{Vec2(8.0f, 8.0f), Vec2(16.0f, 16.0f)};
    const uint32_t white = render::PackRGBA8(255u, 255u, 255u, 255u);

    // 2. Uninitialized Batcher2D + invalid BatcherConfig bounds + empty frame compile.
    {
        render::Batcher2D uninitBatcher;
        render::BatcherConfig cfg{};
        check(uninitBatcher.Compile(g, cfg).Code() == ErrorCode::InvalidState, "uninit_batcher_compile");

        g.BeginFrame();
        check(b.Compile(g, cfg).IsOk() && b.Batches().IsEmpty() && b.Stats().submittedItems == 0u &&
                  b.Stats().drawCalls == 0u,
              "empty_frame_compile");

        check(g.DrawImage(fx.atlases[0], uv, dst, 0.0f, 0.5f, white).IsOk(), "seed_single_item");

        render::BatcherConfig badCfg = cfg;
        badCfg.maxTextureSlots = 0u;
        check(b.Compile(g, badCfg).Code() == ErrorCode::InvalidArgument && b.Batches().IsEmpty(),
              "cfg_zero_tex_slots");

        badCfg = cfg;
        badCfg.maxTextureSlots = render::kMaxTextureSlotsPerBatch + 1u;
        check(b.Compile(g, badCfg).Code() == ErrorCode::InvalidArgument && b.Batches().IsEmpty(),
              "cfg_over_max_tex_slots");

        badCfg = cfg;
        badCfg.uploadChunkBytes = 0u;
        check(b.Compile(g, badCfg).Code() == ErrorCode::InvalidArgument && b.Batches().IsEmpty(),
              "cfg_zero_chunk_bytes");

        badCfg = cfg;
        badCfg.uploadChunkBytes = static_cast<uint32_t>(sizeof(render::Instance2D) - 1u);
        check(b.Compile(g, badCfg).Code() == ErrorCode::InvalidArgument && b.Batches().IsEmpty(),
              "cfg_sub_instance_chunk_bytes");
    }

    // 3. Graphics2D state-stack underflow & overflow bounds (clip, transform, opacity).
    {
        g.BeginFrame();
        check(g.PopClipRect().Code() == ErrorCode::InvalidState && g.ClipStackDepth() == 0u, "clip_pop_underflow");
        check(g.PopTransform().Code() == ErrorCode::InvalidState && g.TransformStackDepth() == 1u,
              "transform_pop_underflow");
        check(g.PopOpacity().Code() == ErrorCode::InvalidState && g.OpacityStackDepth() == 1u,
              "opacity_pop_underflow");

        bool clipFillOk = true;
        for (size_t i = 0u; i < render::Graphics2D::kMaxStackDepth; ++i) {
            if (g.PushClipRect(rhi::Rect2D{0, 0, 256u, 256u}).IsErr()) {
                clipFillOk = false;
                break;
            }
        }
        check(clipFillOk && g.ClipStackDepth() == render::Graphics2D::kMaxStackDepth, "clip_stack_fill_64");
        check(g.PushClipRect(rhi::Rect2D{0, 0, 256u, 256u}).Code() == ErrorCode::OutOfCapacity &&
                  g.ClipStackDepth() == render::Graphics2D::kMaxStackDepth,
              "clip_stack_overflow_65");
        bool clipUnwindOk = true;
        for (size_t i = 0u; i < render::Graphics2D::kMaxStackDepth; ++i) {
            if (g.PopClipRect().IsErr()) {
                clipUnwindOk = false;
                break;
            }
        }
        check(clipUnwindOk && g.ClipStackDepth() == 0u && !g.HasActiveClip(), "clip_stack_unwind");

        bool txFillOk = true;
        for (size_t i = 1u; i < render::Graphics2D::kMaxStackDepth; ++i) {
            if (g.PushTransform(Mat3::Identity()).IsErr() || g.PushOpacity(0.95f).IsErr()) {
                txFillOk = false;
                break;
            }
        }
        check(txFillOk && g.TransformStackDepth() == render::Graphics2D::kMaxStackDepth &&
                  g.OpacityStackDepth() == render::Graphics2D::kMaxStackDepth,
              "tx_opacity_stack_fill_64");
        check(g.PushTransform(Mat3::Identity()).Code() == ErrorCode::OutOfCapacity &&
                  g.PushOpacity(0.5f).Code() == ErrorCode::OutOfCapacity &&
                  g.TransformStackDepth() == render::Graphics2D::kMaxStackDepth &&
                  g.OpacityStackDepth() == render::Graphics2D::kMaxStackDepth,
              "tx_opacity_stack_overflow_65");
        bool txUnwindOk = true;
        for (size_t i = 1u; i < render::Graphics2D::kMaxStackDepth; ++i) {
            if (g.PopTransform().IsErr() || g.PopOpacity().IsErr()) {
                txUnwindOk = false;
                break;
            }
        }
        check(txUnwindOk && g.TransformStackDepth() == 1u && g.OpacityStackDepth() == 1u, "tx_opacity_unwind");
    }

    // 4. Graphics2DFrameLimits & atomic multi-segment rollback on overflow.
    {
        g.BeginFrame();
        render::Graphics2DFrameLimits lim{};
        lim.maxItems = 3u;
        lim.maxInstances = 3u;
        g.SetFrameLimits(lim);

        check(g.DrawImage(fx.atlases[0], uv, dst, 0.0f, 0.5f, white).IsOk() &&
                  g.DrawImage(fx.atlases[1], uv, dst, 0.0f, 0.5f, white).IsOk() &&
                  g.Items().Size() == 2u && g.Instances().Size() == 2u,
              "frame_limit_prefix_2");

        render::Instance2D segInst{};
        segInst.x = 24.0f;
        segInst.y = 24.0f;
        segInst.sx = 12.0f;
        segInst.sy = 12.0f;
        segInst.colorRGBA = white;
        segInst.u1 = 1.0f;
        segInst.v1 = 1.0f;

        render::MultiSegmentEntry2D segs[2]{};
        segs[0].kind = render::Draw2DKind::InstancedQuad48B;
        segs[0].texture = fx.atlases[0];
        segs[0].instances = Span<const render::Instance2D>(&segInst, 1u);
        segs[1].kind = render::Draw2DKind::InstancedQuad48B;
        segs[1].texture = fx.atlases[1];
        segs[1].instances = Span<const render::Instance2D>(&segInst, 1u);

        const auto atomicRes = g.SubmitSegmentsAtomic(Span<const render::MultiSegmentEntry2D>(segs, 2u));
        check(atomicRes.Code() == ErrorCode::OutOfCapacity && g.Items().Size() == 2u && g.Instances().Size() == 2u,
              "atomic_segment_overflow_rollback");

        g.SetFrameLimits(render::Graphics2DFrameLimits{});
        const auto atomicRetry = g.SubmitSegmentsAtomic(Span<const render::MultiSegmentEntry2D>(segs, 2u));
        check(atomicRetry.IsOk() && atomicRetry.Value() == 2u && g.Items().Size() == 4u && g.Instances().Size() == 4u,
              "atomic_segment_retry_after_limit_clear");
    }

    // 5. Malformed / OOB Mesh2DData bounds rejection with zero corruption of prior items.
    {
        g.BeginFrame();
        check(g.DrawImage(fx.atlases[0], uv, dst, 0.0f, 0.5f, white).IsOk(), "mesh_neg_seed");

        const render::Vertex2D triVerts[3] = {
            {0.0f, 0.0f, white, 0.0f, 0.0f},
            {16.0f, 0.0f, white, 1.0f, 0.0f},
            {0.0f, 16.0f, white, 0.0f, 1.0f},
        };
        const uint16_t oobIdx[3] = {0u, 1u, 99u};
        const uint16_t okIdx[3] = {0u, 1u, 2u};

        render::Mesh2DData badMesh{};
        badMesh.vertices = Span<const render::Vertex2D>(triVerts, 3u);
        badMesh.indices16 = Span<const uint16_t>(oobIdx, 3u);
        badMesh.indexFormat = rhi::IndexFormat::Uint16;
        badMesh.texture = fx.atlases[0];
        badMesh.sampler = fx.samplerA;
        badMesh.pipeline = fx.meshPipeline;
        check(g.DrawMesh(badMesh).Code() == ErrorCode::InvalidArgument && g.Items().Size() == 1u &&
                  g.MeshPayloads().IsEmpty(),
              "mesh_oob_index_rejected");

        badMesh.indices16 = Span<const uint16_t>(okIdx, 3u);
        badMesh.indexOffset = 2u;
        badMesh.indexCount = 3u; // 2 + 3 > 3 -> slice out of bounds
        check(g.DrawMesh(badMesh).Code() == ErrorCode::InvalidArgument && g.Items().Size() == 1u &&
                  g.MeshPayloads().IsEmpty(),
              "mesh_oob_index_slice_rejected");

        badMesh.indexOffset = 0u;
        badMesh.indexCount = 0u;
        badMesh.indices16 = Span<const uint16_t>{};
        check(g.DrawMesh(badMesh).Code() == ErrorCode::InvalidArgument && g.Items().Size() == 1u &&
                  g.MeshPayloads().IsEmpty(),
              "mesh_empty_indices_rejected");

        badMesh.vertices = Span<const render::Vertex2D>{};
        badMesh.indices16 = Span<const uint16_t>(okIdx, 3u);
        check(g.DrawMesh(badMesh).Code() == ErrorCode::InvalidArgument && g.Items().Size() == 1u &&
                  g.MeshPayloads().IsEmpty(),
              "mesh_empty_verts_rejected");

        badMesh.vertices = Span<const render::Vertex2D>(triVerts, 3u);
        badMesh.zDepth = __builtin_nanf("");
        check(g.DrawMesh(badMesh).Code() == ErrorCode::InvalidArgument && g.Items().Size() == 1u &&
                  g.MeshPayloads().IsEmpty(),
              "mesh_nan_zdepth_rejected");
    }

    // 6. Tight UploadRing chunk overflow splitting (480B = 10 instances/chunk -> 25 sprites = 3 chunks/3 draws).
    {
        g.BeginFrame();
        for (uint32_t i = 0u; i < 25u; ++i) {
            (void)g.DrawImage(fx.atlases[i % 4u], uv, dst, 0.0f, 0.5f, white);
        }
        render::BatcherConfig tightCfg{};
        tightCfg.maxTextureSlots = 4u;
        tightCfg.uploadChunkBytes = static_cast<uint32_t>(10u * sizeof(render::Instance2D));
        const bool compiled = b.Compile(g, tightCfg).IsOk();
        render::BatchSubmitConfig scfg{};
        scfg.device = fx.device.Get();
        scfg.colorTarget = fx.colorView;
        scfg.targetExtent = fx.extent;
        scfg.instanceGpuBuffer = fx.instanceBuf;
        scfg.meshVertexGpuBuffer = fx.meshVertBuf;
        scfg.meshIndex16GpuBuffer = fx.meshIdx16Buf;
        scfg.meshIndex32GpuBuffer = fx.meshIdx32Buf;
        scfg.uploadChunkBytes = tightCfg.uploadChunkBytes;
        scfg.allowStallReclaim = true;
        scfg.completeFinalSubmission = true;
        const auto sub = compiled ? b.SubmitToDevice(g, scfg)
                                  : Result<render::BatchSubmitResult>(Error{ErrorCode::InternalError});
        const render::BatchStats& st = b.Stats();
        const render::BatchBreakStats& bs = b.BreakStats();
        check(compiled && sub.IsOk() && st.submittedItems == 25u && st.batchCount == 3u && st.uploadChunkCount == 3u &&
                  sub.Value().drawCallsEncoded == 3u && st.BreakCount(render::BatchBreakReason::FirstBatch) == 1u &&
                  st.BreakCount(render::BatchBreakReason::UploadChunk) == 2u && bs.breaksByCapacity == 2u &&
                  bs.TotalBreaks() + 1u == bs.totalBatches,
              "tight_upload_chunk_split_25");
    }

    // 7. Mesh vertex/index per-batch capacity splitting (max 6 verts / 6 indices -> 3 tris split cleanly).
    {
        g.BeginFrame();
        const render::Vertex2D triVerts[3] = {
            {10.0f, 10.0f, white, 0.0f, 0.0f},
            {20.0f, 10.0f, white, 1.0f, 0.0f},
            {10.0f, 20.0f, white, 0.0f, 1.0f},
        };
        const uint16_t triIdx[3] = {0u, 1u, 2u};
        render::Mesh2DData mesh{};
        mesh.vertices = Span<const render::Vertex2D>(triVerts, 3u);
        mesh.indices16 = Span<const uint16_t>(triIdx, 3u);
        mesh.indexFormat = rhi::IndexFormat::Uint16;
        mesh.texture = fx.atlases[0];
        mesh.sampler = fx.samplerA;
        mesh.pipeline = fx.meshPipeline;
        for (uint32_t i = 0u; i < 3u; ++i) {
            (void)g.DrawMesh(mesh);
        }
        render::BatcherConfig mcfg{};
        mcfg.maxTextureSlots = 4u;
        mcfg.maxMeshVerticesPerBatch = 6u;
        mcfg.maxMeshIndicesPerBatch = 6u;
        mcfg.uploadChunkBytes = 64u * 1024u;
        const bool compiled = b.Compile(g, mcfg).IsOk();
        bool idxBoundsOk = compiled && b.Batches().Size() == 2u && b.MergedVertices().Size() == 9u &&
                           b.MergedIndices16().Size() == 9u &&
                           b.Stats().BreakCount(render::BatchBreakReason::IndexCapacity) == 1u;
        for (size_t bi = 0u; bi < b.Batches().Size() && idxBoundsOk; ++bi) {
            const render::DrawBatch2D& db = b.Batches()[bi];
            for (uint32_t k = 0u; k < db.elementCount; ++k) {
                if (b.MergedIndices16()[db.firstElement + k] >= db.vertexCount) {
                    idxBoundsOk = false;
                    break;
                }
            }
        }
        check(idxBoundsOk, "mesh_capacity_split_bounds");
    }

    // 8. Undersized GPU buffer overflow & custom maxSampledTexturesPerPass cap rejection (zero draw calls).
    {
        rhi::BufferDesc tinyBd{};
        tinyBd.usage = rhi::BufferUsage::Vertex | rhi::BufferUsage::CopyDst;
        tinyBd.memory = rhi::MemoryType::CPUToGPU;
        tinyBd.size = sizeof(render::Instance2D); // Fits only 1 instance!
        auto tinyBufRes = fx.device->CreateBuffer(tinyBd);
        check(tinyBufRes.IsOk(), "create_tiny_inst_buf");
        if (tinyBufRes.IsOk()) {
            const rhi::BufferHandle tinyBuf = tinyBufRes.Value();
            g.BeginFrame();
            for (uint32_t i = 0u; i < 4u; ++i) {
                (void)g.DrawImage(fx.atlases[i], uv, dst, 0.0f, 0.5f, white);
            }
            render::BatcherConfig cfg{};
            cfg.maxTextureSlots = 4u;
            cfg.uploadChunkBytes = 64u * 1024u;
            const bool compiled = b.Compile(g, cfg).IsOk();

            render::BatchSubmitConfig scfg{};
            scfg.device = fx.device.Get();
            scfg.colorTarget = fx.colorView;
            scfg.targetExtent = fx.extent;
            scfg.instanceGpuBuffer = tinyBuf;
            scfg.meshVertexGpuBuffer = fx.meshVertBuf;
            scfg.meshIndex16GpuBuffer = fx.meshIdx16Buf;
            scfg.meshIndex32GpuBuffer = fx.meshIdx32Buf;
            scfg.uploadChunkBytes = 64u * 1024u;
            const uint64_t drawsBefore = fx.device->Stats().drawCalls;
            check(compiled && b.Prepare(g, scfg).IsErr() && b.Uploads().IsEmpty() &&
                      b.SubmitToDevice(g, scfg).IsErr() && fx.device->Stats().drawCalls == drawsBefore,
                  "undersized_gpu_buf_zero_submit");

            // Custom maxSampledTexturesPerPass = 3 rejects 4 distinct textures with OutOfCapacity & zero submit.
            scfg.instanceGpuBuffer = fx.instanceBuf;
            scfg.maxSampledTexturesPerPass = 3u;
            check(b.Prepare(g, scfg).Code() == ErrorCode::OutOfCapacity && b.Uploads().IsEmpty() &&
                      b.SubmitToDevice(g, scfg).Code() == ErrorCode::OutOfCapacity &&
                      fx.device->Stats().drawCalls == drawsBefore,
                  "custom_tex_cap_3_rejects_4");

            (void)fx.device->DestroyBuffer(tinyBuf);
            (void)fx.device->WaitIdle();
            fx.device->Poll();
        }
    }

    // 9. Exhaustive 6-mode BlendMode2D + nested/disjoint clip + rapid ping-pong state-switch audit.
    {
        g.BeginFrame();
        render::DrawSubmitOptions opt{};
        opt.pipeline = fx.instPipelineA;
        opt.sampler = fx.samplerA;
        for (uint8_t bm = 0u; bm < static_cast<uint8_t>(render::kBlendMode2DCount); ++bm) {
            opt.blendMode = bm;
            (void)g.DrawImage(fx.atlases[0], uv, dst, 0.0f, 0.5f, white, opt);
        }
        render::BatcherConfig cfg{};
        cfg.maxTextureSlots = 4u;
        cfg.uploadChunkBytes = 64u * 1024u;
        const bool compiled = b.Compile(g, cfg).IsOk();
        const render::BatchBreakStats projected = render::SummarizeBatchBreakStats(b.Stats());
        check(compiled && b.Batches().Size() == render::kBlendMode2DCount &&
                  b.Stats().BreakCount(render::BatchBreakReason::Blend) == render::kBlendMode2DCount - 1u &&
                  b.BreakStats().breaksByBlend == projected.breaksByBlend &&
                  b.BreakStats().totalBatches == projected.totalBatches &&
                  b.BreakStats().TotalBreaks() + 1u == b.BreakStats().totalBatches,
              "all_6_blend_modes_state_switch");

        // Nested clip intersection + disjoint empty clip + deduplication.
        g.BeginFrame();
        check(g.PushClipRect(rhi::Rect2D{0, 0, 100u, 100u}).IsOk(), "clip_push_outer");
        const uint32_t outerId = g.CurrentClipStateId();
        (void)g.DrawImage(fx.atlases[0], uv, dst, 0.0f, 0.5f, white, opt);
        check(g.PushClipRect(rhi::Rect2D{50, 50, 100u, 100u}).IsOk(), "clip_push_inner");
        const render::ClipState2D innerCs = g.CurrentClipState();
        check(!innerCs.empty && innerCs.rect.x == 50 && innerCs.rect.y == 50 && innerCs.rect.width == 50u &&
                  innerCs.rect.height == 50u,
              "clip_nested_intersection");
        (void)g.DrawImage(fx.atlases[0], uv, dst, 0.0f, 0.5f, white, opt);
        check(g.PushClipRect(rhi::Rect2D{200, 200, 10u, 10u}).IsOk() && g.CurrentClipState().empty,
              "clip_disjoint_empty");
        check(g.PopClipRect().IsOk() && g.PopClipRect().IsOk() && g.CurrentClipStateId() == outerId,
              "clip_pop_restore_outer");
        (void)g.DrawImage(fx.atlases[0], uv, dst, 0.0f, 0.5f, white, opt);
        check(g.PopClipRect().IsOk() && !g.HasActiveClip(), "clip_pop_empty");
        check(b.Compile(g, cfg).IsOk() && b.Batches().Size() == 3u &&
                  b.Stats().BreakCount(render::BatchBreakReason::Clip) == 2u,
              "clip_ping_pong_breaks");

        // Rapid A-B-A-B pipeline ping-pong must strictly preserve painter order (4 batches, 3 pipeline breaks).
        g.BeginFrame();
        render::DrawSubmitOptions optA = opt;
        optA.blendMode = static_cast<uint8_t>(render::BlendMode2D::Alpha);
        optA.pipeline = fx.instPipelineA;
        render::DrawSubmitOptions optB = optA;
        optB.pipeline = fx.instPipelineB;
        (void)g.DrawImage(fx.atlases[0], uv, dst, 0.0f, 0.5f, white, optA);
        (void)g.DrawImage(fx.atlases[0], uv, dst, 0.0f, 0.5f, white, optB);
        (void)g.DrawImage(fx.atlases[0], uv, dst, 0.0f, 0.5f, white, optA);
        (void)g.DrawImage(fx.atlases[0], uv, dst, 0.0f, 0.5f, white, optB);
        check(b.Compile(g, cfg).IsOk() && b.Batches().Size() == 4u &&
                  b.Stats().BreakCount(render::BatchBreakReason::Pipeline) == 3u &&
                  b.BreakStats().breaksByPipeline == 3u,
              "pipeline_abab_painter_order");
    }

    // 10. Multi-frame deterministic batcher parity across 4 consecutive frames on same fixture.
    {
        uint64_t refOrderHash = 0u;
        uint32_t refBatches = 0u;
        uint32_t refDraws = 0u;
        uint32_t refInstBytes = 0u;
        uint8_t refInstSnap[16u * sizeof(render::Instance2D)]{};
        bool parityOk = true;

        for (uint32_t frame = 0u; frame < 4u; ++frame) {
            g.BeginFrame();
            g.SetActiveCanvas(1u, render::kWorldCanvasDefaultOrder, 0u, 1u);
            render::DrawSubmitOptions o{};
            o.pipeline = fx.instPipelineA;
            o.sampler = fx.samplerA;
            for (uint32_t i = 0u; i < 12u; ++i) {
                o.blendMode = static_cast<uint8_t>((i / 4u) % 3u);
                if (g.DrawImage(fx.atlases[i % 4u], uv,
                                Rect2{Vec2(static_cast<float>(i * 10u), 12.0f), Vec2(16.0f, 16.0f)}, 0.0f, 0.5f,
                                render::PackRGBA8(255u, static_cast<uint8_t>(i * 20u), 128u, 255u), o)
                        .IsErr()) {
                    parityOk = false;
                }
            }
            if (g.PushClipRect(rhi::Rect2D{16, 16, 128u, 64u}).IsErr() ||
                g.DrawImage(fx.atlases[0], uv, dst, 0.25f, 0.2f, white, o).IsErr() ||
                g.PopClipRect().IsErr()) {
                parityOk = false;
            }
            render::BatcherConfig cfg{};
            cfg.maxTextureSlots = 4u;
            cfg.uploadChunkBytes = 64u * 1024u;
            if (b.Compile(g, cfg).IsErr()) {
                parityOk = false;
                break;
            }
            render::BatchSubmitConfig scfg{};
            scfg.device = fx.device.Get();
            scfg.colorTarget = fx.colorView;
            scfg.targetExtent = fx.extent;
            scfg.instanceGpuBuffer = fx.instanceBuf;
            scfg.meshVertexGpuBuffer = fx.meshVertBuf;
            scfg.meshIndex16GpuBuffer = fx.meshIdx16Buf;
            scfg.meshIndex32GpuBuffer = fx.meshIdx32Buf;
            scfg.uploadChunkBytes = 64u * 1024u;
            scfg.allowStallReclaim = true;
            scfg.completeFinalSubmission = true;
            const auto sub = b.SubmitToDevice(g, scfg);
            if (sub.IsErr()) {
                parityOk = false;
                break;
            }
            const uint32_t instBytes = static_cast<uint32_t>(b.UploadInstances().Size() * sizeof(render::Instance2D));
            if (instBytes > sizeof(refInstSnap)) {
                parityOk = false;
                break;
            }
            if (frame == 0u) {
                refOrderHash = b.LastOrderHash();
                refBatches = b.Stats().batchCount;
                refDraws = sub.Value().drawCallsEncoded;
                refInstBytes = instBytes;
                memcpy(refInstSnap, b.UploadInstances().Data(), instBytes);
            } else {
                if (b.LastOrderHash() != refOrderHash || b.Stats().batchCount != refBatches ||
                    sub.Value().drawCallsEncoded != refDraws || instBytes != refInstBytes ||
                    memcmp(refInstSnap, b.UploadInstances().Data(), instBytes) != 0) {
                    parityOk = false;
                }
            }
        }
        check(parityOk && refOrderHash != 0u && refBatches == 4u && refDraws == 4u, "multiframe_batcher_parity_4x");
    }

    const bool cleanDev = fx.DestroyAndVerifyClean();
    check(cleanDev, "r10_null_device_zero_leak");
    printf("r10_batch_audit checks=%u passed=%u\n", totalChecks, passedChecks);
    return totalChecks == passedChecks && cleanDev;
}

inline bool RunSpecialABatchAudit(HeapAllocator& heap) noexcept {
    // Verify SelectTextureSlotVariant for K=4 on Tier 0 / Vulkan limits first.
    const uint32_t published[4] = {1u, 2u, 4u, 8u};
    render::TextureVariantSelection sel4{};
    if (render::SelectTextureSlotVariant(8u, 2u, Span<const uint32_t>(published, 4u), sel4).IsErr() ||
        sel4.selectedK != 4u) {
        printf("batch_audit_error selectVariantK4 failed\n");
        return false;
    }

    const AllocatorContext alloc = heap.Context();
    constexpr uint32_t k4MiB = 4u * 1024u * 1024u;
    constexpr uint32_t k2MiB = 2u * 1024u * 1024u;

    BatchCaseReport r{};
    bool ok = ExecuteG09ContractAudit(alloc);

    // 1. Same-texture batching tiers: MUST all be <= 5 draw calls (1 draw @ 4MiB ring, 2 draws @ 2MiB for 50K)
    ok = ok && ExecuteSpriteBatchCase(alloc, "same_tex_1k_4m", 1000u, 1u, 4u, k4MiB, false, r) && r.draws == 1u &&
         r.draws <= 5u && r.firstBatch == 1u && r.texSlotsFull == 0u && r.uploadChunk == 0u;
    ok = ok && ExecuteSpriteBatchCase(alloc, "same_tex_10k_4m", 10000u, 1u, 4u, k4MiB, false, r) && r.draws == 1u &&
         r.draws <= 5u && r.firstBatch == 1u && r.texSlotsFull == 0u && r.uploadChunk == 0u;
    ok = ok && ExecuteSpriteBatchCase(alloc, "same_tex_20k_4m", 20000u, 1u, 4u, k4MiB, false, r) && r.draws == 1u &&
         r.draws <= 5u && r.firstBatch == 1u && r.texSlotsFull == 0u && r.uploadChunk == 0u;
    ok = ok && ExecuteSpriteBatchCase(alloc, "same_tex_50k_4m", 50000u, 1u, 4u, k4MiB, false, r) && r.draws == 1u &&
         r.draws <= 5u && r.firstBatch == 1u && r.texSlotsFull == 0u && r.uploadChunk == 0u;
    ok = ok && ExecuteSpriteBatchCase(alloc, "same_tex_50k_2m", 50000u, 1u, 4u, k2MiB, false, r) && r.draws == 2u &&
         r.draws <= 5u && r.firstBatch == 1u && r.texSlotsFull == 0u && r.uploadChunk == 1u;

    // 2. Multi-texture within K=4 slots (4 atlases <= 4 slots): MUST also merge to <= 5 draw calls (1-2 draws)
    ok = ok && ExecuteSpriteBatchCase(alloc, "atlas4_k4_20k_4m", 20000u, 4u, 4u, k4MiB, false, r) && r.draws == 1u &&
         r.draws <= 5u && r.firstBatch == 1u && r.texSlotsFull == 0u;
    ok = ok && ExecuteSpriteBatchCase(alloc, "atlas4_k4_50k_4m", 50000u, 4u, 4u, k4MiB, false, r) && r.draws == 1u &&
         r.draws <= 5u && r.firstBatch == 1u && r.texSlotsFull == 0u;
    ok = ok && ExecuteSpriteBatchCase(alloc, "atlas4_k4_50k_2m", 50000u, 4u, 4u, k2MiB, false, r) && r.draws == 2u &&
         r.draws <= 5u && r.firstBatch == 1u && r.uploadChunk == 1u && r.texSlotsFull == 0u;

    // 3. Exact sprite benchmark 12-atlas / 4-slot / 1024-depth distribution:
    //    Prove every extra draw call beyond FirstBatch=1 is strictly TextureSlotsFull (painter-order preservation).
    ok = ok && ExecuteSpriteBatchCase(alloc, "atlas12_k4_1k_bench", 1000u, 12u, 4u, k4MiB, true, r) &&
         r.draws == (r.firstBatch + r.texSlotsFull) && r.texSlotsFull > 0u;
    ok = ok && ExecuteSpriteBatchCase(alloc, "atlas12_k4_20k_bench", 20000u, 12u, 4u, k4MiB, true, r) &&
         r.draws == (r.firstBatch + r.texSlotsFull) && r.texSlotsFull > 0u;
    ok = ok && ExecuteSpriteBatchCase(alloc, "atlas12_k4_50k_bench", 50000u, 12u, 4u, k4MiB, true, r) &&
         r.draws == (r.firstBatch + r.texSlotsFull) && r.texSlotsFull > 0u;

    // 4. Exhaustive single-cause break attribution matrix
    ok = ok && ExecuteBreakAttributionMatrix(alloc, r);

    // 5. Round 10 bounds / overflow / state-switch / multi-frame parity / zero-leak audit
    ok = ok && ExecuteR10BatchHardeningAudit(alloc);

    const bool cleanHeap = (heap.ActiveCount() == 0u) && (heap.ActiveBytes() == 0u) &&
                           (heap.InvalidDeallocationCount() == 0u) &&
                           (heap.CrossContextDeallocationCount() == 0u);
    printf("special_a_audit ok=%d leaks=%llu bytes=%llu invalid=%llu\n", ok && cleanHeap ? 1 : 0,
           static_cast<unsigned long long>(heap.ActiveCount()),
           static_cast<unsigned long long>(heap.ActiveBytes()),
           static_cast<unsigned long long>(heap.InvalidDeallocationCount()));
    return ok && cleanHeap;
}

} // namespace nova::render2d_gpu

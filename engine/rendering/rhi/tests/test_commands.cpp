#include <utility>

#include "hash/hash.hpp"
#include "test_harness.hpp"

namespace nova::rhi::test {

namespace {

[[nodiscard]] Result<Unique<NullDevice>> MakeDevice(AllocatorContext allocator) {
    DeviceDesc desc;
    desc.uploadRingBytes = 4096;
    return NullDevice::Create(allocator, desc);
}

struct ColorPipeline {
    TextureHandle texture{};
    TextureViewHandle view{};
    ShaderModuleHandle vs{};
    ShaderModuleHandle fs{};
    PipelineLayoutHandle layout{};
    RenderPipelineHandle pipeline{};
};

[[nodiscard]] bool CreateColorPipeline(NullDevice& device, ColorPipeline& out, u32 size = 64,
                                       bool withVertex = false) {
    TextureDesc textureDesc = ColorTextureDesc(size, size, Format::RGBA8Unorm);
    const Result<TextureHandle> texture = device.CreateTexture(textureDesc);
    if (texture.IsErr()) {
        return false;
    }
    TextureViewDesc viewDesc;
    const Result<TextureViewHandle> view = device.CreateTextureView(texture.Value(), viewDesc);
    if (view.IsErr()) {
        return false;
    }
    const Result<ShaderModuleHandle> vs = device.CreateShaderModule(ShaderDesc(ShaderStage::Vertex));
    const Result<ShaderModuleHandle> fs = device.CreateShaderModule(ShaderDesc(ShaderStage::Fragment));
    if (vs.IsErr() || fs.IsErr()) {
        return false;
    }
    PipelineLayoutDesc layoutDesc;
    layoutDesc.layouts = Span<const BindGroupLayoutHandle>();
    const Result<PipelineLayoutHandle> layout = device.CreatePipelineLayout(layoutDesc);
    if (layout.IsErr()) {
        return false;
    }
    RenderPipelineDesc pipelineDesc;
    pipelineDesc.layout = layout.Value();
    pipelineDesc.vertexShader = vs.Value();
    pipelineDesc.fragmentShader = fs.Value();
    VertexBufferLayout vertexBuffer;
    vertexBuffer.slot = 0;
    vertexBuffer.stride = 16;
    VertexAttribute vertexAttribute;
    vertexAttribute.location = 0;
    vertexAttribute.bufferSlot = 0;
    vertexAttribute.format = VertexFormat::Float32x4;
    vertexAttribute.offset = 0;
    if (withVertex) {
        pipelineDesc.vertexLayout.buffers = Span<const VertexBufferLayout>(&vertexBuffer, 1);
        pipelineDesc.vertexLayout.attributes = Span<const VertexAttribute>(&vertexAttribute, 1);
    }
    ColorTargetState color;
    color.format = Format::RGBA8Unorm;
    pipelineDesc.colorTargets = Span<const ColorTargetState>(&color, 1);
    const Result<RenderPipelineHandle> pipeline = device.CreateRenderPipeline(pipelineDesc);
    if (pipeline.IsErr()) {
        return false;
    }
    out.texture = texture.Value();
    out.view = view.Value();
    out.vs = vs.Value();
    out.fs = fs.Value();
    out.layout = layout.Value();
    out.pipeline = pipeline.Value();
    return true;
}

[[nodiscard]] Result<CommandEncoder> MakeEncoder(NullDevice& device, AllocatorContext allocator, size_t arenaBytes = 8192) {
    CommandEncoder encoder;
    CommandEncoderDescriptor desc;
    desc.arenaCapacityBytes = arenaBytes;
    const Result<void> initialized = encoder.Initialize(device, allocator, desc);
    if (initialized.IsErr()) {
        return Result<CommandEncoder>::Failure(initialized.GetError());
    }
    return Result<CommandEncoder>::Success(std::move(encoder));
}

void CmdMetadataGrowthFailure(TestContext& context) {
    TestAllocator allocator;
    {
        auto created = MakeDevice(allocator.Context());
        NOVA_CHECK(context, created.IsOk());
        if (created.IsErr()) {
            return;
        }
        NullDevice& device = *created.Value();
        ColorPipeline setup;
        NOVA_CHECK(context, CreateColorPipeline(device, setup));
        auto result = MakeEncoder(device, allocator.Context(), 16384);
        NOVA_CHECK(context, result.IsOk());
        if (result.IsErr()) {
            return;
        }
        CommandEncoder& encoder = result.Value();
        RenderPassColorAttachment attachment;
        attachment.view = setup.view;
        RenderPassDesc pass;
        pass.colorAttachments = Span<const RenderPassColorAttachment>(&attachment, 1);
        NOVA_CHECK(context, encoder.BeginRenderPass(pass).IsOk());
        // One attachment and 127 pipeline bindings fill the initial reference table.
        for (u32 i = 0; i < 127; ++i) {
            NOVA_CHECK(context, encoder.SetPipeline(setup.pipeline).IsOk());
        }
        const size_t before = encoder.EncodedBytes().Size();
        allocator.FailOnAttempt(allocator.Attempts() + 1);
        const Result<void> rejected = encoder.SetPipeline(setup.pipeline);
        allocator.AllowAll();
        NOVA_CHECK(context, allocator.Failures() == 1);
        NOVA_CHECK(context, rejected.Code() == ErrorCode::OutOfMemory && rejected.GetError().position == 129);
        NOVA_CHECK(context, encoder.CommandCount() == 128 && encoder.EncodedBytes().Size() == before);
        NOVA_CHECK(context, encoder.InRenderPass() && encoder.CurrentPipeline() == setup.pipeline);
        NOVA_CHECK(context, encoder.SetPipeline(setup.pipeline).IsOk());
        NOVA_CHECK(context, encoder.EndRenderPass().IsOk());
        auto sealed = encoder.Finish();
        NOVA_CHECK(context, sealed.IsOk() && sealed.Value().CommandCount() == 130 &&
                                    sealed.Value().ReferencedHandles().Size() == 129);

        BufferDesc desc;
        desc.usage = BufferUsage::CopySrc | BufferUsage::CopyDst;
        desc.size = 16;
        auto src = device.CreateBuffer(desc);
        auto dst = device.CreateBuffer(desc);
        NOVA_CHECK(context, src.IsOk() && dst.IsOk());
        if (src.IsErr() || dst.IsErr()) {
            return;
        }
        // Reject each of the two table growths, including failure after the first succeeded.
        for (u32 attempt = 1; attempt <= 2; ++attempt) {
            auto copyResult = MakeEncoder(device, allocator.Context());
            NOVA_CHECK(context, copyResult.IsOk());
            if (copyResult.IsErr()) {
                return;
            }
            CommandEncoder& copyEncoder = copyResult.Value();
            auto copy = [&]() { return copyEncoder.CopyBufferToBuffer(src.Value(), 0, dst.Value(), 0, 8); };
            for (u32 i = 0; i < 64; ++i) {
                NOVA_CHECK(context, copy().IsOk());
            }
            const size_t bytes = copyEncoder.EncodedBytes().Size();
            allocator.FailOnAttempt(allocator.Attempts() + attempt);
            const Result<void> failed = copy();
            allocator.AllowAll();
            NOVA_CHECK(context, failed.Code() == ErrorCode::OutOfMemory && failed.GetError().position == 65);
            NOVA_CHECK(context, copyEncoder.CommandCount() == 64 && copyEncoder.EncodedBytes().Size() == bytes &&
                                        copyEncoder.UsageCount() == 128);
            NOVA_CHECK(context, copy().IsOk());
            auto buffer = copyEncoder.Finish();
            NOVA_CHECK(context, buffer.IsOk() && buffer.Value().CommandCount() == 65 &&
                                        buffer.Value().ReferencedHandles().Size() == 130 &&
                                        buffer.Value().UsageSummary().Size() == 130);
        }
    }
    NOVA_CHECK(context, allocator.ActiveBlocks() == 0);
}

void Cmd01LinearCommandStream(TestContext& context) {
    TestAllocator allocator;
    CommandStream stream;
    NOVA_CHECK(context, stream.Initialize(allocator.Context(), 256).IsOk());
    CommandSetPipelinePayload p1;
    p1.pipeline = RenderPipelineHandle(0x1122334455667788ULL);
    CommandDrawPayload p2;
    p2.vertexCount = 7;
    p2.instanceCount = 2;
    p2.firstVertex = 3;
    p2.firstInstance = 4;
    CommandSetViewportPayload p3;
    p3.viewport = ViewportRect{1.0f, 2.0f, 32.0f, 16.0f, 0.0f, 1.0f};
    CommandSetScissorPayload p4;
    p4.scissor = Rect2D{2, 3, 4, 5};
    const Result<size_t> a1 = stream.Append(CommandOp::SetPipeline, &p1, sizeof(p1));
    const Result<size_t> a2 = stream.Append(CommandOp::Draw, &p2, sizeof(p2));
    const Result<size_t> a3 = stream.Append(CommandOp::SetViewport, &p3, sizeof(p3));
    const Result<size_t> a4 = stream.Append(CommandOp::SetScissor, &p4, sizeof(p4));
    NOVA_CHECK(context, a1.IsOk() && a1.Value() == 0);
    NOVA_CHECK(context, a2.IsOk() && a2.Value() == 64);
    NOVA_CHECK(context, a3.IsOk() && a3.Value() == 128);
    NOVA_CHECK(context, a4.IsOk() && a4.Value() == 192);
    NOVA_CHECK(context, stream.UsedBytes() == 256 && stream.CommandCount() == 4);
    const Result<size_t> overflow = stream.Append(CommandOp::Draw, &p2, sizeof(p2));
    NOVA_CHECK(context, overflow.IsErr() && overflow.Code() == ErrorCode::OutOfCapacity);
    NOVA_CHECK(context, stream.UsedBytes() == 256 && stream.CommandCount() == 4 &&
                               stream.FailureCount() == 1);
    CommandStreamReader reader(stream.Bytes());
    CommandRecordView view;
    NOVA_CHECK(context, reader.Next(view));
    NOVA_CHECK(context, view.op == CommandOp::SetPipeline && view.commandIndex == 0 &&
                               view.byteOffset == 0 && view.TryAs<CommandSetPipelinePayload>() != nullptr &&
                               view.TryAs<CommandSetPipelinePayload>()->pipeline.value == p1.pipeline.value);
    NOVA_CHECK(context, reader.Next(view) && view.op == CommandOp::Draw && view.commandIndex == 1 &&
                               view.TryAs<CommandDrawPayload>() != nullptr &&
                               view.TryAs<CommandDrawPayload>()->vertexCount == 7 &&
                               view.TryAs<CommandDrawPayload>()->firstInstance == 4);
    NOVA_CHECK(context, reader.Next(view) && view.op == CommandOp::SetViewport &&
                               view.TryAs<CommandSetViewportPayload>() != nullptr &&
                               view.TryAs<CommandSetViewportPayload>()->viewport.width == 32.0f);
    NOVA_CHECK(context, reader.Next(view) && view.op == CommandOp::SetScissor &&
                               view.TryAs<CommandSetScissorPayload>() != nullptr &&
                               view.TryAs<CommandSetScissorPayload>()->scissor.width == 4);
    NOVA_CHECK(context, !reader.Next(view));
    NOVA_CHECK(context, StringView(CommandOpName(CommandOp::DrawIndexed)) == StringView("DrawIndexed"));

    stream.Reset();
    NOVA_CHECK(context, stream.UsedBytes() == 0 && stream.CommandCount() == 0);
    NOVA_CHECK(context, stream.Append(CommandOp::Draw, &p2, sizeof(p2)).IsOk() &&
                               stream.CommandCount() == 1);
    CommandStream truncated;
    NOVA_CHECK(context, truncated.Initialize(allocator.Context(), 64).IsOk());
    CommandBeginRenderPassPayload large{};
    const Result<size_t> tooBig = truncated.Append(CommandOp::BeginRenderPass, &large, sizeof(large));
    NOVA_CHECK(context, tooBig.IsErr() && tooBig.Code() == ErrorCode::OutOfCapacity);
    NOVA_CHECK(context, truncated.UsedBytes() == 0 && truncated.CommandCount() == 0);
    const u8 dummy[8] = {};
    CommandStreamReader smallReader(Span<const u8>(dummy, 8));
    NOVA_CHECK(context, !smallReader.Next(view));
}

void Cmd02RenderPassBoundaries(TestContext& context) {
    TestAllocator allocator;
    {
        auto created = MakeDevice(allocator.Context());
        NOVA_CHECK(context, created.IsOk());
        if (created.IsErr()) {
            return;
        }
        Unique<NullDevice> device = std::move(created.Value());
        ColorPipeline setup;
        NOVA_CHECK(context, CreateColorPipeline(*device, setup, 64, false));
        auto encoderResult = MakeEncoder(*device, allocator.Context());
        NOVA_CHECK(context, encoderResult.IsOk());
        if (encoderResult.IsErr()) {
            return;
        }
        CommandEncoder encoder = std::move(encoderResult.Value());
        NOVA_CHECK(context, !encoder.InRenderPass() && encoder.PassCount() == 0);
        NOVA_CHECK(context, encoder.EndRenderPass().IsErr());
        NOVA_CHECK(context, encoder.SetPipeline(setup.pipeline).IsErr());
        NOVA_CHECK(context, encoder.SetViewport(ViewportRect{0, 0, 64, 64, 0, 1}).IsErr());
        NOVA_CHECK(context, encoder.Draw(3).IsErr());
        NOVA_CHECK(context, encoder.CommandCount() == 0);
        RenderPassDesc emptyPass;
        emptyPass.colorAttachments = Span<const RenderPassColorAttachment>();
        NOVA_CHECK(context, encoder.BeginRenderPass(emptyPass).IsErr());
        RenderPassColorAttachment attachment;
        attachment.view = setup.view;
        attachment.loadOp = LoadOp::Clear;
        attachment.storeOp = StoreOp::Store;
        attachment.clearValue = ColorF{0.1f, 0.2f, 0.3f, 1.0f};
        RenderPassDesc pass;
        pass.colorAttachments = Span<const RenderPassColorAttachment>(&attachment, 1);
        NOVA_CHECK(context, encoder.BeginRenderPass(pass).IsOk());
        NOVA_CHECK(context, encoder.InRenderPass() && encoder.PassIndex() == 1 && encoder.PassCount() == 1);
        NOVA_CHECK(context, encoder.BeginRenderPass(pass).Code() == ErrorCode::InvalidState);
        NOVA_CHECK(context, encoder.SetPipeline(setup.pipeline).IsOk());
        NOVA_CHECK(context, encoder.HasPipeline() && encoder.CurrentPipeline() == setup.pipeline);
        NOVA_CHECK(context, encoder.EndRenderPass().IsOk());
        NOVA_CHECK(context, !encoder.InRenderPass());
        NOVA_CHECK(context, encoder.EndRenderPass().IsErr());
        NOVA_CHECK(context, encoder.BeginRenderPass(pass).IsOk() && encoder.PassIndex() == 2);
        NOVA_CHECK(context, encoder.EndRenderPass().IsOk() && encoder.PassCount() == 2);
        Result<CommandBuffer> finished = encoder.Finish();
        NOVA_CHECK(context, finished.IsOk());
        if (finished.IsOk()) {
            CommandStreamReader reader = finished.Value().Reader();
            CommandRecordView view;
            NOVA_CHECK(context, reader.Next(view) && view.op == CommandOp::BeginRenderPass);
            NOVA_CHECK(context, reader.Next(view) && view.op == CommandOp::SetPipeline);
            NOVA_CHECK(context, reader.Next(view) && view.op == CommandOp::EndRenderPass);
            NOVA_CHECK(context, reader.Next(view) && view.op == CommandOp::BeginRenderPass);
            NOVA_CHECK(context, reader.Next(view) && view.op == CommandOp::EndRenderPass);
            NOVA_CHECK(context, !reader.Next(view));
        }
        // Invalid attachment combinations.
        CommandEncoder encoder2 = std::move(MakeEncoder(*device, allocator.Context()).Value());
        attachment.view = TextureViewHandle();
        NOVA_CHECK(context, encoder2.BeginRenderPass(pass).IsErr());
        attachment.view = setup.view;
        RenderPassColorAttachment two[2] = {attachment, attachment};
        RenderPassDesc mismatched;
        mismatched.colorAttachments = Span<const RenderPassColorAttachment>(two, 2);
        NOVA_CHECK(context, encoder2.BeginRenderPass(mismatched).IsErr());
        // Distinct attachments bypass overlap validation. The first extent
        // must still constrain all subsequent color and depth attachments.
        const auto small = device->CreateTexture(ColorTextureDesc(32, 32, Format::RGBA8Unorm));
        NOVA_CHECK(context, small.IsOk());
        if (small.IsOk()) {
            const auto smallView = device->CreateTextureView(small.Value(), TextureViewDesc{});
            NOVA_CHECK(context, smallView.IsOk());
            if (smallView.IsOk()) {
                two[1].view = smallView.Value();
                NOVA_CHECK(context, encoder2.BeginRenderPass(mismatched).Code() == ErrorCode::InvalidArgument);
                NOVA_CHECK(context, !encoder2.InRenderPass() && encoder2.CommandCount() == 0);
                NOVA_CHECK(context, device->DestroyTextureView(smallView.Value()).IsOk());
            }
            NOVA_CHECK(context, device->DestroyTexture(small.Value()).IsOk());
        }
        TextureDesc depthDesc = ColorTextureDesc(64, 64, Format::D32Float,
                                                 TextureUsage::DepthStencilAttachment | TextureUsage::Sampled);
        const Result<TextureHandle> depthTexture = device->CreateTexture(depthDesc);
        NOVA_CHECK(context, depthTexture.IsOk());
        if (depthTexture.IsOk()) {
            TextureViewDesc depthViewDesc;
            depthViewDesc.range.aspect = TextureAspect::Depth;
            const Result<TextureViewHandle> depthView =
                    device->CreateTextureView(depthTexture.Value(), depthViewDesc);
            NOVA_CHECK(context, depthView.IsOk());
            if (depthView.IsOk()) {
                RenderPassDepthStencilAttachment depthAttachment;
                depthAttachment.view = depthView.Value();
                RenderPassDesc depthPass = pass;
                depthPass.depthStencil = &depthAttachment;
                NOVA_CHECK(context, encoder2.BeginRenderPass(depthPass).IsOk());
                NOVA_CHECK(context, encoder2.EndRenderPass().IsOk());
                RenderPassDepthStencilAttachment colorAsDepth = depthAttachment;
                colorAsDepth.view = setup.view;
                RenderPassDesc badDepth = pass;
                badDepth.depthStencil = &colorAsDepth;
                NOVA_CHECK(context, encoder2.BeginRenderPass(badDepth).IsErr());
                NOVA_CHECK(context, device->DestroyTextureView(depthView.Value()).IsOk());
            }
            NOVA_CHECK(context, device->DestroyTexture(depthTexture.Value()).IsOk());
        }
        NOVA_CHECK(context, encoder2.BeginRenderPass(pass).IsOk() &&
                                   encoder2.EndRenderPass().IsOk());
    }
    NOVA_CHECK(context, allocator.ActiveBlocks() == 0);
}

void Cmd03ClearAndCopyTracking(TestContext& context) {
    TestAllocator allocator;
    {
        auto created = MakeDevice(allocator.Context());
        NOVA_CHECK(context, created.IsOk());
        if (created.IsErr()) {
            return;
        }
        Unique<NullDevice> device = std::move(created.Value());
        ColorPipeline setup;
        NOVA_CHECK(context, CreateColorPipeline(*device, setup, 16, false));
        BufferDesc copyDesc;
        copyDesc.usage = BufferUsage::CopySrc | BufferUsage::CopyDst;
        copyDesc.size = 64;
        const Result<BufferHandle> source = device->CreateBuffer(copyDesc);
        const Result<BufferHandle> destination = device->CreateBuffer(copyDesc);
        NOVA_CHECK(context, source.IsOk() && destination.IsOk());
        if (source.IsErr() || destination.IsErr()) {
            return;
        }
        CommandEncoder encoder = std::move(MakeEncoder(*device, allocator.Context()).Value());
        RenderPassColorAttachment color;
        color.view = setup.view;
        color.loadOp = LoadOp::Clear;
        color.storeOp = StoreOp::Store;
        color.clearValue = ColorF{0.25f, 0.5f, 0.75f, 1.0f};
        RenderPassDesc pass;
        pass.colorAttachments = Span<const RenderPassColorAttachment>(&color, 1);
        NOVA_CHECK(context, encoder.BeginRenderPass(pass).IsOk());
        NOVA_CHECK(context, encoder.UsageCount() == 1);
        const CommandUsageRecord clearUsage = encoder.UsageSummary()[0];
        NOVA_CHECK(context, clearUsage.kind == ResourceKind::Texture &&
                                   clearUsage.handle == setup.texture.value && !clearUsage.reads &&
                                   clearUsage.writes);
        NOVA_CHECK(context, encoder.EndRenderPass().IsOk());
        Result<CommandBuffer> clearBuffer = encoder.Finish();
        NOVA_CHECK(context, clearBuffer.IsOk());
        if (clearBuffer.IsOk()) {
            CommandStreamReader reader = clearBuffer.Value().Reader();
            CommandRecordView view;
            NOVA_CHECK(context, reader.Next(view) && view.op == CommandOp::BeginRenderPass);
            const CommandBeginRenderPassPayload* payload = view.TryAs<CommandBeginRenderPassPayload>();
            NOVA_CHECK(context, payload != nullptr && payload->colorCount == 1 &&
                                       payload->colorAttachments[0].loadOp == LoadOp::Clear &&
                                       payload->colorAttachments[0].storeOp == StoreOp::Store &&
                                       payload->colorAttachments[0].clearValue.r == 0.25f &&
                                       payload->colorAttachments[0].clearValue.g == 0.5f &&
                                       payload->colorAttachments[0].clearValue.b == 0.75f);
            const Result<SubmissionToken> submitted = device->Submit(clearBuffer.Value());
            NOVA_CHECK(context, submitted.IsOk());
            NOVA_CHECK(context, device->Stats().renderPasses == 1 &&
                                       device->Stats().commandsEncoded == 2);
        }

        CommandEncoder copyEncoder = std::move(MakeEncoder(*device, allocator.Context()).Value());
        NOVA_CHECK(context, copyEncoder.CopyBufferToBuffer(source.Value(), 0, destination.Value(), 0, 64).IsOk());
        NOVA_CHECK(context, copyEncoder.UsageCount() == 2);
        const Span<const CommandUsageRecord> copyUsage = copyEncoder.UsageSummary();
        NOVA_CHECK(context, copyUsage[0].kind == ResourceKind::Buffer &&
                                   copyUsage[0].handle == source.Value().value && copyUsage[0].reads &&
                                   !copyUsage[0].writes && copyUsage[0].offset == 0 &&
                                   copyUsage[0].sizeBytes == 64);
        NOVA_CHECK(context, copyUsage[1].kind == ResourceKind::Buffer &&
                                   copyUsage[1].handle == destination.Value().value && copyUsage[1].writes &&
                                   !copyUsage[1].reads && copyUsage[1].offset == 0 &&
                                   copyUsage[1].sizeBytes == 64);
        const u32 commandsBeforeFailure = copyEncoder.CommandCount();
        const size_t usageBeforeFailure = copyEncoder.UsageCount();
        NOVA_CHECK(context, copyEncoder.CopyBufferToBuffer(source.Value(), 60, destination.Value(), 0, 8).IsErr());
        NOVA_CHECK(context, copyEncoder.CopyBufferToBuffer(source.Value(), 0, destination.Value(), 0, 0).IsErr());
        BufferDesc vertexOnlyDesc;
        vertexOnlyDesc.usage = BufferUsage::Vertex;
        vertexOnlyDesc.size = 32;
        const Result<BufferHandle> vertexOnly = device->CreateBuffer(vertexOnlyDesc);
        NOVA_CHECK(context, vertexOnly.IsOk());
        if (vertexOnly.IsOk()) {
            NOVA_CHECK(context, copyEncoder.CopyBufferToBuffer(vertexOnly.Value(), 0, destination.Value(), 0, 4).IsErr());
        }
        NOVA_CHECK(context, copyEncoder.CommandCount() == commandsBeforeFailure &&
                                   copyEncoder.UsageCount() == usageBeforeFailure);
        Result<CommandBuffer> copyBuffer = copyEncoder.Finish();
        NOVA_CHECK(context, copyBuffer.IsOk());
        if (copyBuffer.IsOk()) {
            CommandStreamReader reader = copyBuffer.Value().Reader();
            CommandRecordView view;
            NOVA_CHECK(context, reader.Next(view) && view.op == CommandOp::CopyBufferToBuffer);
            const CommandCopyBufferToBufferPayload* payload = view.TryAs<CommandCopyBufferToBufferPayload>();
            NOVA_CHECK(context, payload != nullptr && payload->source == source.Value() &&
                                       payload->destination == destination.Value() && payload->size == 64);
            NOVA_CHECK(context, copyBuffer.Value().UsageSummary().Size() == 2 &&
                                       copyBuffer.Value().ReferencedHandles().Size() == 2);
            NOVA_CHECK(context, device->Submit(copyBuffer.Value()).IsOk());
            NOVA_CHECK(context, device->Stats().copyCalls == 1);
        }
        // Copy inside a render pass is rejected without advancing the stream.
        CommandEncoder inPassEncoder = std::move(MakeEncoder(*device, allocator.Context()).Value());
        NOVA_CHECK(context, inPassEncoder.BeginRenderPass(pass).IsOk());
        const u32 beforeInPassCopy = inPassEncoder.CommandCount();
        NOVA_CHECK(context, inPassEncoder.CopyBufferToBuffer(source.Value(), 0, destination.Value(), 0, 4).Code() ==
                                   ErrorCode::InvalidState);
        NOVA_CHECK(context, inPassEncoder.CopyBufferToTexture(BufferTextureCopy{}).Code() ==
                                   ErrorCode::InvalidState);
        NOVA_CHECK(context, inPassEncoder.CommandCount() == beforeInPassCopy);
        NOVA_CHECK(context, inPassEncoder.EndRenderPass().IsOk());

        // CopyBufferToTexture: exact last byte boundary, row layout and tracking.
        TextureDesc targetDesc = ColorTextureDesc(8, 8, Format::RGBA8Unorm,
                                                  TextureUsage::CopyDst | TextureUsage::Sampled);
        const Result<TextureHandle> targetTexture = device->CreateTexture(targetDesc);
        NOVA_CHECK(context, targetTexture.IsOk());
        if (targetTexture.IsErr()) {
            return;
        }
        BufferDesc exactDesc;
        exactDesc.usage = BufferUsage::CopySrc;
        exactDesc.size = 64;
        BufferDesc shortDesc = exactDesc;
        shortDesc.size = 60;
        const Result<BufferHandle> exactBuffer = device->CreateBuffer(exactDesc);
        const Result<BufferHandle> shortBuffer = device->CreateBuffer(shortDesc);
        NOVA_CHECK(context, exactBuffer.IsOk() && shortBuffer.IsOk());
        if (exactBuffer.IsErr() || shortBuffer.IsErr()) {
            return;
        }
        CommandEncoder textureEncoder = std::move(MakeEncoder(*device, allocator.Context()).Value());
        BufferTextureCopy copy;
        copy.buffer = exactBuffer.Value();
        copy.bufferOffset = 0;
        copy.bytesPerRow = 16;
        copy.rowsPerImage = 0;
        copy.texture = targetTexture.Value();
        copy.mipLevel = 0;
        copy.arrayLayer = 0;
        copy.origin = Origin3D{0, 0, 0};
        copy.extent = Extent3D{4, 4, 1};
        NOVA_CHECK(context, textureEncoder.CopyBufferToTexture(copy).IsOk());
        NOVA_CHECK(context, textureEncoder.UsageCount() == 2);
        const Span<const CommandUsageRecord> textureUsage = textureEncoder.UsageSummary();
        NOVA_CHECK(context, textureUsage[0].kind == ResourceKind::Buffer && textureUsage[0].reads &&
                                   textureUsage[0].sizeBytes == 64);
        NOVA_CHECK(context, textureUsage[1].kind == ResourceKind::Texture && textureUsage[1].writes &&
                                   textureUsage[1].handle == targetTexture.Value().value);
        const u32 commandsAfterValidCopy = textureEncoder.CommandCount();
        BufferTextureCopy bad = copy;
        bad.buffer = shortBuffer.Value();
        NOVA_CHECK(context, textureEncoder.CopyBufferToTexture(bad).IsErr());
        bad = copy;
        bad.bytesPerRow = 8;
        NOVA_CHECK(context, textureEncoder.CopyBufferToTexture(bad).IsErr());
        bad = copy;
        bad.bytesPerRow = 0;
        NOVA_CHECK(context, textureEncoder.CopyBufferToTexture(bad).IsErr());
        bad = copy;
        bad.origin.x = 5;
        NOVA_CHECK(context, textureEncoder.CopyBufferToTexture(bad).IsErr());
        bad = copy;
        bad.mipLevel = 1;
        NOVA_CHECK(context, textureEncoder.CopyBufferToTexture(bad).IsErr());
        bad = copy;
        bad.arrayLayer = 1;
        NOVA_CHECK(context, textureEncoder.CopyBufferToTexture(bad).IsErr());
        if (vertexOnly.IsOk()) {
            bad = copy;
            bad.buffer = vertexOnly.Value();
            NOVA_CHECK(context, textureEncoder.CopyBufferToTexture(bad).IsErr());
        }
        TextureDesc sampledOnlyDesc = ColorTextureDesc(8, 8, Format::RGBA8Unorm, TextureUsage::Sampled);
        const Result<TextureHandle> sampledOnly = device->CreateTexture(sampledOnlyDesc);
        NOVA_CHECK(context, sampledOnly.IsOk());
        if (sampledOnly.IsOk()) {
            bad = copy;
            bad.texture = sampledOnly.Value();
            NOVA_CHECK(context, textureEncoder.CopyBufferToTexture(bad).IsErr());
        }
        NOVA_CHECK(context, textureEncoder.CommandCount() == commandsAfterValidCopy &&
                                   textureEncoder.UsageCount() == 2);
        Result<CommandBuffer> textureBuffer = textureEncoder.Finish();
        NOVA_CHECK(context, textureBuffer.IsOk());
        if (textureBuffer.IsOk()) {
            CommandStreamReader reader = textureBuffer.Value().Reader();
            CommandRecordView view;
            NOVA_CHECK(context, reader.Next(view) && view.op == CommandOp::CopyBufferToTexture);
            const CommandCopyBufferToTexturePayload* payload = view.TryAs<CommandCopyBufferToTexturePayload>();
            NOVA_CHECK(context, payload != nullptr && payload->bytesPerRow == 16 &&
                                       payload->rowsPerImage == 4 && payload->extent.width == 4 &&
                                       payload->extent.height == 4 && payload->texture == targetTexture.Value());
            NOVA_CHECK(context, device->Submit(textureBuffer.Value()).IsOk());
            NOVA_CHECK(context, device->Stats().copyCalls == 2);
        }
        // Compressed copy requires block alignment and block rows.
        TextureDesc bcDesc = ColorTextureDesc(8, 8, Format::BC1RGBAUnorm, TextureUsage::CopyDst);
        const Result<TextureHandle> bcTexture = device->CreateTexture(bcDesc);
        NOVA_CHECK(context, bcTexture.IsOk());
        BufferDesc bcBufferDesc;
        bcBufferDesc.usage = BufferUsage::CopySrc;
        bcBufferDesc.size = 32;
        const Result<BufferHandle> bcBuffer = device->CreateBuffer(bcBufferDesc);
        NOVA_CHECK(context, bcBuffer.IsOk());
        if (bcTexture.IsOk() && bcBuffer.IsOk()) {
            CommandEncoder bcEncoder = std::move(MakeEncoder(*device, allocator.Context()).Value());
            BufferTextureCopy bcCopy;
            bcCopy.buffer = bcBuffer.Value();
            bcCopy.bytesPerRow = 8;
            bcCopy.texture = bcTexture.Value();
            bcCopy.extent = Extent3D{4, 4, 1};
            NOVA_CHECK(context, bcEncoder.CopyBufferToTexture(bcCopy).IsOk());
            bcCopy.origin.x = 1;
            NOVA_CHECK(context, bcEncoder.CopyBufferToTexture(bcCopy).IsErr() &&
                                       bcEncoder.CopyBufferToTexture(bcCopy).Code() == ErrorCode::InvalidAlignment);
            bcCopy.origin.x = 0;
            bcCopy.extent.width = 5;
            NOVA_CHECK(context, bcEncoder.CopyBufferToTexture(bcCopy).IsErr());
        }
    }
    NOVA_CHECK(context, allocator.ActiveBlocks() == 0);
}

void Cmd04DrawAndIndexBounds(TestContext& context) {
    TestAllocator allocator;
    {
        auto created = MakeDevice(allocator.Context());
        NOVA_CHECK(context, created.IsOk());
        if (created.IsErr()) {
            return;
        }
        Unique<NullDevice> device = std::move(created.Value());
        ColorPipeline setup;
        NOVA_CHECK(context, CreateColorPipeline(*device, setup, 64, true));
        BufferDesc vbDesc;
        vbDesc.usage = BufferUsage::Vertex | BufferUsage::CopyDst;
        vbDesc.size = 256;
        BufferDesc ibDesc;
        ibDesc.usage = BufferUsage::Index | BufferUsage::CopyDst;
        ibDesc.size = 128;
        const Result<BufferHandle> vertexBuffer = device->CreateBuffer(vbDesc);
        const Result<BufferHandle> indexBuffer = device->CreateBuffer(ibDesc);
        NOVA_CHECK(context, vertexBuffer.IsOk() && indexBuffer.IsOk());
        if (vertexBuffer.IsErr() || indexBuffer.IsErr()) {
            return;
        }
        RenderPassColorAttachment attachment;
        attachment.view = setup.view;
        attachment.loadOp = LoadOp::Clear;
        attachment.storeOp = StoreOp::Store;
        RenderPassDesc pass;
        pass.colorAttachments = Span<const RenderPassColorAttachment>(&attachment, 1);

        CommandEncoder encoder = std::move(MakeEncoder(*device, allocator.Context()).Value());
        NOVA_CHECK(context, encoder.BeginRenderPass(pass).IsOk());
        NOVA_CHECK(context, encoder.SetPipeline(setup.pipeline).IsOk());
        NOVA_CHECK(context, encoder.SetViewport(ViewportRect{0, 0, 64, 64, 0, 1}).IsOk());
        NOVA_CHECK(context, encoder.SetScissor(Rect2D{0, 0, 64, 64}).IsOk());
        NOVA_CHECK(context, encoder.SetVertexBuffer(0, vertexBuffer.Value(), 0).IsOk());
        NOVA_CHECK(context, encoder.SetIndexBuffer(indexBuffer.Value(), IndexFormat::Uint16, 0).IsOk());
        NOVA_CHECK(context, encoder.Draw(4, 1, 0, 0).IsOk());
        NOVA_CHECK(context, encoder.DrawIndexed(6, 1, 0, 0, 0).IsOk());
        NOVA_CHECK(context, encoder.EndRenderPass().IsOk());
        Result<CommandBuffer> finished = encoder.Finish();
        NOVA_CHECK(context, finished.IsOk());
        if (finished.IsOk()) {
            CommandStreamReader reader = finished.Value().Reader();
            CommandRecordView view;
            u32 index = 0;
            while (reader.Next(view)) {
                if (index == 0) NOVA_CHECK(context, view.op == CommandOp::BeginRenderPass);
                if (index == 1) NOVA_CHECK(context, view.op == CommandOp::SetPipeline);
                if (index == 2) NOVA_CHECK(context, view.op == CommandOp::SetViewport);
                if (index == 3) NOVA_CHECK(context, view.op == CommandOp::SetScissor);
                if (index == 4) NOVA_CHECK(context, view.op == CommandOp::SetVertexBuffer);
                if (index == 5) NOVA_CHECK(context, view.op == CommandOp::SetIndexBuffer);
                if (index == 6) {
                    const CommandDrawPayload* draw = view.TryAs<CommandDrawPayload>();
                    NOVA_CHECK(context, view.op == CommandOp::Draw && draw != nullptr &&
                                               draw->vertexCount == 4 && draw->instanceCount == 1 &&
                                               draw->firstVertex == 0 && draw->firstInstance == 0);
                }
                if (index == 7) {
                    const CommandDrawIndexedPayload* draw = view.TryAs<CommandDrawIndexedPayload>();
                    NOVA_CHECK(context, view.op == CommandOp::DrawIndexed && draw != nullptr &&
                                               draw->indexCount == 6 && draw->instanceCount == 1 &&
                                               draw->firstIndex == 0 && draw->baseVertex == 0 &&
                                               draw->firstInstance == 0);
                }
                if (index == 8) NOVA_CHECK(context, view.op == CommandOp::EndRenderPass);
                ++index;
            }
            NOVA_CHECK(context, index == 9);
            const Span<const CommandUsageRecord> usage = finished.Value().UsageSummary();
            bool sawIndexRead = false;
            bool sawVertexRead = false;
            for (size_t i = 0; i < usage.Size(); ++i) {
                if (usage[i].kind == ResourceKind::Buffer && usage[i].handle == indexBuffer.Value().value &&
                    usage[i].reads && usage[i].offset == 0 && usage[i].sizeBytes == 12) {
                    sawIndexRead = true;
                }
                if (usage[i].kind == ResourceKind::Buffer && usage[i].handle == vertexBuffer.Value().value &&
                    usage[i].reads) {
                    sawVertexRead = true;
                }
            }
            NOVA_CHECK(context, sawIndexRead && sawVertexRead);
            NOVA_CHECK(context, device->Submit(finished.Value()).IsOk());
            NOVA_CHECK(context, device->Stats().drawCalls == 1 &&
                                       device->Stats().drawIndexedCalls == 1);
        }

        // Negative cases: every failure reports position and does not advance the stream.
        CommandEncoder badEncoder = std::move(MakeEncoder(*device, allocator.Context()).Value());
        NOVA_CHECK(context, badEncoder.BeginRenderPass(pass).IsOk());
        const u32 afterBegin = badEncoder.CommandCount();
        const Result<void> drawNoPipeline = badEncoder.Draw(3);
        NOVA_CHECK(context, drawNoPipeline.IsErr() && drawNoPipeline.Code() == ErrorCode::InvalidState &&
                                   drawNoPipeline.GetError().position == afterBegin + 1 &&
                                   badEncoder.CommandCount() == afterBegin);
        NOVA_CHECK(context, badEncoder.SetPipeline(setup.pipeline).IsOk());
        const u32 afterPipeline = badEncoder.CommandCount();
        const Result<void> drawNoVertexBuffer = badEncoder.Draw(3);
        NOVA_CHECK(context, drawNoVertexBuffer.IsErr() && drawNoVertexBuffer.Code() == ErrorCode::InvalidState &&
                                   drawNoVertexBuffer.GetError().position == afterPipeline + 1);
        const Result<void> vertexOffsetOutOfRange = badEncoder.SetVertexBuffer(0, vertexBuffer.Value(), 260);
        NOVA_CHECK(context, vertexOffsetOutOfRange.IsErr() &&
                                   vertexOffsetOutOfRange.Code() == ErrorCode::InvalidArgument &&
                                   vertexOffsetOutOfRange.GetError().position == afterPipeline + 1);
        const Result<void> vertexOffsetMisaligned = badEncoder.SetVertexBuffer(0, vertexBuffer.Value(), 2);
        NOVA_CHECK(context, vertexOffsetMisaligned.IsErr() &&
                                   vertexOffsetMisaligned.Code() == ErrorCode::InvalidAlignment);
        NOVA_CHECK(context, badEncoder.SetVertexBuffer(8, vertexBuffer.Value(), 0).Code() ==
                                   ErrorCode::OutOfCapacity);
        NOVA_CHECK(context, badEncoder.SetVertexBuffer(0, vertexBuffer.Value(), 0).IsOk());
        const u32 afterVertexBuffer = badEncoder.CommandCount();
        const Result<void> badVertexRange = badEncoder.Draw(20, 1, 10, 0);
        NOVA_CHECK(context, badVertexRange.IsErr() &&
                                   badVertexRange.Code() == ErrorCode::InvalidArgument &&
                                   badVertexRange.GetError().position == afterVertexBuffer + 1 &&
                                   badEncoder.CommandCount() == afterVertexBuffer);
        NOVA_CHECK(context, badEncoder.Draw(4, 1, 0, 0).IsOk());
        const u32 afterValidDraw = badEncoder.CommandCount();
        const Result<void> noIndex = badEncoder.DrawIndexed(3);
        NOVA_CHECK(context, noIndex.IsErr() && noIndex.Code() == ErrorCode::InvalidState &&
                                   noIndex.GetError().position == afterValidDraw + 1);
        NOVA_CHECK(context, badEncoder.SetIndexBuffer(indexBuffer.Value(), IndexFormat::Uint16, 1).Code() ==
                                   ErrorCode::InvalidAlignment);
        NOVA_CHECK(context, badEncoder.SetIndexBuffer(indexBuffer.Value(), IndexFormat::Uint16, 130).IsErr());
        NOVA_CHECK(context, badEncoder.SetIndexBuffer(indexBuffer.Value(), static_cast<IndexFormat>(9), 0).IsErr());
        NOVA_CHECK(context, badEncoder.SetIndexBuffer(indexBuffer.Value(), IndexFormat::Uint16, 0).IsOk());
        const u32 afterIndex = badEncoder.CommandCount();
        const Result<void> badIndexCount = badEncoder.DrawIndexed(100);
        NOVA_CHECK(context, badIndexCount.IsErr() &&
                                   badIndexCount.Code() == ErrorCode::InvalidArgument &&
                                   badIndexCount.GetError().position == afterIndex + 1);
        const Result<void> badIndexOffset = badEncoder.DrawIndexed(10, 1, 60);
        NOVA_CHECK(context, badIndexOffset.IsErr() &&
                                   badIndexOffset.Code() == ErrorCode::InvalidArgument);
        NOVA_CHECK(context, badEncoder.DrawIndexed(64).IsOk());
        const u32 afterValidIndexed = badEncoder.CommandCount();
        const Result<void> badScissor = badEncoder.SetScissor(Rect2D{60, 0, 8, 8});
        NOVA_CHECK(context, badScissor.IsErr() && badScissor.Code() == ErrorCode::InvalidArgument &&
                                   badScissor.GetError().position == afterValidIndexed + 1 &&
                                   badEncoder.CommandCount() == afterValidIndexed);
        NOVA_CHECK(context, badEncoder.SetScissor(Rect2D{-1, 0, 8, 8}).IsErr());
        NOVA_CHECK(context, badEncoder.SetScissor(Rect2D{0, 0, 0, 8}).IsErr());
        NOVA_CHECK(context, badEncoder.SetScissor(Rect2D{0, 0, 64, 64}).IsOk());
        NOVA_CHECK(context, badEncoder.SetViewport(ViewportRect{-1, 0, 32, 32, 0, 1}).IsErr());
        NOVA_CHECK(context, badEncoder.SetViewport(ViewportRect{0, 0, 65, 32, 0, 1}).IsErr());
        NOVA_CHECK(context, badEncoder.SetViewport(ViewportRect{0, 0, 0, 32, 0, 1}).IsErr());
        NOVA_CHECK(context, badEncoder.SetViewport(ViewportRect{0, 0, 32, 32, 0.5f, 0.5f}).IsOk());
        const volatile float zeroFloat = 0.0f;
        const float infinite = 1.0f / zeroFloat;
        NOVA_CHECK(context, badEncoder.SetViewport(ViewportRect{0, 0, infinite, 32, 0, 1}).IsErr());
        NOVA_CHECK(context, badEncoder.EndRenderPass().IsOk());

        // Pipeline with a bind group requirement: missing bind group rejects draw.
        BindGroupLayoutDesc emptyLayoutDesc;
        emptyLayoutDesc.group = 0;
        const Result<BindGroupLayoutHandle> bindLayout = device->CreateBindGroupLayout(emptyLayoutDesc);
        NOVA_CHECK(context, bindLayout.IsOk());
        if (bindLayout.IsErr()) {
            return;
        }
        BindGroupLayoutHandle groupLayouts[1] = {bindLayout.Value()};
        PipelineLayoutDesc groupedLayoutDesc;
        groupedLayoutDesc.layouts = Span<const BindGroupLayoutHandle>(groupLayouts, 1);
        const Result<PipelineLayoutHandle> groupedLayout = device->CreatePipelineLayout(groupedLayoutDesc);
        NOVA_CHECK(context, groupedLayout.IsOk());
        BindGroupDesc emptyGroupDesc;
        emptyGroupDesc.layout = bindLayout.Value();
        emptyGroupDesc.entries = Span<const BindGroupEntry>();
        const Result<BindGroupHandle> emptyGroup = device->CreateBindGroup(emptyGroupDesc);
        NOVA_CHECK(context, emptyGroup.IsOk());
        if (groupedLayout.IsOk() && emptyGroup.IsOk()) {
            RenderPipelineDesc groupedPipelineDesc;
            groupedPipelineDesc.layout = groupedLayout.Value();
            groupedPipelineDesc.vertexShader = setup.vs;
            groupedPipelineDesc.fragmentShader = setup.fs;
            ColorTargetState color;
            color.format = Format::RGBA8Unorm;
            groupedPipelineDesc.colorTargets = Span<const ColorTargetState>(&color, 1);
            const Result<RenderPipelineHandle> groupedPipeline =
                    device->CreateRenderPipeline(groupedPipelineDesc);
            NOVA_CHECK(context, groupedPipeline.IsOk());
            if (groupedPipeline.IsOk()) {
                CommandEncoder groupedEncoder = std::move(MakeEncoder(*device, allocator.Context()).Value());
                NOVA_CHECK(context, groupedEncoder.BeginRenderPass(pass).IsOk());
                NOVA_CHECK(context, groupedEncoder.SetPipeline(groupedPipeline.Value()).IsOk());
                const u32 beforeGroupedDraw = groupedEncoder.CommandCount();
                const Result<void> missingGroup = groupedEncoder.Draw(3);
                NOVA_CHECK(context, missingGroup.IsErr() &&
                                           missingGroup.Code() == ErrorCode::InvalidState &&
                                           missingGroup.GetError().position == beforeGroupedDraw + 1);
                NOVA_CHECK(context, groupedEncoder.SetBindGroup(1, emptyGroup.Value()).IsErr());
                NOVA_CHECK(context, groupedEncoder.SetBindGroup(4, emptyGroup.Value()).IsErr());
                NOVA_CHECK(context, groupedEncoder.SetBindGroup(0, emptyGroup.Value()).IsOk());
                NOVA_CHECK(context, groupedEncoder.Draw(3).IsOk());
                NOVA_CHECK(context, groupedEncoder.EndRenderPass().IsOk());
            }
        }
    }
    NOVA_CHECK(context, allocator.ActiveBlocks() == 0);
}

void Cmd05FreezeAndSubmitSequence(TestContext& context) {
    TestAllocator allocator;
    {
        auto created = MakeDevice(allocator.Context());
        NOVA_CHECK(context, created.IsOk());
        if (created.IsErr()) {
            return;
        }
        Unique<NullDevice> device = std::move(created.Value());
        ColorPipeline setup;
        NOVA_CHECK(context, CreateColorPipeline(*device, setup, 64, false));
        RenderPassColorAttachment attachment;
        attachment.view = setup.view;
        attachment.loadOp = LoadOp::Clear;
        attachment.storeOp = StoreOp::Store;
        RenderPassDesc pass;
        pass.colorAttachments = Span<const RenderPassColorAttachment>(&attachment, 1);
        CommandEncoder encoder = std::move(MakeEncoder(*device, allocator.Context()).Value());
        NOVA_CHECK(context, encoder.BeginRenderPass(pass).IsOk());
        NOVA_CHECK(context, encoder.SetPipeline(setup.pipeline).IsOk());
        NOVA_CHECK(context, encoder.Draw(3).IsOk());
        NOVA_CHECK(context, encoder.EndRenderPass().IsOk());
        Result<CommandBuffer> sealed = encoder.Finish();
        NOVA_CHECK(context, sealed.IsOk());
        if (sealed.IsErr()) {
            return;
        }
        NOVA_CHECK(context, sealed.Value().IsSealed() && !sealed.Value().IsEmpty() &&
                                   sealed.Value().CommandCount() == 4 && sealed.Value().Id() != 0);
        NOVA_CHECK(context, sealed.Value().Hash() ==
                                   Hash64(sealed.Value().Bytes().Data(), sealed.Value().Bytes().Size(), 0x434D4442u));
        const u64 originalHash = sealed.Value().Hash();
        const u64 originalBytes = static_cast<u64>(sealed.Value().Bytes().Size());
        NOVA_CHECK(context, encoder.Finish().Code() == ErrorCode::InvalidState);
        NOVA_CHECK(context, encoder.BeginRenderPass(pass).Code() == ErrorCode::InvalidState);
        NOVA_CHECK(context, encoder.SetViewport(ViewportRect{0, 0, 64, 64, 0, 1}).Code() ==
                                   ErrorCode::InvalidState);
        NOVA_CHECK(context, sealed.Value().Hash() == originalHash &&
                                   static_cast<u64>(sealed.Value().Bytes().Size()) == originalBytes);
        const Result<SubmissionToken> firstSubmit = device->Submit(sealed.Value());
        NOVA_CHECK(context, firstSubmit.IsOk() && firstSubmit.Value().value == 1);
        const Result<SubmissionToken> replaySubmit = device->Submit(sealed.Value());
        NOVA_CHECK(context, replaySubmit.IsOk() && replaySubmit.Value().value == 2);
        NOVA_CHECK(context, sealed.Value().Hash() == originalHash);
        encoder.Abort();
        NOVA_CHECK(context, !encoder.IsFinished() && encoder.CommandCount() == 0);
        Result<CommandBuffer> emptySealed = encoder.Finish();
        NOVA_CHECK(context, emptySealed.IsOk() && emptySealed.Value().IsSealed() &&
                                   emptySealed.Value().IsEmpty());

        // Unfinished render pass cannot be finished or submitted.
        CommandEncoder unfinished = std::move(MakeEncoder(*device, allocator.Context()).Value());
        NOVA_CHECK(context, unfinished.BeginRenderPass(pass).IsOk());
        const Result<CommandBuffer> rejectedFinish = unfinished.Finish();
        NOVA_CHECK(context, rejectedFinish.IsErr() && rejectedFinish.Code() == ErrorCode::InvalidState &&
                                   rejectedFinish.GetError().position > 0);
        NOVA_CHECK(context, unfinished.InRenderPass());
        NOVA_CHECK(context, unfinished.EndRenderPass().IsOk());
        Result<CommandBuffer> recovered = unfinished.Finish();
        NOVA_CHECK(context, recovered.IsOk() && recovered.Value().IsSealed() &&
                                   recovered.Value().CommandCount() == 2);

        // Submit rejects stale references and never fabricates a token.
        BufferDesc copyDesc;
        copyDesc.usage = BufferUsage::CopySrc | BufferUsage::CopyDst;
        copyDesc.size = 16;
        const Result<BufferHandle> source = device->CreateBuffer(copyDesc);
        const Result<BufferHandle> destination = device->CreateBuffer(copyDesc);
        NOVA_CHECK(context, source.IsOk() && destination.IsOk());
        if (source.IsOk() && destination.IsOk()) {
            CommandEncoder referenceEncoder = std::move(MakeEncoder(*device, allocator.Context()).Value());
            NOVA_CHECK(context, referenceEncoder.CopyBufferToBuffer(source.Value(), 0, destination.Value(), 0, 8).IsOk());
            Result<CommandBuffer> referenceBuffer = referenceEncoder.Finish();
            NOVA_CHECK(context, referenceBuffer.IsOk());
            NOVA_CHECK(context, device->DestroyBuffer(source.Value()).IsOk());
            const u64 submittedBefore = device->LastSubmittedToken().value;
            const Result<SubmissionToken> staleSubmit = device->Submit(referenceBuffer.Value());
            NOVA_CHECK(context, staleSubmit.IsErr() &&
                                       staleSubmit.Code() == ErrorCode::InvalidHandle);
            NOVA_CHECK(context, device->LastSubmittedToken().value == submittedBefore);
            NOVA_CHECK(context, device->Stats().submissionsFailed == 1);
            const Result<BufferHandle> replacement = device->CreateBuffer(copyDesc);
            NOVA_CHECK(context, replacement.IsOk());
            if (replacement.IsOk()) {
                CommandEncoder retryEncoder = std::move(MakeEncoder(*device, allocator.Context()).Value());
                NOVA_CHECK(context, retryEncoder.CopyBufferToBuffer(replacement.Value(), 0,
                                                                    destination.Value(), 0, 8).IsOk());
                Result<CommandBuffer> retryBuffer = retryEncoder.Finish();
                NOVA_CHECK(context, retryBuffer.IsOk());
                const Result<SubmissionToken> retried = device->Submit(retryBuffer.Value());
                NOVA_CHECK(context, retried.IsOk() && retried.Value().value == submittedBefore + 1);
            }
        }
        CommandBuffer unsealed;
        const u64 beforeUnsealed = device->LastSubmittedToken().value;
        NOVA_CHECK(context, device->Submit(unsealed).IsErr());
        NOVA_CHECK(context, device->LastSubmittedToken().value == beforeUnsealed);
    }
    NOVA_CHECK(context, allocator.ActiveBlocks() == 0);
}

void Cmd06InStreamBarriersFinishIntoAndValidation(TestContext& context) {
    TestAllocator allocator;
    {
        auto created = MakeDevice(allocator.Context());
        NOVA_CHECK(context, created.IsOk());
        if (created.IsErr()) {
            return;
        }
        Unique<NullDevice> device = std::move(created.Value());
        BufferDesc bufDesc;
        bufDesc.usage = BufferUsage::CopySrc | BufferUsage::CopyDst | BufferUsage::Vertex;
        bufDesc.size = 64;
        const Result<BufferHandle> srcBuf = device->CreateBuffer(bufDesc);
        const Result<BufferHandle> dstBuf = device->CreateBuffer(bufDesc);
        TextureDesc texDesc;
        texDesc.format = Format::RGBA8Unorm;
        texDesc.extent = Extent3D{16, 16, 1};
        texDesc.usage = TextureUsage::ColorAttachment | TextureUsage::Sampled;
        const Result<TextureHandle> colorTex = device->CreateTexture(texDesc);
        NOVA_CHECK(context, srcBuf.IsOk() && dstBuf.IsOk() && colorTex.IsOk());
        if (srcBuf.IsErr() || dstBuf.IsErr() || colorTex.IsErr()) {
            return;
        }
        TextureViewDesc viewDesc;
        const Result<TextureViewHandle> colorView = device->CreateTextureView(colorTex.Value(), viewDesc);
        NOVA_CHECK(context, colorView.IsOk());
        if (colorView.IsErr()) {
            return;
        }

        // Verify VertexFormat::Unorm8x4 pipeline creation & properties.
        NOVA_CHECK(context, VertexFormatByteSize(VertexFormat::Unorm8x4) == 4u);
        NOVA_CHECK(context, IsVertexFormatNormalized(VertexFormat::Unorm8x4));
        NOVA_CHECK(context, !IsVertexFormatInteger(VertexFormat::Unorm8x4));
        ShaderModuleDesc vsDesc = ShaderDesc(ShaderStage::Vertex);
        vsDesc.source = StringView("vs_unorm8x4");
        ShaderModuleDesc fsDesc = ShaderDesc(ShaderStage::Fragment);
        fsDesc.source = StringView("fs_unorm8x4");
        PipelineLayoutDesc plDesc;
        const Result<ShaderModuleHandle> vs = device->CreateShaderModule(vsDesc);
        const Result<ShaderModuleHandle> fs = device->CreateShaderModule(fsDesc);
        const Result<PipelineLayoutHandle> pl = device->CreatePipelineLayout(plDesc);
        NOVA_CHECK(context, vs.IsOk() && fs.IsOk() && pl.IsOk());
        RenderPipelineHandle unormPipe{};
        if (vs.IsOk() && fs.IsOk() && pl.IsOk()) {
            VertexBufferLayout vbLayout{0, 16, false};
            VertexAttribute attrs[3] = {
                {0, 0, VertexFormat::Float32x2, 0},
                {1, 0, VertexFormat::Unorm8x4, 8},
                {2, 0, VertexFormat::Uint32, 12},
            };
            ColorTargetState colorTarget;
            colorTarget.format = Format::RGBA8Unorm;
            RenderPipelineDesc rpDesc;
            rpDesc.layout = pl.Value();
            rpDesc.vertexShader = vs.Value();
            rpDesc.fragmentShader = fs.Value();
            rpDesc.vertexLayout.buffers = Span<const VertexBufferLayout>(&vbLayout, 1);
            rpDesc.vertexLayout.attributes = Span<const VertexAttribute>(attrs, 3);
            rpDesc.colorTargets = Span<const ColorTargetState>(&colorTarget, 1);
            const Result<RenderPipelineHandle> rp = device->CreateRenderPipeline(rpDesc);
            NOVA_CHECK(context, rp.IsOk());
            if (rp.IsOk()) {
                unormPipe = rp.Value();
            }
        }

        // In-stream Barriers exact order + empty RecordBarriers no-op + inside-pass rejection.
        Barrier b[3]{};
        b[0].kind = ResourceKind::Buffer;
        b[0].handle = srcBuf.Value().value;
        b[0].bufferSize = 64;
        b[0].srcStageMask = PipelineStage::Host;
        b[0].srcAccessMask = AccessFlags::MemoryWrite;
        b[0].dstStageMask = PipelineStage::Transfer;
        b[0].dstAccessMask = AccessFlags::TransferRead;
        b[1].kind = ResourceKind::Buffer;
        b[1].handle = dstBuf.Value().value;
        b[1].bufferSize = 64;
        b[1].srcStageMask = PipelineStage::Host;
        b[1].srcAccessMask = AccessFlags::MemoryWrite;
        b[1].dstStageMask = PipelineStage::Transfer;
        b[1].dstAccessMask = AccessFlags::TransferWrite;
        b[2].kind = ResourceKind::Texture;
        b[2].handle = colorTex.Value().value;
        b[2].oldLayout = ResourceLayout::Undefined;
        b[2].newLayout = ResourceLayout::ColorAttachment;
        b[2].srcStageMask = PipelineStage::TopOfPipe;
        b[2].dstStageMask = PipelineStage::ColorAttachmentOutput;
        b[2].dstAccessMask = AccessFlags::ColorAttachmentWrite;

        CommandEncoder encoder = std::move(MakeEncoder(*device, allocator.Context()).Value());
        // Empty barrier span emits nothing.
        NOVA_CHECK(context, encoder.RecordBarriers(Span<const Barrier>()).IsOk());
        NOVA_CHECK(context, encoder.CommandCount() == 0u && encoder.Barriers().Size() == 0u);
        // Barriers(0, 2) -> Copy -> Barriers(2, 1) -> Pass(SetPipeline(Unorm8x4), Draw) -> EndPass.
        NOVA_CHECK(context, encoder.RecordBarriers(Span<const Barrier>(b, 2)).IsOk());
        NOVA_CHECK(context, encoder.CopyBufferToBuffer(srcBuf.Value(), 0, dstBuf.Value(), 0, 16).IsOk());
        NOVA_CHECK(context, encoder.RecordBarriers(Span<const Barrier>(b + 2, 1)).IsOk());

        RenderPassColorAttachment colorAtt;
        colorAtt.view = colorView.Value();
        colorAtt.loadOp = LoadOp::Clear;
        colorAtt.storeOp = StoreOp::Store;
        RenderPassDesc passDesc;
        passDesc.colorAttachments = Span<const RenderPassColorAttachment>(&colorAtt, 1);
        NOVA_CHECK(context, encoder.BeginRenderPass(passDesc).IsOk());
        // RecordBarriers inside render pass MUST fail without mutating stream or barrier table.
        const u32 cmdsBefore = encoder.CommandCount();
        const size_t barriersBefore = encoder.Barriers().Size();
        NOVA_CHECK(context, encoder.RecordBarriers(Span<const Barrier>(b, 1)).Code() == ErrorCode::InvalidState);
        NOVA_CHECK(context, encoder.CommandCount() == cmdsBefore && encoder.Barriers().Size() == barriersBefore);
        if (unormPipe.IsValid()) {
            NOVA_CHECK(context, encoder.SetPipeline(unormPipe).IsOk());
            NOVA_CHECK(context, encoder.SetVertexBuffer(0, srcBuf.Value(), 0).IsOk());
            NOVA_CHECK(context, encoder.Draw(3, 1, 0, 0).IsOk());
        }
        NOVA_CHECK(context, encoder.EndRenderPass().IsOk());

        CommandBuffer reused;
        NOVA_CHECK(context, encoder.FinishInto(reused).IsOk());
        NOVA_CHECK(context, reused.IsSealed() && reused.FormatVersion() == kCommandStreamFormatVersion &&
                                   reused.DeviceEpoch() == device->GetEpoch());
        NOVA_CHECK(context, (reinterpret_cast<uintptr_t>(reused.Bytes().Data()) % kCommandRecordAlignment) == 0u);
        NOVA_CHECK(context, reused.Barriers().Size() == 3u);

        // Verify exact in-stream CommandOp::Barriers positions and (first, count) payloads.
        CommandStreamReader reader = reused.Reader();
        CommandRecordView rec{};
        NOVA_CHECK(context, reader.Next(rec) && rec.op == CommandOp::Barriers);
        CommandBarriersPayload bp0{};
        NOVA_CHECK(context, rec.ReadPayload(bp0) && bp0.first == 0u && bp0.count == 2u);
        NOVA_CHECK(context, reader.Next(rec) && rec.op == CommandOp::CopyBufferToBuffer);
        NOVA_CHECK(context, reader.Next(rec) && rec.op == CommandOp::Barriers);
        CommandBarriersPayload bp1{};
        NOVA_CHECK(context, rec.ReadPayload(bp1) && bp1.first == 2u && bp1.count == 1u);
        NOVA_CHECK(context, reader.Next(rec) && rec.op == CommandOp::BeginRenderPass);

        // Steady-state FinishInto reuse via memcpy: 0 new allocations on equal/smaller command buffer.
        CommandEncoderDescriptor reuseDesc;
        NOVA_CHECK(context, encoder.Initialize(*device, allocator.Context(), reuseDesc).IsOk());
        NOVA_CHECK(context, encoder.RecordBarriers(Span<const Barrier>(b, 2)).IsOk());
        NOVA_CHECK(context, encoder.CopyBufferToBuffer(srcBuf.Value(), 0, dstBuf.Value(), 0, 16).IsOk());
        NOVA_CHECK(context, encoder.RecordBarriers(Span<const Barrier>(b + 2, 1)).IsOk());
        const u64 attemptsBefore = allocator.Attempts();
        NOVA_CHECK(context, encoder.FinishInto(reused).IsOk());
        NOVA_CHECK(context, allocator.Attempts() == attemptsBefore);

        // CommandEncoderDescriptor::commandLimit enforcement.
        CommandEncoderDescriptor limitDesc;
        limitDesc.commandLimit = 2u;
        NOVA_CHECK(context, encoder.Initialize(*device, allocator.Context(), limitDesc).IsOk());
        NOVA_CHECK(context, encoder.CopyBufferToBuffer(srcBuf.Value(), 0, dstBuf.Value(), 0, 8).IsOk());
        NOVA_CHECK(context, encoder.CopyBufferToBuffer(srcBuf.Value(), 0, dstBuf.Value(), 0, 8).IsOk());
        NOVA_CHECK(context, encoder.CopyBufferToBuffer(srcBuf.Value(), 0, dstBuf.Value(), 0, 8).Code() ==
                                   ErrorCode::OutOfCapacity);

        // CommandRecordStride overflow guard and unaligned ValidateCommandStream ReadPayload safety.
        NOVA_CHECK(context, CommandRecordStride(static_cast<size_t>(-1)) == 0u);
        NOVA_CHECK(context, CommandRecordStride(kMaxCommandPayloadBytes + 1u) == 0u);
        alignas(64) u8 rawBuf[136]{};
        // Copy valid 2-command stream starting at +1 (intentionally unaligned pointer) to verify UB-free ReadPayload.
        CommandEncoderDescriptor smallDesc;
        NOVA_CHECK(context, encoder.Initialize(*device, allocator.Context(), smallDesc).IsOk());
        NOVA_CHECK(context, encoder.RecordBarriers(Span<const Barrier>(b, 1)).IsOk());
        CommandBuffer smallBuf;
        NOVA_CHECK(context, encoder.FinishInto(smallBuf).IsOk());
        NOVA_CHECK(context, smallBuf.Bytes().Size() == 64u);
        memcpy(rawBuf + 1u, smallBuf.Bytes().Data(), 64u);
        const CommandStreamValidationResult unalignedOk =
                ValidateCommandStream(Span<const u8>(rawBuf + 1u, 64u), 1u, 1u);
        NOVA_CHECK(context, unalignedOk.ok && unalignedOk.consumedBarriers == 1u && unalignedOk.parsedCommands == 1u);
    }
    NOVA_CHECK(context, allocator.ActiveBlocks() == 0);
}

struct DeferredDrainProbe {
    u64 ids[16]{};
    u64 byteSizes[16]{};
    size_t count = 0;
};

void DeferredDrainCallback(void* context, const DeletionRecord& record) noexcept {
    auto* probe = static_cast<DeferredDrainProbe*>(context);
    if (probe != nullptr && probe->count < 16u) {
        probe->ids[probe->count] = record.id;
        probe->byteSizes[probe->count] = record.byteSize;
        ++probe->count;
    }
}

void Def01CategoryLedgerAndBackpressure(TestContext& context) {
    TestAllocator allocator;
    {
        // Category names & ResourceKind mapping coverage.
        NOVA_CHECK(context, kRhiResourceCategoryCount == 9u);
        NOVA_CHECK(context, StringView(RhiResourceCategoryName(RhiResourceCategory::Buffer)) == StringView("Buffer"));
        NOVA_CHECK(context, StringView(RhiResourceCategoryName(RhiResourceCategory::Texture)) == StringView("Texture"));
        NOVA_CHECK(context, StringView(RhiResourceCategoryName(RhiResourceCategory::Sampler)) == StringView("Sampler"));
        NOVA_CHECK(context, StringView(RhiResourceCategoryName(RhiResourceCategory::BindGroupLayout)) ==
                                   StringView("BindGroupLayout"));
        NOVA_CHECK(context, StringView(RhiResourceCategoryName(RhiResourceCategory::BindGroup)) ==
                                   StringView("BindGroup"));
        NOVA_CHECK(context, StringView(RhiResourceCategoryName(RhiResourceCategory::ShaderModule)) ==
                                   StringView("ShaderModule"));
        NOVA_CHECK(context, StringView(RhiResourceCategoryName(RhiResourceCategory::RenderPipeline)) ==
                                   StringView("RenderPipeline"));
        NOVA_CHECK(context, StringView(RhiResourceCategoryName(RhiResourceCategory::ComputePipeline)) ==
                                   StringView("ComputePipeline"));
        NOVA_CHECK(context, StringView(RhiResourceCategoryName(RhiResourceCategory::Swapchain)) ==
                                   StringView("Swapchain"));
        NOVA_CHECK(context, StringView(RhiResourceCategoryName(RhiResourceCategory::Count)) == StringView("Unknown"));
        NOVA_CHECK(context, StringView(RhiResourceCategoryName(static_cast<RhiResourceCategory>(99))) ==
                                   StringView("Unknown"));

        RhiResourceCategory mapped = RhiResourceCategory::Count;
        NOVA_CHECK(context, TryResourceKindToCategory(ResourceKind::Buffer, mapped) &&
                                   mapped == RhiResourceCategory::Buffer);
        NOVA_CHECK(context, TryResourceKindToCategory(ResourceKind::Texture, mapped) &&
                                   mapped == RhiResourceCategory::Texture);
        NOVA_CHECK(context, TryResourceKindToCategory(ResourceKind::Sampler, mapped) &&
                                   mapped == RhiResourceCategory::Sampler);
        NOVA_CHECK(context, TryResourceKindToCategory(ResourceKind::BindGroupLayout, mapped) &&
                                   mapped == RhiResourceCategory::BindGroupLayout);
        NOVA_CHECK(context, TryResourceKindToCategory(ResourceKind::BindGroup, mapped) &&
                                   mapped == RhiResourceCategory::BindGroup);
        NOVA_CHECK(context, TryResourceKindToCategory(ResourceKind::ShaderModule, mapped) &&
                                   mapped == RhiResourceCategory::ShaderModule);
        NOVA_CHECK(context, TryResourceKindToCategory(ResourceKind::RenderPipeline, mapped) &&
                                   mapped == RhiResourceCategory::RenderPipeline);
        NOVA_CHECK(context, TryResourceKindToCategory(ResourceKind::Swapchain, mapped) &&
                                   mapped == RhiResourceCategory::Swapchain);
        NOVA_CHECK(context, !TryResourceKindToCategory(ResourceKind::TextureView, mapped));
        NOVA_CHECK(context, !TryResourceKindToCategory(ResourceKind::PipelineLayout, mapped));
        NOVA_CHECK(context, !TryResourceKindToCategory(ResourceKind::Fence, mapped));
        NOVA_CHECK(context, !TryResourceKindToCategory(static_cast<ResourceKind>(99), mapped));

        // Uninitialized queue defaults and safe queries.
        DeferredDeletionQueue queue;
        NOVA_CHECK(context, queue.PendingCount() == 0u && queue.PendingBytes() == 0u && queue.PeakDepth() == 0u &&
                                   queue.ForcedDrainCount() == 0u && queue.EnqueueRejectCount() == 0u &&
                                   queue.UtilizationPercent() == 0u && !queue.IsBackpressured() &&
                                   !queue.IsBackpressured(0u));
        NOVA_CHECK(context, queue.PendingCountForCategory(RhiResourceCategory::Count) == 0u &&
                                   queue.PendingBytesForCategory(RhiResourceCategory::Count) == 0u);

        // Initialize with bounded capacity = 4 and verify per-category pending counts/bytes & backpressure.
        NOVA_CHECK(context, queue.Initialize(allocator.Context(), 4u).IsOk());
        NOVA_CHECK(context, queue.Capacity() == 4u && queue.UtilizationPercent() == 0u && !queue.IsBackpressured(75u));

        // Invalid id=0 rejection does not inflate EnqueueRejectCount.
        NOVA_CHECK(context, queue.Enqueue(0u, ResourceKind::Buffer, 0x10u, 10u, SubmissionToken{1u, 1u}, 64u).Code() ==
                                   ErrorCode::InvalidArgument);
        NOVA_CHECK(context, queue.EnqueueRejectCount() == 0u && queue.PendingCount() == 0u);

        NOVA_CHECK(context, queue.Enqueue(1u, ResourceKind::Buffer, 0x101u, 1u, SubmissionToken{5u, 1u}, 512u).IsOk());
        NOVA_CHECK(context, queue.Enqueue(2u, ResourceKind::Texture, 0x102u, 2u, SubmissionToken{5u, 1u}, 2048u).IsOk());
        // Duplicate pending id rejection does not inflate EnqueueRejectCount or pending accounting.
        NOVA_CHECK(context, queue.Enqueue(2u, ResourceKind::Texture, 0x102u, 2u, SubmissionToken{5u, 1u}, 2048u).Code() ==
                                   ErrorCode::AlreadyExists);
        NOVA_CHECK(context, queue.EnqueueRejectCount() == 0u && queue.PendingCount() == 2u &&
                                   queue.PendingBytes() == 2560u && queue.UtilizationPercent() == 50u &&
                                   !queue.IsBackpressured(75u));

        NOVA_CHECK(context, queue.Enqueue(3u, ResourceKind::ShaderModule, 0x103u, 3u, SubmissionToken{6u, 1u}, 128u).IsOk());
        NOVA_CHECK(context, queue.PendingCount() == 3u && queue.PendingBytes() == 2688u &&
                                   queue.PeakDepth() == 3u && queue.UtilizationPercent() == 75u &&
                                   queue.IsBackpressured() && queue.IsBackpressured(75u) && !queue.IsBackpressured(76u));
        NOVA_CHECK(context, queue.PendingCountForCategory(RhiResourceCategory::Buffer) == 1u &&
                                   queue.PendingBytesForCategory(RhiResourceCategory::Buffer) == 512u &&
                                   queue.PendingCountForCategory(RhiResourceCategory::Texture) == 1u &&
                                   queue.PendingBytesForCategory(RhiResourceCategory::Texture) == 2048u &&
                                   queue.PendingCountForCategory(RhiResourceCategory::ShaderModule) == 1u &&
                                   queue.PendingBytesForCategory(RhiResourceCategory::ShaderModule) == 128u &&
                                   queue.PendingCountForCategory(RhiResourceCategory::Sampler) == 0u &&
                                   queue.PendingBytesForCategory(RhiResourceCategory::Sampler) == 0u);

        // Unmapped ResourceKind (TextureView) tracks total pending/bytes without corrupting mapped categories.
        NOVA_CHECK(context, queue.Enqueue(4u, ResourceKind::TextureView, 0x104u, 4u, SubmissionToken{6u, 1u}, 64u).IsOk());
        NOVA_CHECK(context, queue.PendingCount() == 4u && queue.PendingBytes() == 2752u &&
                                   queue.PeakDepth() == 4u && queue.UtilizationPercent() == 100u &&
                                   queue.IsBackpressured(100u) && queue.IsBackpressured(250u));
        NOVA_CHECK(context, queue.PendingCountForCategory(RhiResourceCategory::Texture) == 1u &&
                                   queue.PendingBytesForCategory(RhiResourceCategory::Texture) == 2048u);

        // Full queue rejects with OutOfCapacity and increments EnqueueRejectCount without mutating totals.
        NOVA_CHECK(context, queue.Enqueue(5u, ResourceKind::Buffer, 0x105u, 5u, SubmissionToken{7u, 1u}, 256u).Code() ==
                                   ErrorCode::OutOfCapacity);
        NOVA_CHECK(context, queue.EnqueueRejectCount() == 1u && queue.PendingCount() == 4u &&
                                   queue.PendingBytes() == 2752u && queue.PeakDepth() == 4u);

        // Wrong-epoch CollectCompleted reclaims nothing.
        DeferredDrainProbe probe{};
        NOVA_CHECK(context, queue.CollectCompleted(SubmissionToken{10u, 99u}, &DeferredDrainCallback, &probe) == 0u);
        NOVA_CHECK(context, probe.count == 0u && queue.PendingCount() == 4u && queue.PendingBytes() == 2752u);

        // Partial forced drain: 0 is no-op; 2 drains oldest 2 records in strict FIFO order.
        NOVA_CHECK(context, queue.ForceDrainOldest(0u, &DeferredDrainCallback, &probe) == 0u &&
                                   queue.ForcedDrainCount() == 0u);
        NOVA_CHECK(context, queue.ForceDrainOldest(2u, &DeferredDrainCallback, &probe) == 2u);
        NOVA_CHECK(context, probe.count == 2u && probe.ids[0] == 1u && probe.byteSizes[0] == 512u &&
                                   probe.ids[1] == 2u && probe.byteSizes[1] == 2048u);
        NOVA_CHECK(context, queue.PendingCount() == 2u && queue.PendingBytes() == 192u &&
                                   queue.DestroyedCount() == 2u && queue.ForcedDrainCount() == 1u &&
                                   queue.PeakDepth() == 4u && queue.UtilizationPercent() == 50u &&
                                   !queue.IsBackpressured(75u));
        NOVA_CHECK(context, queue.PendingCountForCategory(RhiResourceCategory::Buffer) == 0u &&
                                   queue.PendingBytesForCategory(RhiResourceCategory::Buffer) == 0u &&
                                   queue.PendingCountForCategory(RhiResourceCategory::Texture) == 0u &&
                                   queue.PendingBytesForCategory(RhiResourceCategory::Texture) == 0u &&
                                   queue.PendingCountForCategory(RhiResourceCategory::ShaderModule) == 1u &&
                                   queue.PendingBytesForCategory(RhiResourceCategory::ShaderModule) == 128u);

        // Enqueue after partial drain compacts destroyed slots with zero heap allocations;
        // default byteSize=0 overload remains backwards-compatible.
        const uint64_t allocBeforeCompact = allocator.Attempts();
        NOVA_CHECK(context, queue.Enqueue(5u, ResourceKind::Sampler, 0x105u, 5u, SubmissionToken{7u, 1u}).IsOk());
        NOVA_CHECK(context, queue.Enqueue(6u, ResourceKind::Buffer, 0x106u, 6u, SubmissionToken{8u, 1u}, 256u).IsOk());
        NOVA_CHECK(context, allocator.Attempts() == allocBeforeCompact);
        NOVA_CHECK(context, queue.PendingCount() == 4u && queue.PendingBytes() == 448u &&
                                   queue.PendingCountForCategory(RhiResourceCategory::Sampler) == 1u &&
                                   queue.PendingBytesForCategory(RhiResourceCategory::Sampler) == 0u &&
                                   queue.PendingCountForCategory(RhiResourceCategory::Buffer) == 1u &&
                                   queue.PendingBytesForCategory(RhiResourceCategory::Buffer) == 256u);

        // Normal CollectCompleted drains token <= 6 (ids 3, 4) without incrementing ForcedDrainCount.
        NOVA_CHECK(context, queue.CollectCompleted(SubmissionToken{6u, 1u}, &DeferredDrainCallback, &probe) == 2u);
        NOVA_CHECK(context, probe.count == 4u && probe.ids[2] == 3u && probe.ids[3] == 4u &&
                                   queue.ForcedDrainCount() == 1u && queue.PendingCount() == 2u &&
                                   queue.PendingBytes() == 256u &&
                                   queue.PendingCountForCategory(RhiResourceCategory::ShaderModule) == 0u &&
                                   queue.PendingBytesForCategory(RhiResourceCategory::ShaderModule) == 0u);

        // Full forced drain clears remaining items (ids 5, 6) in FIFO order; repeated drain is no-op.
        NOVA_CHECK(context, queue.ForceDrain(&DeferredDrainCallback, &probe) == 2u);
        NOVA_CHECK(context, probe.count == 6u && probe.ids[4] == 5u && probe.byteSizes[4] == 0u &&
                                   probe.ids[5] == 6u && probe.byteSizes[5] == 256u);
        NOVA_CHECK(context, queue.PendingCount() == 0u && queue.PendingBytes() == 0u &&
                                   queue.DestroyedCount() == 6u && queue.ForcedDrainCount() == 2u &&
                                   queue.PeakDepth() == 4u &&
                                   queue.PendingCountForCategory(RhiResourceCategory::Buffer) == 0u &&
                                   queue.PendingBytesForCategory(RhiResourceCategory::Buffer) == 0u &&
                                   queue.PendingCountForCategory(RhiResourceCategory::Sampler) == 0u);
        NOVA_CHECK(context, queue.ForceDrain(&DeferredDrainCallback, &probe) == 0u &&
                                   queue.DestroyAll(&DeferredDrainCallback, &probe) == 0u &&
                                   queue.ForcedDrainCount() == 2u);

        // Reset clears all diagnostics including peak depth, forced drain and reject counters.
        queue.Reset();
        NOVA_CHECK(context, queue.PendingCount() == 0u && queue.PendingBytes() == 0u &&
                                   queue.PeakDepth() == 0u && queue.ForcedDrainCount() == 0u &&
                                   queue.EnqueueRejectCount() == 0u && queue.DestroyedCount() == 0u);
    }
    NOVA_CHECK(context, allocator.ActiveBlocks() == 0u);
}

void Def02LedgerSnapshotAndSummaryBounds(TestContext& context) {
    TestAllocator allocator;
    {
        // Clean snapshot formatting & At()/HasLeaks() semantics.
        RhiResourceLedgerSnapshot clean{};
        clean.deviceEpoch = 7u;
        clean.peakDeferredQueueDepth = 4u;
        clean.forcedDrainCount = 2u;
        NOVA_CHECK(context, !clean.HasLeaks());
        NOVA_CHECK(context, clean.At(RhiResourceCategory::Buffer).liveCount == 0u &&
                                   clean.At(RhiResourceCategory::Count).liveCount == 0u);

        // Null and zero/one-byte buffer boundary safety.
        NOVA_CHECK(context, FormatResourceLeakSummary(clean, nullptr, 64u) == 0u);
        char tiny[4] = {'A', 'B', 'C', 'D'};
        NOVA_CHECK(context, FormatResourceLeakSummary(clean, tiny, 0u) == 0u && tiny[0] == 'A');
        NOVA_CHECK(context, FormatResourceLeakSummary(clean, tiny, 1u) == 0u && tiny[0] == '\0' && tiny[1] == 'B');

        char cleanBuf[256]{};
        const uint64_t allocBeforeClean = allocator.Attempts();
        const size_t cleanLen = FormatResourceLeakSummary(clean, cleanBuf, sizeof(cleanBuf));
        NOVA_CHECK(context, allocator.Attempts() == allocBeforeClean);
        NOVA_CHECK(context, cleanLen > 0u && cleanLen == strlen(cleanBuf) && cleanLen < sizeof(cleanBuf));
        NOVA_CHECK(context, strstr(cleanBuf, "rhi_ledger epoch=7 status=CLEAN") != nullptr &&
                                   strstr(cleanBuf, "live=0 live_bytes=0 pending=0 pending_bytes=0") != nullptr &&
                                   strstr(cleanBuf, "peak_q=4 forced_drains=2") != nullptr &&
                                   strstr(cleanBuf, "|") == nullptr);

        // Pending-only leak still reports HasLeaks() == true.
        RhiResourceLedgerSnapshot pendingOnly{};
        pendingOnly.deviceEpoch = 9u;
        pendingOnly.totalPendingDeferredCount = 1u;
        pendingOnly.totalPendingDeferredBytes = 128u;
        pendingOnly.categories[static_cast<size_t>(RhiResourceCategory::Sampler)].pendingDeferredCount = 1u;
        pendingOnly.categories[static_cast<size_t>(RhiResourceCategory::Sampler)].pendingDeferredBytes = 128u;
        NOVA_CHECK(context, pendingOnly.HasLeaks());
        char pendingBuf[256]{};
        const size_t pendingLen = FormatResourceLeakSummary(pendingOnly, pendingBuf, sizeof(pendingBuf));
        NOVA_CHECK(context, pendingLen > 0u && pendingLen == strlen(pendingBuf) &&
                                   strstr(pendingBuf, "status=LEAK live=0 live_bytes=0 pending=1 pending_bytes=128") !=
                                           nullptr &&
                                   strstr(pendingBuf, "Sampler(live=0,bytes=0,pending=1,pbytes=128") != nullptr);

        // Mixed live + pending leak attribution across categories with canary truncation checks.
        RhiResourceLedgerSnapshot leaked{};
        leaked.deviceEpoch = 42u;
        leaked.totalLiveCount = 3u;
        leaked.totalLiveBytes = 1536u;
        leaked.totalPendingDeferredCount = 1u;
        leaked.totalPendingDeferredBytes = 128u;
        leaked.peakDeferredQueueDepth = 6u;
        leaked.forcedDrainCount = 1u;

        RhiResourceCategoryStats& bufStats = leaked.categories[static_cast<size_t>(RhiResourceCategory::Buffer)];
        bufStats.liveCount = 1u;
        bufStats.liveBytes = 512u;
        bufStats.pendingDeferredCount = 1u;
        bufStats.pendingDeferredBytes = 128u;
        bufStats.peakCount = 2u;
        bufStats.totalCreated = 2u;
        bufStats.totalDestroyed = 0u;

        RhiResourceCategoryStats& texStats = leaked.categories[static_cast<size_t>(RhiResourceCategory::Texture)];
        texStats.liveCount = 1u;
        texStats.liveBytes = 1024u;
        texStats.peakCount = 1u;
        texStats.totalCreated = 1u;
        texStats.totalDestroyed = 0u;

        RhiResourceCategoryStats& compStats =
                leaked.categories[static_cast<size_t>(RhiResourceCategory::ComputePipeline)];
        compStats.liveCount = 1u;
        compStats.liveBytes = 0u;
        compStats.peakCount = 1u;
        compStats.totalCreated = 1u;
        compStats.totalDestroyed = 0u;

        NOVA_CHECK(context, leaked.HasLeaks() && leaked.At(RhiResourceCategory::Buffer).liveBytes == 512u &&
                                   leaked.At(RhiResourceCategory::Count).liveBytes == 512u);

        char fullLeak[512]{};
        const size_t fullLen = FormatResourceLeakSummary(leaked, fullLeak, sizeof(fullLeak));
        NOVA_CHECK(context, fullLen > 0u && fullLen == strlen(fullLeak) && fullLen < sizeof(fullLeak));
        NOVA_CHECK(context, strstr(fullLeak, "rhi_ledger epoch=42 status=LEAK live=3 live_bytes=1536 pending=1 pending_bytes=128 peak_q=6 forced_drains=1 |") !=
                                   nullptr);
        NOVA_CHECK(context, strstr(fullLeak, "Buffer(live=1,bytes=512,pending=1,pbytes=128,peak=2,created=2,destroyed=0)") !=
                                   nullptr);
        NOVA_CHECK(context, strstr(fullLeak, "Texture(live=1,bytes=1024,pending=0,pbytes=0,peak=1,created=1,destroyed=0)") !=
                                   nullptr);
        NOVA_CHECK(context, strstr(fullLeak, "ComputePipeline(live=1,bytes=0,pending=0,pbytes=0,peak=1,created=1,destroyed=0)") !=
                                   nullptr);
        NOVA_CHECK(context, strstr(fullLeak, "Swapchain(") == nullptr &&
                                   strstr(fullLeak, "RenderPipeline(") == nullptr);

        // Truncation safety across tight capacities with trailing canary guard byte 0x3F.
        const size_t caps[] = {2u, 8u, 16u, 32u, 64u, 100u};
        for (size_t i = 0; i < sizeof(caps) / sizeof(caps[0]); ++i) {
            const size_t cap = caps[i];
            char guarded[128];
            memset(guarded, 0x3F, sizeof(guarded));
            const size_t written = FormatResourceLeakSummary(leaked, guarded, cap);
            NOVA_CHECK(context, written == cap - 1u && guarded[written] == '\0' && strlen(guarded) == written);
            NOVA_CHECK(context, memcmp(guarded, fullLeak, written) == 0);
            NOVA_CHECK(context, guarded[cap] == 0x3F && guarded[sizeof(guarded) - 1u] == 0x3F);
        }

        // Large 64-bit value formatting (UINT64_MAX) never overflows digits buffer.
        RhiResourceLedgerSnapshot extreme{};
        extreme.deviceEpoch = 1u;
        extreme.totalLiveCount = 1u;
        extreme.totalLiveBytes = UINT64_MAX;
        extreme.categories[static_cast<size_t>(RhiResourceCategory::Buffer)].liveCount = 1u;
        extreme.categories[static_cast<size_t>(RhiResourceCategory::Buffer)].liveBytes = UINT64_MAX;
        char extremeBuf[512]{};
        const size_t extremeLen = FormatResourceLeakSummary(extreme, extremeBuf, sizeof(extremeBuf));
        NOVA_CHECK(context, extremeLen > 0u && extremeLen == strlen(extremeBuf) &&
                                   strstr(extremeBuf, "18446744073709551615") != nullptr);
    }
    NOVA_CHECK(context, allocator.ActiveBlocks() == 0u);
}

} // namespace

void RunCommandTests(TestContext& context) {
    RunCase(context, "CMD-01 linear 64B-aligned command stream append/decode and capacity",
            Cmd01LinearCommandStream);
    RunCase(context, "CMD-02 render pass boundaries, nesting state and attachment validation",
            Cmd02RenderPassBoundaries);
    RunCase(context, "CMD-03 clear and copy command encoding with usage tracking",
            Cmd03ClearAndCopyTracking);
    RunCase(context, "CMD-04 draw/index range replay and command-localized errors",
            Cmd04DrawAndIndexBounds);
    RunCase(context, "CMD-05 frozen submission sequence and rejection paths", Cmd05FreezeAndSubmitSequence);
    RunCase(context, "CMD-06 in-stream barriers, FinishInto memcpy reuse, Unorm8x4 and validation",
            Cmd06InStreamBarriersFinishIntoAndValidation);
    RunCase(context, "BUD-03 metadata growth failure and retry", CmdMetadataGrowthFailure);
    RunCase(context, "DEF-01 deferred deletion per-category accounting, backpressure and forced drain",
            Def01CategoryLedgerAndBackpressure);
    RunCase(context, "DEF-02 resource ledger snapshot and bounded zero-STL leak summary formatting",
            Def02LedgerSnapshotAndSummaryBounds);
}

} // namespace nova::rhi::test

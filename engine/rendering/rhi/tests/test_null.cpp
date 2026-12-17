#include <string.h>
#include <utility>

#include "test_harness.hpp"

namespace nova::rhi::test {

namespace {

[[nodiscard]] Result<Unique<NullDevice>> MakeDevice(AllocatorContext allocator) {
    DeviceDesc desc;
    desc.uploadRingBytes = 4096;
    return NullDevice::Create(allocator, desc);
}

[[nodiscard]] bool ContainsText(StringView haystack, const char* needle) {
    const size_t length = strlen(needle);
    if (length > haystack.Size()) {
        return false;
    }
    for (size_t i = 0; i + length <= haystack.Size(); ++i) {
        if (memcmp(haystack.Data() + i, needle, length) == 0) {
            return true;
        }
    }
    return false;
}

[[nodiscard]] Result<CommandEncoder> MakeEncoder(NullDevice& device, AllocatorContext allocator,
                                                size_t arenaBytes = 8192) {
    CommandEncoder encoder;
    CommandEncoderDescriptor desc;
    desc.arenaCapacityBytes = arenaBytes;
    const Result<void> initialized = encoder.Initialize(device, allocator, desc);
    if (initialized.IsErr()) {
        return Result<CommandEncoder>::Failure(initialized.GetError());
    }
    return Result<CommandEncoder>::Success(std::move(encoder));
}

struct NullPipelineFixture {
    TextureHandle texture{};
    TextureViewHandle view{};
    ShaderModuleHandle vs{};
    ShaderModuleHandle fs{};
    PipelineLayoutHandle layout{};
    RenderPipelineHandle pipeline{};
};

[[nodiscard]] bool CreateFixture(NullDevice& device, NullPipelineFixture& fixture, u32 size = 32) {
    TextureDesc textureDesc = ColorTextureDesc(size, size, Format::RGBA8Unorm);
    const Result<TextureHandle> texture = device.CreateTexture(textureDesc);
    if (texture.IsErr()) return false;
    TextureViewDesc viewDesc;
    const Result<TextureViewHandle> view = device.CreateTextureView(texture.Value(), viewDesc);
    if (view.IsErr()) return false;
    const Result<ShaderModuleHandle> vs = device.CreateShaderModule(ShaderDesc(ShaderStage::Vertex));
    const Result<ShaderModuleHandle> fs = device.CreateShaderModule(ShaderDesc(ShaderStage::Fragment));
    if (vs.IsErr() || fs.IsErr()) return false;
    PipelineLayoutDesc layoutDesc;
    layoutDesc.layouts = Span<const BindGroupLayoutHandle>();
    const Result<PipelineLayoutHandle> layout = device.CreatePipelineLayout(layoutDesc);
    if (layout.IsErr()) return false;
    RenderPipelineDesc pipelineDesc;
    pipelineDesc.layout = layout.Value();
    pipelineDesc.vertexShader = vs.Value();
    pipelineDesc.fragmentShader = fs.Value();
    ColorTargetState color;
    color.format = Format::RGBA8Unorm;
    pipelineDesc.colorTargets = Span<const ColorTargetState>(&color, 1);
    const Result<RenderPipelineHandle> pipeline = device.CreateRenderPipeline(pipelineDesc);
    if (pipeline.IsErr()) return false;
    fixture.texture = texture.Value();
    fixture.view = view.Value();
    fixture.vs = vs.Value();
    fixture.fs = fs.Value();
    fixture.layout = layout.Value();
    fixture.pipeline = pipeline.Value();
    return true;
}

[[nodiscard]] String FilterOutFailureLines(AllocatorContext allocator, StringView trace) {
    String filtered(allocator);
    size_t start = 0;
    while (start < trace.Size()) {
        size_t end = start;
        while (end < trace.Size() && trace[end] != '\n') {
            ++end;
        }
        const StringView line = trace.Substr(start, end - start);
        if (!line.StartsWith(StringView("SubmissionFailed"))) {
            (void)filtered.TryAppend(line);
            (void)filtered.TryAppend(StringView("\n"));
        }
        start = end + 1;
    }
    return filtered;
}

void Null01CommandInterpretationAndTrace(TestContext& context) {
    TestAllocator allocator;
    {
        auto created = MakeDevice(allocator.Context());
        NOVA_CHECK(context, created.IsOk());
        if (created.IsErr()) return;
        Unique<NullDevice> device = std::move(created.Value());
        NullPipelineFixture fixture;
        NOVA_CHECK(context, CreateFixture(*device, fixture));
        if (!fixture.pipeline.IsValid()) return;
        RenderPassColorAttachment attachment;
        attachment.view = fixture.view;
        attachment.loadOp = LoadOp::Clear;
        attachment.storeOp = StoreOp::Store;
        attachment.clearValue = ColorF{0.0f, 0.25f, 0.5f, 1.0f};
        RenderPassDesc pass;
        pass.colorAttachments = Span<const RenderPassColorAttachment>(&attachment, 1);
        CommandEncoder encoder = std::move(MakeEncoder(*device, allocator.Context()).Value());
        NOVA_CHECK(context, encoder.BeginRenderPass(pass).IsOk());
        NOVA_CHECK(context, encoder.SetPipeline(fixture.pipeline).IsOk());
        NOVA_CHECK(context, encoder.Draw(3, 1, 0, 0).IsOk());
        NOVA_CHECK(context, encoder.EndRenderPass().IsOk());
        Result<CommandBuffer> buffer = encoder.Finish();
        NOVA_CHECK(context, buffer.IsOk());
        if (buffer.IsOk()) {
            const Result<SubmissionToken> token = device->Submit(buffer.Value());
            NOVA_CHECK(context, token.IsOk());
        }
        NOVA_CHECK(context, device->Stats().commandsEncoded == 4 &&
                                   device->Stats().renderPasses == 1 &&
                                   device->Stats().drawCalls == 1 &&
                                   device->Stats().submissionsSucceeded == 1);
        // Audit log records deterministic command order and submission token.
        bool sawSubmission = false;
        u64 commandCount = 0;
        const Span<const NullAuditEvent> audit = device->AuditLog();
        for (size_t i = 0; i < audit.Size(); ++i) {
            if (audit[i].op == NullAuditOp::SubmissionSucceeded && audit[i].a == 1) {
                sawSubmission = true;
            }
            if (audit[i].op == NullAuditOp::Command) {
                if (commandCount == 0) {
                    NOVA_CHECK(context, static_cast<CommandOp>(audit[i].a) == CommandOp::BeginRenderPass &&
                                               audit[i].b == 0);
                }
                if (commandCount == 2) {
                    NOVA_CHECK(context, static_cast<CommandOp>(audit[i].a) == CommandOp::Draw &&
                                               audit[i].b == 2);
                }
                ++commandCount;
            }
        }
        NOVA_CHECK(context, sawSubmission && commandCount == 4);
        String traceA(allocator.Context());
        NOVA_CHECK(context, device->FormatTrace(allocator.Context(), traceA).IsOk());
        NOVA_CHECK(context, ContainsText(traceA.View(), "DeviceCreated"));
        NOVA_CHECK(context, ContainsText(traceA.View(), "ResourceCreated kind=RenderPipeline"));
        NOVA_CHECK(context, ContainsText(traceA.View(), "SubmissionSucceeded a=1"));
        NOVA_CHECK(context, ContainsText(traceA.View(), "Command op=Draw index=2"));
        NOVA_CHECK(context, ContainsText(traceA.View(), "Command op=BeginRenderPass index=0"));

        // A second identical device produces an identical semantic trace.
        TestAllocator allocatorB;
        {
            auto createdB = MakeDevice(allocatorB.Context());
            NOVA_CHECK(context, createdB.IsOk());
            if (createdB.IsOk()) {
                Unique<NullDevice> deviceB = std::move(createdB.Value());
                NullPipelineFixture fixtureB;
                NOVA_CHECK(context, CreateFixture(*deviceB, fixtureB));
                if (fixtureB.pipeline.IsValid()) {
                    RenderPassColorAttachment attachmentB = attachment;
                    attachmentB.view = fixtureB.view;
                    RenderPassDesc passB;
                    passB.colorAttachments = Span<const RenderPassColorAttachment>(&attachmentB, 1);
                    CommandEncoder encoderB = std::move(MakeEncoder(*deviceB, allocatorB.Context()).Value());
                    NOVA_CHECK(context, encoderB.BeginRenderPass(passB).IsOk());
                    NOVA_CHECK(context, encoderB.SetPipeline(fixtureB.pipeline).IsOk());
                    NOVA_CHECK(context, encoderB.Draw(3, 1, 0, 0).IsOk());
                    NOVA_CHECK(context, encoderB.EndRenderPass().IsOk());
                    Result<CommandBuffer> bufferB = encoderB.Finish();
                    NOVA_CHECK(context, bufferB.IsOk() && deviceB->Submit(bufferB.Value()).IsOk());
                    String traceB(allocatorB.Context());
                    NOVA_CHECK(context, deviceB->FormatTrace(allocatorB.Context(), traceB).IsOk());
                    NOVA_CHECK(context, traceA.View() == traceB.View());
                }
            }
        }

        // Missing pipeline rejects draw with the command index.
        CommandEncoder missingPipeline = std::move(MakeEncoder(*device, allocator.Context()).Value());
        NOVA_CHECK(context, missingPipeline.BeginRenderPass(pass).IsOk());
        const u32 beforeDraw = missingPipeline.CommandCount();
        const Result<void> drawRejected = missingPipeline.Draw(3);
        NOVA_CHECK(context, drawRejected.IsErr() && drawRejected.Code() == ErrorCode::InvalidState &&
                                   drawRejected.GetError().position == beforeDraw + 1 &&
                                   missingPipeline.CommandCount() == beforeDraw);
        NOVA_CHECK(context, missingPipeline.EndRenderPass().IsOk());
        Result<CommandBuffer> emptyDraw = missingPipeline.Finish();
        NOVA_CHECK(context, emptyDraw.IsOk() && device->Submit(emptyDraw.Value()).IsOk());
        NOVA_CHECK(context, device->Stats().drawCalls == 1);

        // Pipeline/pass attachment mismatch is rejected at SetPipeline.
        ShaderModuleHandle vs = fixture.vs;
        ShaderModuleHandle fs = fixture.fs;
        PipelineLayoutHandle layout = fixture.layout;
        ColorTargetState srgb;
        srgb.format = Format::RGBA8Srgb;
        RenderPipelineDesc srgbDesc;
        srgbDesc.layout = layout;
        srgbDesc.vertexShader = vs;
        srgbDesc.fragmentShader = fs;
        srgbDesc.colorTargets = Span<const ColorTargetState>(&srgb, 1);
        const Result<RenderPipelineHandle> srgbPipeline = device->CreateRenderPipeline(srgbDesc);
        NOVA_CHECK(context, srgbPipeline.IsOk());
        if (srgbPipeline.IsOk()) {
            CommandEncoder mismatch = std::move(MakeEncoder(*device, allocator.Context()).Value());
            NOVA_CHECK(context, mismatch.BeginRenderPass(pass).IsOk());
            const Result<void> rejected = mismatch.SetPipeline(srgbPipeline.Value());
            NOVA_CHECK(context, rejected.IsErr() && rejected.Code() == ErrorCode::InvalidArgument &&
                                       rejected.GetError().position > 0);
            NOVA_CHECK(context, mismatch.CommandCount() == 1);
            NOVA_CHECK(context, mismatch.EndRenderPass().IsOk());
        }

        // Missing required bind group rejects draw.
        BindGroupLayoutDesc emptyLayoutDesc;
        emptyLayoutDesc.group = 0;
        const Result<BindGroupLayoutHandle> bindLayout = device->CreateBindGroupLayout(emptyLayoutDesc);
        NOVA_CHECK(context, bindLayout.IsOk());
        if (bindLayout.IsOk()) {
            const BindGroupLayoutHandle layouts[1] = {bindLayout.Value()};
            PipelineLayoutDesc groupedLayoutDesc;
            groupedLayoutDesc.layouts = Span<const BindGroupLayoutHandle>(layouts, 1);
            const Result<PipelineLayoutHandle> groupedLayout = device->CreatePipelineLayout(groupedLayoutDesc);
            BindGroupDesc emptyGroupDesc;
            emptyGroupDesc.layout = bindLayout.Value();
            emptyGroupDesc.entries = Span<const BindGroupEntry>();
            const Result<BindGroupHandle> emptyGroup = device->CreateBindGroup(emptyGroupDesc);
            NOVA_CHECK(context, groupedLayout.IsOk() && emptyGroup.IsOk());
            if (groupedLayout.IsOk() && emptyGroup.IsOk()) {
                RenderPipelineDesc groupedDesc;
                groupedDesc.layout = groupedLayout.Value();
                groupedDesc.vertexShader = vs;
                groupedDesc.fragmentShader = fs;
                ColorTargetState color;
                color.format = Format::RGBA8Unorm;
                groupedDesc.colorTargets = Span<const ColorTargetState>(&color, 1);
                const Result<RenderPipelineHandle> groupedPipeline =
                        device->CreateRenderPipeline(groupedDesc);
                NOVA_CHECK(context, groupedPipeline.IsOk());
                if (groupedPipeline.IsOk()) {
                    CommandEncoder bindEncoder = std::move(MakeEncoder(*device, allocator.Context()).Value());
                    NOVA_CHECK(context, bindEncoder.BeginRenderPass(pass).IsOk());
                    NOVA_CHECK(context, bindEncoder.SetPipeline(groupedPipeline.Value()).IsOk());
                    NOVA_CHECK(context, bindEncoder.Draw(3).Code() == ErrorCode::InvalidState);
                    NOVA_CHECK(context, bindEncoder.SetBindGroup(0, emptyGroup.Value()).IsOk());
                    NOVA_CHECK(context, bindEncoder.Draw(3).IsOk());
                    NOVA_CHECK(context, bindEncoder.EndRenderPass().IsOk());
                    Result<CommandBuffer> groupedBuffer = bindEncoder.Finish();
                    NOVA_CHECK(context, groupedBuffer.IsOk() &&
                                               device->Submit(groupedBuffer.Value()).IsOk());
                }
            }
        }

        // Barrier + copy commands produce comparable resource trace entries.
        BufferDesc copyDesc;
        copyDesc.usage = BufferUsage::CopySrc | BufferUsage::CopyDst;
        copyDesc.size = 32;
        const Result<BufferHandle> copySource = device->CreateBuffer(copyDesc);
        const Result<BufferHandle> copyDestination = device->CreateBuffer(copyDesc);
        NOVA_CHECK(context, copySource.IsOk() && copyDestination.IsOk());
        if (copySource.IsOk() && copyDestination.IsOk()) {
            CommandEncoder copyEncoder = std::move(MakeEncoder(*device, allocator.Context()).Value());
            NOVA_CHECK(context, copyEncoder.CopyBufferToBuffer(copySource.Value(), 0, copyDestination.Value(), 0, 16).IsOk());
            Barrier barrier;
            barrier.kind = ResourceKind::Buffer;
            barrier.handle = copySource.Value().value;
            barrier.bufferOffset = 0;
            barrier.bufferSize = 16;
            barrier.srcStageMask = PipelineStage::Transfer;
            barrier.srcAccessMask = AccessFlags::TransferWrite;
            barrier.dstStageMask = PipelineStage::FragmentShader;
            barrier.dstAccessMask = AccessFlags::UniformRead;
            NOVA_CHECK(context, copyEncoder.RecordBarriers(Span<const Barrier>(&barrier, 1)).IsOk());
            Result<CommandBuffer> copyBuffer = copyEncoder.Finish();
            NOVA_CHECK(context, copyBuffer.IsOk());
            if (copyBuffer.IsOk()) {
                const Result<SubmissionToken> token = device->Submit(copyBuffer.Value());
                NOVA_CHECK(context, token.IsOk());
                String traceCopy(allocator.Context());
                NOVA_CHECK(context, device->FormatTrace(allocator.Context(), traceCopy).IsOk());
                NOVA_CHECK(context, ContainsText(traceCopy.View(),
                                                 "Command op=CopyBufferToBuffer index=0"));
                NOVA_CHECK(context, ContainsText(traceCopy.View(), "BarrierRecorded kind=Buffer"));
            }
            NOVA_CHECK(context, device->Stats().copyCalls == 1 &&
                                       device->Stats().barriersRecorded == 1);
        }
    }
    NOVA_CHECK(context, allocator.ActiveBlocks() == 0);
}

void Null02InjectSubmitFailureAndRetry(TestContext& context) {
    TestAllocator allocatorA;
    TestAllocator allocatorB;
    String traceA;
    String traceB;
    u64 tokenA = 0;
    u64 tokenB = 0;
    NullStats statsA{};
    NullStats statsB{};
    {
        auto createdA = MakeDevice(allocatorA.Context());
        NOVA_CHECK(context, createdA.IsOk());
        if (createdA.IsErr()) return;
        Unique<NullDevice> deviceA = std::move(createdA.Value());
        BufferDesc copyDesc;
        copyDesc.usage = BufferUsage::CopySrc | BufferUsage::CopyDst;
        copyDesc.size = 32;
        const Result<BufferHandle> srcA = deviceA->CreateBuffer(copyDesc);
        const Result<BufferHandle> dstA = deviceA->CreateBuffer(copyDesc);
        NOVA_CHECK(context, srcA.IsOk() && dstA.IsOk());
        if (srcA.IsErr() || dstA.IsErr()) return;
        CommandEncoder encoderA = std::move(MakeEncoder(*deviceA, allocatorA.Context()).Value());
        NOVA_CHECK(context, encoderA.CopyBufferToBuffer(srcA.Value(), 0, dstA.Value(), 0, 16).IsOk());
        Result<CommandBuffer> bufferA = encoderA.Finish();
        NOVA_CHECK(context, bufferA.IsOk());
        if (bufferA.IsErr()) return;
        const Result<SubmissionToken> submittedA = deviceA->Submit(bufferA.Value());
        NOVA_CHECK(context, submittedA.IsOk());
        if (submittedA.IsOk()) tokenA = submittedA.Value().value;
        NOVA_CHECK(context, deviceA->WaitIdle().IsOk());
        statsA = deviceA->Stats();
        traceA = String(allocatorA.Context());
        NOVA_CHECK(context, deviceA->FormatTrace(allocatorA.Context(), traceA).IsOk());
        NOVA_CHECK(context, deviceA->Submit(bufferA.Value()).IsOk());

        // Fault device: inject one failure, verify no token/state publication, retry same buffer.
        auto createdB = MakeDevice(allocatorB.Context());
        NOVA_CHECK(context, createdB.IsOk());
        if (createdB.IsErr()) return;
        Unique<NullDevice> deviceB = std::move(createdB.Value());
        const Result<BufferHandle> srcB = deviceB->CreateBuffer(copyDesc);
        const Result<BufferHandle> dstB = deviceB->CreateBuffer(copyDesc);
        NOVA_CHECK(context, srcB.IsOk() && dstB.IsOk());
        if (srcB.IsErr() || dstB.IsErr()) return;
        CommandEncoder encoderB = std::move(MakeEncoder(*deviceB, allocatorB.Context()).Value());
        NOVA_CHECK(context, encoderB.CopyBufferToBuffer(srcB.Value(), 0, dstB.Value(), 0, 16).IsOk());
        Result<CommandBuffer> bufferB = encoderB.Finish();
        NOVA_CHECK(context, bufferB.IsOk());
        if (bufferB.IsErr()) return;
        deviceB->SimulateNextSubmitFailure(ErrorCode::InternalError);
        const Result<SubmissionToken> failed = deviceB->Submit(bufferB.Value());
        NOVA_CHECK(context, failed.IsErr() && failed.Code() == ErrorCode::InternalError);
        NOVA_CHECK(context, deviceB->LastSubmittedToken().value == 0);
        NOVA_CHECK(context, deviceB->Stats().submissionsFailed == 1 &&
                                   deviceB->Stats().submissionsSucceeded == 0);
        NOVA_CHECK(context, deviceB->GetBufferDesc(srcB.Value()).IsOk() &&
                                   deviceB->GetBufferDesc(dstB.Value()).IsOk());
        const Result<SubmissionToken> retried = deviceB->Submit(bufferB.Value());
        NOVA_CHECK(context, retried.IsOk());
        if (retried.IsOk()) tokenB = retried.Value().value;
        NOVA_CHECK(context, deviceB->Stats().submissionsSucceeded == 1 &&
                                   deviceB->Stats().submissionsFailed == 1);
        NOVA_CHECK(context, deviceB->WaitIdle().IsOk());
        statsB = deviceB->Stats();
        traceB = String(allocatorB.Context());
        NOVA_CHECK(context, deviceB->FormatTrace(allocatorB.Context(), traceB).IsOk());
        // Retry produced the same token and equivalent resource trace.
        NOVA_CHECK(context, tokenA == 1 && tokenB == 1);
        NOVA_CHECK(context, statsA.commandsEncoded == statsB.commandsEncoded &&
                                   statsA.copyCalls == statsB.copyCalls &&
                                   statsA.submissionsSucceeded == statsB.submissionsSucceeded &&
                                   statsA.resourcesCreated == statsB.resourcesCreated &&
                                   statsA.liveResources == statsB.liveResources);
        String filteredB = FilterOutFailureLines(allocatorB.Context(), traceB.View());
        NOVA_CHECK(context, FilterOutFailureLines(allocatorA.Context(), traceA.View()).View() ==
                                   filteredB.View());
        NOVA_CHECK(context, ContainsText(traceB.View(), "SubmissionFailed"));
    }
    {
        // A failed submission leaves candidate state uncommitted: undefined data is not readable.
        ResourceStateTracker tracker;
        const Result<void> initialized = tracker.Initialize(allocatorB.Context(), 16);
        NOVA_CHECK(context, initialized.IsOk() && tracker.RegisterBuffer(0x5001, 32).IsOk());
        const ResourceUse write =
                MakeBufferUse(0x5001, 0, 0, PipelineStage::Transfer, AccessFlags::TransferWrite,
                              ResourceLayout::Undefined, true, false, true, true);
        NOVA_CHECK(context, tracker.BeginScope(1).IsOk() && tracker.RecordUse(write).IsOk() &&
                                   tracker.EndScope().IsOk());
        tracker.AbortSubmission();
        const ResourceUse read =
                MakeBufferUse(0x5001, 0, 0, PipelineStage::VertexInput, AccessFlags::VertexBufferRead,
                              ResourceLayout::Undefined, false, true, false, false);
        NOVA_CHECK(context, tracker.BeginScope(2).IsOk() && tracker.RecordUse(read).IsOk());
        const Result<void> unreadable = tracker.EndScope();
        NOVA_CHECK(context, unreadable.IsErr() && unreadable.Code() == ErrorCode::InvalidState);
        tracker.AbortSubmission();
        NOVA_CHECK(context, tracker.IsBufferRangeValid(0x5001, 0, 0).IsOk() &&
                                   !tracker.IsBufferRangeValid(0x5001, 0, 0).Value());
        NOVA_CHECK(context, tracker.BeginScope(3).IsOk() && tracker.RecordUse(write).IsOk() &&
                                   tracker.EndScope().IsOk());
        tracker.CommitSubmission();
        NOVA_CHECK(context, tracker.BeginScope(4).IsOk() && tracker.RecordUse(read).IsOk() &&
                                   tracker.EndScope().IsOk());
        tracker.CommitSubmission();
        NOVA_CHECK(context, tracker.IsBufferRangeValid(0x5001, 0, 0).Value());
    }
    traceA.Release();
    traceB.Release();
    NOVA_CHECK(context, allocatorA.ActiveBlocks() == 0 && allocatorB.ActiveBlocks() == 0);
}

void Null03DestroyOrderAndReclaimErrors(TestContext& context) {
    TestAllocator allocator;
    {
        auto created = MakeDevice(allocator.Context());
        NOVA_CHECK(context, created.IsOk());
        if (created.IsErr()) return;
        Unique<NullDevice> device = std::move(created.Value());
        BufferDesc bufferDesc;
        bufferDesc.usage = BufferUsage::Vertex | BufferUsage::CopyDst;
        bufferDesc.size = 16;
        BufferDesc bufferDescB = bufferDesc;
        bufferDescB.size = 32;
        BufferDesc bufferDescC = bufferDesc;
        bufferDescC.size = 48;
        const Result<BufferHandle> a = device->CreateBuffer(bufferDesc);
        const Result<BufferHandle> b = device->CreateBuffer(bufferDescB);
        const Result<BufferHandle> c = device->CreateBuffer(bufferDescC);
        NOVA_CHECK(context, a.IsOk() && b.IsOk() && c.IsOk());
        if (a.IsErr() || b.IsErr() || c.IsErr()) return;
        TextureDesc textureDesc = ColorTextureDesc(8, 8, Format::RGBA8Unorm);
        const Result<TextureHandle> texture = device->CreateTexture(textureDesc);
        NOVA_CHECK(context, texture.IsOk());
        TextureViewHandle view;
        if (texture.IsOk()) {
            TextureViewDesc viewDesc;
            const Result<TextureViewHandle> createdView = device->CreateTextureView(texture.Value(), viewDesc);
            NOVA_CHECK(context, createdView.IsOk());
            if (createdView.IsOk()) view = createdView.Value();
        }
        SamplerDesc samplerDesc;
        const Result<SamplerHandle> sampler = device->CreateSampler(samplerDesc);
        NOVA_CHECK(context, sampler.IsOk());
        // Explicit destroy order A, C, B.
        NOVA_CHECK(context, device->DestroyBuffer(a.Value()).IsOk());
        NOVA_CHECK(context, device->DestroyBuffer(c.Value()).IsOk());
        NOVA_CHECK(context, device->DestroyBuffer(b.Value()).IsOk());
        auto findDestroyIndex = [&](ResourceKind kind, u64 handle) -> i64 {
            const Span<const NullAuditEvent> log = device->AuditLog();
            for (size_t i = 0; i < log.Size(); ++i) {
                if (log[i].op == NullAuditOp::ResourceDestroyed && log[i].kind == kind &&
                    log[i].handle == handle) {
                    return static_cast<i64>(i);
                }
            }
            return -1;
        };
        const i64 indexA = findDestroyIndex(ResourceKind::Buffer, a.Value().value);
        const i64 indexB = findDestroyIndex(ResourceKind::Buffer, b.Value().value);
        const i64 indexC = findDestroyIndex(ResourceKind::Buffer, c.Value().value);
        NOVA_CHECK(context, indexA >= 0 && indexB >= 0 && indexC >= 0 && indexA < indexC && indexC < indexB);
        // Duplicate reclaim reports InvalidHandle and records the first error.
        NOVA_CHECK(context, device->DestroyBuffer(b.Value()).Code() == ErrorCode::InvalidHandle);
        NOVA_CHECK(context, device->FirstError() == ErrorCode::InvalidHandle);
        NOVA_CHECK(context, StringView(device->FirstErrorOperation()) == StringView("Buffer"));
        NOVA_CHECK(context, device->DestroyBuffer(a.Value()).Code() == ErrorCode::InvalidHandle);
        NOVA_CHECK(context, device->FirstError() == ErrorCode::InvalidHandle);
        // Out-of-order dependency rejection does not change resource counts.
        if (texture.IsOk() && view.IsValid()) {
            NOVA_CHECK(context, device->DestroyTexture(texture.Value()).Code() == ErrorCode::InvalidState);
            NOVA_CHECK(context, device->DestroyTextureView(view).IsOk());
            NOVA_CHECK(context, device->DestroyTexture(texture.Value()).IsOk());
            NOVA_CHECK(context, device->DestroyTexture(texture.Value()).Code() == ErrorCode::InvalidHandle);
        }
        if (sampler.IsOk()) {
            NOVA_CHECK(context, device->DestroySampler(sampler.Value()).IsOk());
        }
        NOVA_CHECK(context, device->WaitIdle().IsOk());
        const NullStats& stats = device->Stats();
        NOVA_CHECK(context, stats.resourcesCreated == stats.resourcesDestroyed &&
                                   stats.liveResources == 0);
        NOVA_CHECK(context, device->LiveBufferCount() == 0 && device->LiveTextureCount() == 0 &&
                                   device->LiveTextureViewCount() == 0 && device->LiveSamplerCount() == 0 &&
                                   device->LiveShaderCount() == 0 && device->LiveBindGroupLayoutCount() == 0 &&
                                   device->LiveBindGroupCount() == 0 && device->LivePipelineLayoutCount() == 0 &&
                                   device->LiveRenderPipelineCount() == 0 && device->LiveFenceCount() == 0 &&
                                   device->LiveSwapchainCount() == 0);
        // Each destroyed resource appears exactly once in the audit log.
        const Span<const NullAuditEvent> log = device->AuditLog();
        u32 destroyedEvents = 0;
        for (size_t i = 0; i < log.Size(); ++i) {
            if (log[i].op == NullAuditOp::ResourceDestroyed) {
                ++destroyedEvents;
                for (size_t j = 0; j < i; ++j) {
                    if (log[j].op == NullAuditOp::ResourceDestroyed && log[j].kind == log[i].kind &&
                        log[j].handle == log[i].handle) {
                        NOVA_CHECK(context, false);
                    }
                }
            }
        }
        NOVA_CHECK(context, destroyedEvents == stats.resourcesDestroyed);

        // Fence-gated FIFO destruction order.
        const Result<BufferHandle> d = device->CreateBuffer(bufferDesc);
        const Result<BufferHandle> e = device->CreateBuffer(bufferDescB);
        NOVA_CHECK(context, d.IsOk() && e.IsOk());
        if (d.IsOk() && e.IsOk()) {
            CommandEncoder encoder = std::move(MakeEncoder(*device, allocator.Context()).Value());
            Result<CommandBuffer> empty = encoder.Finish();
            NOVA_CHECK(context, empty.IsOk());
            const Result<SubmissionToken> token = device->Submit(empty.Value());
            NOVA_CHECK(context, token.IsOk());
            NOVA_CHECK(context, device->DestroyBuffer(d.Value()).IsOk());
            NOVA_CHECK(context, device->DestroyBuffer(e.Value()).IsOk());
            NOVA_CHECK(context, device->PendingDeferredCount() == 2);
            NOVA_CHECK(context, device->DestroyBuffer(d.Value()).Code() == ErrorCode::InvalidHandle);
            NOVA_CHECK(context, device->FirstError() == ErrorCode::InvalidHandle);
            device->CompleteSubmissionsUpTo(token.Value().value);
            NOVA_CHECK(context, device->PendingDeferredCount() == 0);
            const i64 indexD = findDestroyIndex(ResourceKind::Buffer, d.Value().value);
            const i64 indexE = findDestroyIndex(ResourceKind::Buffer, e.Value().value);
            NOVA_CHECK(context, indexD >= 0 && indexE >= 0 && indexD < indexE);
            NOVA_CHECK(context, device->Stats().resourcesCreated == device->Stats().resourcesDestroyed &&
                                       device->Stats().liveResources == 0);
            NOVA_CHECK(context, device->DestroyResource(ResourceKind::Buffer, d.Value().value).Code() ==
                                       ErrorCode::InvalidHandle);
        }
        NOVA_CHECK(context, device->AuditCount() > 0);
    }
    NOVA_CHECK(context, allocator.ActiveBlocks() == 0);
}

} // namespace

void RunNullTests(TestContext& context) {
    RunCase(context, "NULL-01 command interpretation, missing pipeline/bind group and trace",
            Null01CommandInterpretationAndTrace);
    RunCase(context, "NULL-02 injected submit failure, retry equivalence and unreadable data",
            Null02InjectSubmitFailureAndRetry);
    RunCase(context, "NULL-03 destroy order, zero live counts and duplicate reclaim diagnostics",
            Null03DestroyOrderAndReclaimErrors);
}

} // namespace nova::rhi::test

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

void Null04InStreamBarriersAndZeroWritePreflight(TestContext& context) {
    TestAllocator allocator;
    {
        auto created = MakeDevice(allocator.Context());
        NOVA_CHECK(context, created.IsOk());
        if (created.IsErr()) {
            return;
        }
        Unique<NullDevice> device = std::move(created.Value());
        BufferDesc bufDesc;
        bufDesc.usage = BufferUsage::CopySrc | BufferUsage::CopyDst;
        bufDesc.size = 64;
        const Result<BufferHandle> src = device->CreateBuffer(bufDesc);
        const Result<BufferHandle> dst = device->CreateBuffer(bufDesc);
        TextureDesc texDesc;
        texDesc.format = Format::RGBA8Unorm;
        texDesc.extent = Extent3D{16, 16, 1};
        texDesc.usage = TextureUsage::ColorAttachment | TextureUsage::Sampled;
        const Result<TextureHandle> tex = device->CreateTexture(texDesc);
        NOVA_CHECK(context, src.IsOk() && dst.IsOk() && tex.IsOk());
        if (src.IsErr() || dst.IsErr() || tex.IsErr()) {
            return;
        }
        TextureViewDesc viewDesc;
        const Result<TextureViewHandle> view = device->CreateTextureView(tex.Value(), viewDesc);
        NOVA_CHECK(context, view.IsOk());
        if (view.IsErr()) {
            return;
        }

        Barrier b[3]{};
        b[0].kind = ResourceKind::Buffer;
        b[0].handle = src.Value().value;
        b[0].bufferSize = 64;
        b[1].kind = ResourceKind::Buffer;
        b[1].handle = dst.Value().value;
        b[1].bufferSize = 64;
        b[2].kind = ResourceKind::Texture;
        b[2].handle = tex.Value().value;
        b[2].newLayout = ResourceLayout::ColorAttachment;

        // 1. Positive in-stream barrier ordering proof in NullDevice::AuditLog:
        //    Pass1 -> Barriers(0,2) -> Copy -> Barriers(2,1) -> Pass2.
        RenderPassColorAttachment att;
        att.view = view.Value();
        att.loadOp = LoadOp::Clear;
        att.storeOp = StoreOp::Store;
        RenderPassDesc passDesc;
        passDesc.colorAttachments = Span<const RenderPassColorAttachment>(&att, 1);

        CommandEncoder enc = std::move(MakeEncoder(*device, allocator.Context()).Value());
        NOVA_CHECK(context, enc.BeginRenderPass(passDesc).IsOk());
        NOVA_CHECK(context, enc.EndRenderPass().IsOk());
        NOVA_CHECK(context, enc.RecordBarriers(Span<const Barrier>(b, 2)).IsOk());
        NOVA_CHECK(context, enc.CopyBufferToBuffer(src.Value(), 0, dst.Value(), 0, 16).IsOk());
        NOVA_CHECK(context, enc.RecordBarriers(Span<const Barrier>(b + 2, 1)).IsOk());
        NOVA_CHECK(context, enc.BeginRenderPass(passDesc).IsOk());
        NOVA_CHECK(context, enc.EndRenderPass().IsOk());
        Result<CommandBuffer> ordered = enc.Finish();
        NOVA_CHECK(context, ordered.IsOk());
        const Result<SubmissionToken> tok = device->Submit(ordered.Value());
        NOVA_CHECK(context, tok.IsOk() && tok.Value().value == 1u);

        // Inspect AuditLog order: EndRenderPass1 < Barrier(b0) < Barrier(b1) < Copy < Barrier(b2) < BeginRenderPass2.
        const Span<const NullAuditEvent> audit = device->AuditLog();
        i64 endPass1Idx = -1;
        i64 b0Idx = -1;
        i64 b1Idx = -1;
        i64 copyIdx = -1;
        i64 b2Idx = -1;
        i64 beginPass2Idx = -1;
        for (size_t i = 0; i < audit.Size(); ++i) {
            const NullAuditEvent& ev = audit[i];
            if (ev.op == NullAuditOp::Command && ev.a == static_cast<u64>(CommandOp::EndRenderPass) &&
                endPass1Idx < 0) {
                endPass1Idx = static_cast<i64>(i);
            } else if (ev.op == NullAuditOp::BarrierRecorded && ev.handle == b[0].handle && b0Idx < 0) {
                b0Idx = static_cast<i64>(i);
            } else if (ev.op == NullAuditOp::BarrierRecorded && ev.handle == b[1].handle && b1Idx < 0) {
                b1Idx = static_cast<i64>(i);
            } else if (ev.op == NullAuditOp::Command && ev.a == static_cast<u64>(CommandOp::CopyBufferToBuffer) &&
                       copyIdx < 0) {
                copyIdx = static_cast<i64>(i);
            } else if (ev.op == NullAuditOp::BarrierRecorded && ev.handle == b[2].handle && b2Idx < 0) {
                b2Idx = static_cast<i64>(i);
            } else if (ev.op == NullAuditOp::Command && ev.a == static_cast<u64>(CommandOp::BeginRenderPass) &&
                       b2Idx >= 0 && beginPass2Idx < 0) {
                beginPass2Idx = static_cast<i64>(i);
            }
        }
        NOVA_CHECK(context, endPass1Idx >= 0 && b0Idx > endPass1Idx && b1Idx > b0Idx && copyIdx > b1Idx &&
                                   b2Idx > copyIdx && beginPass2Idx > b2Idx);

        // Helper asserting zero device writes on rejected Submit.
        auto expectZeroWriteReject = [&](const CommandBuffer& badCb, ErrorCode expectedCode, u32 expectedPos) {
            const u64 subsOkBefore = device->Stats().submissionsSucceeded;
            const u64 cmdsBefore = device->Stats().commandsEncoded;
            const u64 barBefore = device->Stats().barriersRecorded;
            const u64 tokBefore = device->LastSubmittedToken().value;
            const Result<SubmissionToken> res = device->Submit(badCb);
            NOVA_CHECK(context, res.IsErr() && res.Code() == expectedCode);
            if (expectedPos != UINT32_MAX) {
                NOVA_CHECK(context, res.GetError().position == expectedPos);
            }
            NOVA_CHECK(context, device->Stats().submissionsSucceeded == subsOkBefore &&
                                       device->Stats().commandsEncoded == cmdsBefore &&
                                       device->Stats().barriersRecorded == barBefore &&
                                       device->LastSubmittedToken().value == tokBefore);
        };

        // Build a valid 2-record barrier baseline stream: Barriers(0,2) at 0, Barriers(2,1) at 64 (total 128B).
        CommandEncoder baseEnc = std::move(MakeEncoder(*device, allocator.Context()).Value());
        NOVA_CHECK(context, baseEnc.RecordBarriers(Span<const Barrier>(b, 2)).IsOk());
        NOVA_CHECK(context, baseEnc.RecordBarriers(Span<const Barrier>(b + 2, 1)).IsOk());
        Result<CommandBuffer> baseBuf = baseEnc.Finish();
        NOVA_CHECK(context, baseBuf.IsOk() && baseBuf.Value().Bytes().Size() == 128u);
        const u32 epoch = device->GetEpoch();

        // 2a. Unknown opcode at byte offset 64.
        {
            u8 mutated[128]{};
            memcpy(mutated, baseBuf.Value().Bytes().Data(), 128u);
            CommandRecordHeader hdr{};
            memcpy(&hdr, mutated + 64u, sizeof(hdr));
            hdr.op = 99u;
            memcpy(mutated + 64u, &hdr, sizeof(hdr));
            Result<CommandBuffer> syn = CommandBuffer::CreateSyntheticForTest(
                    allocator.Context(), Span<const u8>(mutated, 128u), baseBuf.Value().Barriers(),
                    baseBuf.Value().UsageSummary(), baseBuf.Value().ReferencedHandles(), 2u, epoch);
            NOVA_CHECK(context, syn.IsOk());
            expectZeroWriteReject(syn.Value(), ErrorCode::InvalidArgument, 64u);
        }

        // 2b. Non-zero header flags at byte offset 0.
        {
            u8 mutated[128]{};
            memcpy(mutated, baseBuf.Value().Bytes().Data(), 128u);
            CommandRecordHeader hdr{};
            memcpy(&hdr, mutated, sizeof(hdr));
            hdr.flags = 1u;
            memcpy(mutated, &hdr, sizeof(hdr));
            Result<CommandBuffer> syn = CommandBuffer::CreateSyntheticForTest(
                    allocator.Context(), Span<const u8>(mutated, 128u), baseBuf.Value().Barriers(),
                    baseBuf.Value().UsageSummary(), baseBuf.Value().ReferencedHandles(), 2u, epoch);
            NOVA_CHECK(context, syn.IsOk());
            expectZeroWriteReject(syn.Value(), ErrorCode::InvalidArgument, 0u);
        }

        // 2c. Bad payload length at byte offset 64.
        {
            u8 mutated[128]{};
            memcpy(mutated, baseBuf.Value().Bytes().Data(), 128u);
            CommandRecordHeader hdr{};
            memcpy(&hdr, mutated + 64u, sizeof(hdr));
            hdr.payloadSize = 12u;
            memcpy(mutated + 64u, &hdr, sizeof(hdr));
            Result<CommandBuffer> syn = CommandBuffer::CreateSyntheticForTest(
                    allocator.Context(), Span<const u8>(mutated, 128u), baseBuf.Value().Barriers(),
                    baseBuf.Value().UsageSummary(), baseBuf.Value().ReferencedHandles(), 2u, epoch);
            NOVA_CHECK(context, syn.IsOk());
            expectZeroWriteReject(syn.Value(), ErrorCode::InvalidArgument, 64u);
        }

        // 2d. Non-zero padding byte at byte offset 0.
        {
            u8 mutated[128]{};
            memcpy(mutated, baseBuf.Value().Bytes().Data(), 128u);
            mutated[63u] = 0x5Au;
            Result<CommandBuffer> syn = CommandBuffer::CreateSyntheticForTest(
                    allocator.Context(), Span<const u8>(mutated, 128u), baseBuf.Value().Barriers(),
                    baseBuf.Value().UsageSummary(), baseBuf.Value().ReferencedHandles(), 2u, epoch);
            NOVA_CHECK(context, syn.IsOk());
            expectZeroWriteReject(syn.Value(), ErrorCode::InvalidArgument, 0u);
        }

        // 2e. Truncated stream (100 bytes).
        {
            Result<CommandBuffer> syn = CommandBuffer::CreateSyntheticForTest(
                    allocator.Context(), Span<const u8>(baseBuf.Value().Bytes().Data(), 100u),
                    baseBuf.Value().Barriers(), baseBuf.Value().UsageSummary(), baseBuf.Value().ReferencedHandles(),
                    2u, epoch);
            NOVA_CHECK(context, syn.IsOk());
            expectZeroWriteReject(syn.Value(), ErrorCode::InvalidArgument, 64u);
        }

        // 2f. Bad barrier ranges on 3-entry barrier table: (1,1), (3,1), (2,0) at byte offset 64.
        const CommandBarriersPayload badRanges[3] = {{1u, 1u}, {3u, 1u}, {2u, 0u}};
        for (u32 r = 0; r < 3u; ++r) {
            u8 mutated[128]{};
            memcpy(mutated, baseBuf.Value().Bytes().Data(), 128u);
            memcpy(mutated + 64u + sizeof(CommandRecordHeader), &badRanges[r], sizeof(CommandBarriersPayload));
            Result<CommandBuffer> syn = CommandBuffer::CreateSyntheticForTest(
                    allocator.Context(), Span<const u8>(mutated, 128u), baseBuf.Value().Barriers(),
                    baseBuf.Value().UsageSummary(), baseBuf.Value().ReferencedHandles(), 2u, epoch);
            NOVA_CHECK(context, syn.IsOk());
            expectZeroWriteReject(syn.Value(), ErrorCode::InvalidArgument, 64u);
        }

        // 2g. Deleted 2nd barrier op -> unconsumed tail barrier at bytes.Size() == 64.
        {
            Result<CommandBuffer> syn = CommandBuffer::CreateSyntheticForTest(
                    allocator.Context(), Span<const u8>(baseBuf.Value().Bytes().Data(), 64u),
                    baseBuf.Value().Barriers(), baseBuf.Value().UsageSummary(), baseBuf.Value().ReferencedHandles(),
                    1u, epoch);
            NOVA_CHECK(context, syn.IsOk());
            expectZeroWriteReject(syn.Value(), ErrorCode::InvalidState, 64u);
        }

        // 2h. Wrong FormatVersion (99), epoch 0, and cross-epoch (epoch + 1).
        {
            Result<CommandBuffer> badVer = CommandBuffer::CreateSyntheticForTest(
                    allocator.Context(), baseBuf.Value().Bytes(), baseBuf.Value().Barriers(),
                    baseBuf.Value().UsageSummary(), baseBuf.Value().ReferencedHandles(), 2u, epoch, 99u);
            NOVA_CHECK(context, badVer.IsOk());
            expectZeroWriteReject(badVer.Value(), ErrorCode::UnsupportedPlatform, 0u);

            Result<CommandBuffer> zeroEpoch = CommandBuffer::CreateSyntheticForTest(
                    allocator.Context(), baseBuf.Value().Bytes(), baseBuf.Value().Barriers(),
                    baseBuf.Value().UsageSummary(), baseBuf.Value().ReferencedHandles(), 2u, 0u);
            NOVA_CHECK(context, zeroEpoch.IsOk());
            expectZeroWriteReject(zeroEpoch.Value(), ErrorCode::CrossContext, 0u);

            Result<CommandBuffer> crossEpoch = CommandBuffer::CreateSyntheticForTest(
                    allocator.Context(), baseBuf.Value().Bytes(), baseBuf.Value().Barriers(),
                    baseBuf.Value().UsageSummary(), baseBuf.Value().ReferencedHandles(), 2u, epoch + 1u);
            NOVA_CHECK(context, crossEpoch.IsOk());
            expectZeroWriteReject(crossEpoch.Value(), ErrorCode::CrossContext, 0u);
        }

        // 2i. Valid prefix + bad tail command (stale buffer handle on last CopyBufferToBuffer) -> zero device writes.
        {
            const Result<BufferHandle> tempBuf = device->CreateBuffer(bufDesc);
            NOVA_CHECK(context, tempBuf.IsOk());
            CommandEncoder tailEnc = std::move(MakeEncoder(*device, allocator.Context()).Value());
            NOVA_CHECK(context, tailEnc.CopyBufferToBuffer(src.Value(), 0, dst.Value(), 0, 16).IsOk());
            NOVA_CHECK(context, tailEnc.CopyBufferToBuffer(tempBuf.Value(), 0, dst.Value(), 16, 16).IsOk());
            Result<CommandBuffer> tailBuf = tailEnc.Finish();
            NOVA_CHECK(context, tailBuf.IsOk());
            NOVA_CHECK(context, device->DestroyBuffer(tempBuf.Value()).IsOk());
            expectZeroWriteReject(tailBuf.Value(), ErrorCode::InvalidHandle, UINT32_MAX);
            const PlannedSegmentDesc tail{&tailBuf.Value(), 0};
            SubmissionToken token{};
            const u64 beforeTail = device->LastSubmittedToken().value;
            const auto result = SubmitCommandSegments(
                    *device, Span<const PlannedSegmentDesc>(&tail, 1), Span<SubmissionToken>(&token, 1));
            NOVA_CHECK(context, !result.ok && result.error.code == ErrorCode::InvalidHandle &&
                                       result.errorByteOffset == 64 && result.errorCommandPosition == 2);
            NOVA_CHECK(context, !token.IsValid() && device->LastSubmittedToken().value == beforeTail);
        }
    }
    NOVA_CHECK(context, allocator.ActiveBlocks() == 0);
}

void Null05SegmentedSubmitPreflightAndPrefix(TestContext& context) {
    TestAllocator allocator;
    {
        auto created = MakeDevice(allocator.Context());
        NOVA_CHECK(context, created.IsOk());
        if (created.IsErr()) {
            return;
        }
        Unique<NullDevice> device = std::move(created.Value());
        BufferDesc bufDesc;
        bufDesc.usage = BufferUsage::CopySrc | BufferUsage::CopyDst;
        bufDesc.size = 64;
        const Result<BufferHandle> src = device->CreateBuffer(bufDesc);
        const Result<BufferHandle> dst = device->CreateBuffer(bufDesc);
        const Result<BufferHandle> staleTarget = device->CreateBuffer(bufDesc);
        NOVA_CHECK(context, src.IsOk() && dst.IsOk() && staleTarget.IsOk());
        if (src.IsErr() || dst.IsErr() || staleTarget.IsErr()) {
            return;
        }

        CommandEncoder enc1 = std::move(MakeEncoder(*device, allocator.Context()).Value());
        NOVA_CHECK(context, enc1.CopyBufferToBuffer(src.Value(), 0, dst.Value(), 0, 16).IsOk());
        Result<CommandBuffer> seg0 = enc1.Finish();

        CommandEncoder enc2 = std::move(MakeEncoder(*device, allocator.Context()).Value());
        NOVA_CHECK(context, enc2.CopyBufferToBuffer(src.Value(), 16, dst.Value(), 16, 16).IsOk());
        Result<CommandBuffer> seg1Valid = enc2.Finish();

        CommandEncoder enc3 = std::move(MakeEncoder(*device, allocator.Context()).Value());
        NOVA_CHECK(context, enc3.CopyBufferToBuffer(staleTarget.Value(), 0, dst.Value(), 32, 16).IsOk());
        Result<CommandBuffer> seg1Stale = enc3.Finish();
        NOVA_CHECK(context, seg0.IsOk() && seg1Valid.IsOk() && seg1Stale.IsOk());

        // 1. Bad 2nd segment (corrupted opcode at byte offset 0) => ZERO segments published, exact errorByteOffset.
        u8 badBytes[64]{};
        memcpy(badBytes, seg1Valid.Value().Bytes().Data(), 64u);
        CommandRecordHeader badHdr{};
        memcpy(&badHdr, badBytes, sizeof(badHdr));
        badHdr.op = 77u;
        memcpy(badBytes, &badHdr, sizeof(badHdr));
        Result<CommandBuffer> seg1Corrupt = CommandBuffer::CreateSyntheticForTest(
                allocator.Context(), Span<const u8>(badBytes, 64u), Span<const Barrier>(),
                seg1Valid.Value().UsageSummary(), seg1Valid.Value().ReferencedHandles(), 1u, device->GetEpoch());
        NOVA_CHECK(context, seg1Corrupt.IsOk());

        const PlannedSegmentDesc badPair[2] = {{&seg0.Value(), 0}, {&seg1Corrupt.Value(), 1}};
        SubmissionToken tokens[2]{};
        const SegmentedSubmitResult preflightFail = SubmitCommandSegments(
                *device, Span<const PlannedSegmentDesc>(badPair, 2), Span<SubmissionToken>(tokens, 2));
        NOVA_CHECK(context, !preflightFail.ok && preflightFail.publishedSegmentCount == 0u &&
                                   preflightFail.failedSegmentIndex == 1u && preflightFail.errorByteOffset == 0u &&
                                   preflightFail.error.code == ErrorCode::InvalidArgument);
        NOVA_CHECK(context, device->LastSubmittedToken().value == 0u && device->Stats().submissionsSucceeded == 0u);

        // A zero device epoch is not a wildcard, even for an otherwise well-formed stream.
        auto noEpoch = CommandBuffer::CreateSyntheticForTest(
                allocator.Context(), seg1Valid.Value().Bytes(), seg1Valid.Value().Barriers(),
                seg1Valid.Value().UsageSummary(), seg1Valid.Value().ReferencedHandles(), 1u, 0u);
        NOVA_CHECK(context, noEpoch.IsOk());
        if (noEpoch.IsOk()) {
            const PlannedSegmentDesc wrongEpoch[2] = {{&seg0.Value(), 0}, {&noEpoch.Value(), 1}};
            const auto rejected = SubmitCommandSegments(
                    *device, Span<const PlannedSegmentDesc>(wrongEpoch, 2), Span<SubmissionToken>(tokens, 2));
            NOVA_CHECK(context, !rejected.ok && rejected.error.code == ErrorCode::CrossContext &&
                                       rejected.failedSegmentIndex == 1 && rejected.publishedSegmentCount == 0);
            NOVA_CHECK(context, device->LastSubmittedToken().value == 0 && device->Stats().copyCalls == 0);
        }

        // 2. Invalidate the second segment only AFTER the first segment was published.
        BufferHandle doomed = staleTarget.Value();
        SegmentFaultInjection inject{};
        inject.context = &doomed;
        inject.beforeSubmit = [](IDevice& target, u32 index, void* data) {
            if (index == 1u) {
                (void)target.DestroyBuffer(*static_cast<BufferHandle*>(data));
            }
        };
        const PlannedSegmentDesc partialPair[2] = {{&seg0.Value(), 0}, {&seg1Stale.Value(), 1}};
        SubmissionToken partialTokens[2]{};
        const SegmentedSubmitResult partialFail = SubmitCommandSegments(
                *device, Span<const PlannedSegmentDesc>(partialPair, 2), Span<SubmissionToken>(partialTokens, 2), inject);
        NOVA_CHECK(context, !partialFail.ok && partialFail.publishedSegmentCount == 1u &&
                                   partialFail.failedSegmentIndex == 1u &&
                                   partialFail.error.code == ErrorCode::InvalidHandle &&
                                   partialTokens[0].value == 1u && partialTokens[1].value == 0u);
        NOVA_CHECK(context, device->LastSubmittedToken().value == 1u && device->Stats().submissionsSucceeded == 1u);

        // 3. The same stale input is now detectable at preflight. No prefix is published.
        const SegmentedSubmitResult stale = SubmitCommandSegments(
                *device, Span<const PlannedSegmentDesc>(partialPair, 2), Span<SubmissionToken>(tokens, 2));
        NOVA_CHECK(context, !stale.ok && stale.publishedSegmentCount == 0 && stale.failedSegmentIndex == 1 &&
                                   stale.error.code == ErrorCode::InvalidHandle && stale.errorByteOffset == 0);
        NOVA_CHECK(context, device->LastSubmittedToken().value == 1 && device->Stats().copyCalls == 1);

        // 4. Valid 2-segment submission publishes both in order.
        const PlannedSegmentDesc okPair[2] = {{&seg0.Value(), 0}, {&seg1Valid.Value(), 1}};
        SubmissionToken okTokens[2]{};
        const SegmentedSubmitResult okRes = SubmitCommandSegments(
                *device, Span<const PlannedSegmentDesc>(okPair, 2), Span<SubmissionToken>(okTokens, 2));
        NOVA_CHECK(context, okRes.ok && okRes.publishedSegmentCount == 2u && okTokens[0].value == 2u &&
                                   okTokens[1].value == 3u && device->LastSubmittedToken().value == 3u);
    }
    NOVA_CHECK(context, allocator.ActiveBlocks() == 0);
}

void Null07FrameRecovery(TestContext& context) {
    TestAllocator allocator;
    {
        auto created = MakeDevice(allocator.Context());
        NOVA_CHECK(context, created.IsOk());
        if (created.IsErr()) return;
        NullDevice& device = *created.Value();
        NullPipelineFixture fixture;
        NOVA_CHECK(context, CreateFixture(device, fixture));
        if (!fixture.view.IsValid()) return;
        auto record = [&](LoadOp op) -> Result<CommandBuffer> {
            RenderPassColorAttachment attachment;
            attachment.view = fixture.view;
            attachment.loadOp = op;
            attachment.storeOp = StoreOp::Store;
            RenderPassDesc pass;
            pass.colorAttachments = Span<const RenderPassColorAttachment>(&attachment, 1);
            CommandEncoder encoder = std::move(MakeEncoder(device, allocator.Context()).Value());
            NOVA_CHECK(context, encoder.BeginRenderPass(pass).IsOk());
            NOVA_CHECK(context, encoder.EndRenderPass().IsOk());
            return encoder.Finish();
        };
        auto failed = record(LoadOp::Clear);
        auto clear = record(LoadOp::Clear);
        auto load = record(LoadOp::Load);
        NOVA_CHECK(context, failed.IsOk() && clear.IsOk() && load.IsOk());
        if (failed.IsErr() || clear.IsErr() || load.IsErr()) return;
        device.SimulateNextSubmitPartialFailure(1u);
        NOVA_CHECK(context, device.Submit(failed.Value()).IsErr());
        NOVA_CHECK(context, device.IsResourceContentsInvalidated(ResourceKind::Texture, fixture.texture.value));

        // A rejected suffix must never restore the texture in committed state.
        const PlannedSegmentDesc rejected[] = {{&clear.Value(), 0}, {&failed.Value(), 1}};
        const PlannedSegmentDesc reversed[] = {{&load.Value(), 0}, {&clear.Value(), 1}};
        const PlannedSegmentDesc ordered[] = {{&clear.Value(), 0}, {&load.Value(), 1}};
        SubmissionToken tokens[2]{};
        auto submit = [&](const PlannedSegmentDesc* segments) {
            return SubmitCommandSegments(device, Span<const PlannedSegmentDesc>(segments, 2),
                                         Span<SubmissionToken>(tokens, 2));
        };
        const auto badSuffix = submit(rejected);
        NOVA_CHECK(context, !badSuffix.ok && badSuffix.failedSegmentIndex == 1u &&
                                   badSuffix.publishedSegmentCount == 0u);
        const auto earlyLoad = submit(reversed);
        NOVA_CHECK(context, !earlyLoad.ok && earlyLoad.failedSegmentIndex == 0u &&
                                   earlyLoad.error.code == ErrorCode::InvalidState &&
                                   earlyLoad.publishedSegmentCount == 0u);
        NOVA_CHECK(context, device.IsResourceContentsInvalidated(ResourceKind::Texture, fixture.texture.value) &&
                                   device.LastSubmittedToken().value == 0u);
        const auto retry = submit(ordered);
        NOVA_CHECK(context, retry.ok && retry.publishedSegmentCount == 2u &&
                                   tokens[0].value == 1u && tokens[1].value == 2u);
        NOVA_CHECK(context, !device.IsResourceContentsInvalidated(ResourceKind::Texture, fixture.texture.value) &&
                                   device.IsTextureSubresourceWritten(fixture.texture, 0u, 0u));
    }
    NOVA_CHECK(context, allocator.ActiveBlocks() == 0);
}

void Null08PlannedRecovery(TestContext& context) {
    TestAllocator allocator;
    {
        auto created = MakeDevice(allocator.Context());
        NOVA_CHECK(context, created.IsOk());
        if (created.IsErr()) return;
        NullDevice& device = *created.Value();
        BufferDesc desc;
        desc.usage = BufferUsage::CopySrc | BufferUsage::CopyDst;
        desc.size = 64;
        const auto src = device.CreateBuffer(desc);
        const auto dst = device.CreateBuffer(desc);
        NOVA_CHECK(context, src.IsOk() && dst.IsOk());
        if (src.IsErr() || dst.IsErr()) return;
        auto copy = [&](BufferHandle from, BufferHandle to) {
            CommandEncoder encoder = std::move(MakeEncoder(device, allocator.Context()).Value());
            NOVA_CHECK(context, encoder.CopyBufferToBuffer(from, 0, to, 0, desc.size).IsOk());
            return encoder.Finish();
        };
        auto failed = copy(dst.Value(), src.Value());
        auto read = copy(src.Value(), dst.Value());
        auto readAgain = copy(src.Value(), dst.Value());
        NOVA_CHECK(context, failed.IsOk() && read.IsOk() && readAgain.IsOk());
        if (failed.IsErr() || read.IsErr() || readAgain.IsErr()) return;
        device.SimulateNextSubmitPartialFailure(1u);
        NOVA_CHECK(context, device.Submit(failed.Value()).IsErr());
        NOVA_CHECK(context, device.IsResourceContentsInvalidated(ResourceKind::Buffer, src.Value().value));

        PlannedUploadDesc upload;
        upload.handleRaw = src.Value().value;
        upload.byteSize = desc.size;
        upload.segmentIndex = 1u;
        const PlannedSegmentDesc segments[] = {{&read.Value(), 0}, {&readAgain.Value(), 1}};
        FramePreflightRequest request;
        request.expectedEpoch = device.GetEpoch();
        request.segments = Span<const PlannedSegmentDesc>(segments, 2);
        request.uploads = Span<const PlannedUploadDesc>(&upload, 1);
        const auto late = device.PreflightFrame(request);
        NOVA_CHECK(context, late.IsOk() && !late.Value().ok && late.Value().firstError.segmentIndex == 0u);
        upload.segmentIndex = 0u;
        upload.byteSize = 32u;
        const auto partial = device.PreflightFrame(request);
        NOVA_CHECK(context, partial.IsOk() && !partial.Value().ok && partial.Value().firstError.segmentIndex == 0u);
        upload.byteSize = desc.size;
        const auto ready = device.PreflightFrame(request);
        NOVA_CHECK(context, ready.IsOk() && ready.Value().ok);
        if (ready.IsErr() || !ready.Value().ok) return;
        NOVA_CHECK(context, device.IsResourceContentsInvalidated(ResourceKind::Buffer, src.Value().value) &&
                                   device.LastSubmittedToken().value == 0u);
        u8 data[64]{};
        NOVA_CHECK(context, device.WriteBuffer(src.Value(), 0, Span<const u8>(data, sizeof(data))).IsOk());
        NOVA_CHECK(context, device.Submit(read.Value()).IsOk());
        NOVA_CHECK(context, device.Submit(readAgain.Value()).IsOk());
        device.ReleasePreflightReservation(ready.Value().reservationId);
        NOVA_CHECK(context, device.IsBufferRangeWritten(dst.Value(), 0, sizeof(data)));
    }
    NOVA_CHECK(context, allocator.ActiveBlocks() == 0);
}

void Null06CopyValidityNoLaundering(TestContext& context) {
    TestAllocator allocator;
    {
        auto devRes = MakeDevice(allocator.Context());
        NOVA_CHECK(context, devRes.IsOk());
        if (devRes.IsErr()) {
            return;
        }
        Unique<NullDevice> deviceHolder = std::move(devRes.Value());
        auto& device = *deviceHolder;

        BufferDesc bufDesc{};
        bufDesc.size = 4096u;
        bufDesc.usage = BufferUsage::CopySrc | BufferUsage::CopyDst | BufferUsage::Vertex;
        auto srcBuf = device.CreateBuffer(bufDesc);
        auto dstBuf = device.CreateBuffer(bufDesc);
        auto cleanSrcBuf = device.CreateBuffer(bufDesc);
        NOVA_CHECK(context, srcBuf.IsOk() && dstBuf.IsOk() && cleanSrcBuf.IsOk());
        if (srcBuf.IsErr() || dstBuf.IsErr() || cleanSrcBuf.IsErr()) {
            return;
        }

        // 1. Write only 48 bytes into srcBuf, then copy 96 bytes into dstBuf.
        // dstBuf must only report [0, 48) valid, never [0, 96).
        u8 payload48[48]{};
        for (u32 i = 0u; i < 48u; ++i) {
            payload48[i] = static_cast<u8>(i + 1u);
        }
        NOVA_CHECK(context, device.WriteBuffer(srcBuf.Value(), 0u, Span<const u8>(payload48, 48u)).IsOk());
        NOVA_CHECK(context, device.IsBufferRangeWritten(srcBuf.Value(), 0u, 48u));
        NOVA_CHECK(context, !device.IsBufferRangeWritten(srcBuf.Value(), 0u, 96u));

        {
            CommandEncoder enc{};
            NOVA_CHECK(context, enc.Initialize(device, allocator.Context(), {}).IsOk());
            NOVA_CHECK(context, enc.CopyBufferToBuffer(srcBuf.Value(), 0u, dstBuf.Value(), 0u, 96u).IsOk());
            auto cb = enc.Finish();
            NOVA_CHECK(context, cb.IsOk());
            if (cb.IsOk()) {
                NOVA_CHECK(context, device.Submit(cb.Value()).IsOk());
            }
        }
        NOVA_CHECK(context, device.IsBufferRangeWritten(dstBuf.Value(), 0u, 48u));
        NOVA_CHECK(context, !device.IsBufferRangeWritten(dstBuf.Value(), 0u, 96u));
        NOVA_CHECK(context, !device.IsBufferRangeWritten(dstBuf.Value(), 48u, 48u));

        // 2. Copying an uninitialized source over dstBuf[0..48) must erase dstBuf's prior valid bytes.
        {
            CommandEncoder enc{};
            NOVA_CHECK(context, enc.Initialize(device, allocator.Context(), {}).IsOk());
            NOVA_CHECK(context, enc.CopyBufferToBuffer(cleanSrcBuf.Value(), 0u, dstBuf.Value(), 0u, 32u).IsOk());
            auto cb = enc.Finish();
            NOVA_CHECK(context, cb.IsOk());
            if (cb.IsOk()) {
                NOVA_CHECK(context, device.Submit(cb.Value()).IsOk());
            }
        }
        NOVA_CHECK(context, !device.IsBufferRangeWritten(dstBuf.Value(), 0u, 32u));
        NOVA_CHECK(context, device.IsBufferRangeWritten(dstBuf.Value(), 32u, 16u));

        // 3. Complete writing [48..96) in srcBuf, then copy 96 bytes into dstBuf -> full [0..96) is valid.
        NOVA_CHECK(context, device.WriteBuffer(srcBuf.Value(), 48u, Span<const u8>(payload48, 48u)).IsOk());
        {
            CommandEncoder enc{};
            NOVA_CHECK(context, enc.Initialize(device, allocator.Context(), {}).IsOk());
            NOVA_CHECK(context, enc.CopyBufferToBuffer(srcBuf.Value(), 0u, dstBuf.Value(), 0u, 96u).IsOk());
            auto cb = enc.Finish();
            NOVA_CHECK(context, cb.IsOk());
            if (cb.IsOk()) {
                NOVA_CHECK(context, device.Submit(cb.Value()).IsOk());
            }
        }
        NOVA_CHECK(context, device.IsBufferRangeWritten(dstBuf.Value(), 0u, 96u));

        // 4. CopyBufferToTexture from partially-written staging buffer must NOT mark texture valid.
        TextureDesc texDesc{};
        texDesc.extent = Extent3D{4u, 4u, 1u};
        texDesc.format = Format::RGBA8Unorm;
        texDesc.usage = TextureUsage::CopyDst | TextureUsage::Sampled;
        auto tex = device.CreateTexture(texDesc);
        NOVA_CHECK(context, tex.IsOk());
        if (tex.IsOk()) {
            // 4x4 RGBA8 requires 64 bytes; cleanSrcBuf has 0 bytes written, srcBuf at offset 64 has only 32 bytes.
            {
                BufferTextureCopy c{};
                c.buffer = srcBuf.Value();
                c.bufferOffset = 64u;
                c.bytesPerRow = 16u;
                c.rowsPerImage = 4u;
                c.texture = tex.Value();
                c.mipLevel = 0u;
                c.arrayLayer = 0u;
                c.origin = Origin3D{0u, 0u, 0u};
                c.extent = Extent3D{4u, 4u, 1u};
                CommandEncoder enc{};
                NOVA_CHECK(context, enc.Initialize(device, allocator.Context(), {}).IsOk());
                NOVA_CHECK(context, enc.CopyBufferToTexture(c).IsOk());
                auto cb = enc.Finish();
                NOVA_CHECK(context, cb.IsOk());
                if (cb.IsOk()) {
                    NOVA_CHECK(context, device.Submit(cb.Value()).IsOk());
                }
            }
            NOVA_CHECK(context, !device.IsTextureSubresourceWritten(tex.Value(), 0u, 0u, TextureAspect::Color));

            // Copy from fully valid [0..64) of srcBuf -> texture becomes valid.
            {
                BufferTextureCopy c{};
                c.buffer = srcBuf.Value();
                c.bufferOffset = 0u;
                c.bytesPerRow = 16u;
                c.rowsPerImage = 4u;
                c.texture = tex.Value();
                c.mipLevel = 0u;
                c.arrayLayer = 0u;
                c.origin = Origin3D{0u, 0u, 0u};
                c.extent = Extent3D{4u, 4u, 1u};
                CommandEncoder enc{};
                NOVA_CHECK(context, enc.Initialize(device, allocator.Context(), {}).IsOk());
                NOVA_CHECK(context, enc.CopyBufferToTexture(c).IsOk());
                auto cb = enc.Finish();
                NOVA_CHECK(context, cb.IsOk());
                if (cb.IsOk()) {
                    NOVA_CHECK(context, device.Submit(cb.Value()).IsOk());
                }
            }
            NOVA_CHECK(context, device.IsTextureSubresourceWritten(tex.Value(), 0u, 0u, TextureAspect::Color));

            // Overwrite sub-region with uninitialized cleanSrcBuf -> full subresource no longer valid.
            {
                BufferTextureCopy c{};
                c.buffer = cleanSrcBuf.Value();
                c.bufferOffset = 0u;
                c.bytesPerRow = 8u;
                c.rowsPerImage = 2u;
                c.texture = tex.Value();
                c.mipLevel = 0u;
                c.arrayLayer = 0u;
                c.origin = Origin3D{0u, 0u, 0u};
                c.extent = Extent3D{2u, 2u, 1u};
                CommandEncoder enc{};
                NOVA_CHECK(context, enc.Initialize(device, allocator.Context(), {}).IsOk());
                NOVA_CHECK(context, enc.CopyBufferToTexture(c).IsOk());
                auto cb = enc.Finish();
                NOVA_CHECK(context, cb.IsOk());
                if (cb.IsOk()) {
                    NOVA_CHECK(context, device.Submit(cb.Value()).IsOk());
                }
            }
            NOVA_CHECK(context, !device.IsTextureSubresourceWritten(tex.Value(), 0u, 0u, TextureAspect::Color));
            NOVA_CHECK(context, !device.IsTextureRegionWritten(tex.Value(), 0u, 0u, TextureAspect::Color,
                                                               Origin3D{0u, 0u, 0u}, Extent3D{2u, 2u, 1u}));
            NOVA_CHECK(context, device.IsTextureRegionWritten(tex.Value(), 0u, 0u, TextureAspect::Color,
                                                              Origin3D{2u, 0u, 0u}, Extent3D{2u, 4u, 1u}));
            (void)device.DestroyTexture(tex.Value());
        }

        (void)device.DestroyBuffer(srcBuf.Value());
        (void)device.DestroyBuffer(dstBuf.Value());
        (void)device.DestroyBuffer(cleanSrcBuf.Value());
    }
    NOVA_CHECK(context, allocator.ActiveBlocks() == 0);
}

// Stop at the first invalid setup result before accessing its Value().
#define REQUIRE_RETIRE(expr) do { \
    const bool passed = static_cast<bool>(expr); \
    context.Check(passed, #expr, __FILE__, __LINE__); \
    if (!passed) return false; \
} while (false)

bool SubmitRetirementCopy(TestContext& context, DeviceBase& d, AllocatorContext a, BufferHandle src, BufferHandle dst, SubmissionToken& token) {
    CommandEncoder e;
    CommandEncoderDescriptor desc{};
    desc.arenaCapacityBytes = 8192u;
    REQUIRE_RETIRE(e.Initialize(d, a, desc));
    REQUIRE_RETIRE(e.CopyBufferToBuffer(src, 0, dst, 0, 16));
    auto command = e.Finish();
    REQUIRE_RETIRE(command);
    auto submitted = d.Submit(command.Value());
    REQUIRE_RETIRE(submitted);
    token = submitted.Value();
    return true;
}

bool ExerciseTextureRetirement(TestContext& context, AllocatorContext a, bool lose, bool offscreen) {
    DeviceDesc desc{};
    desc.backend = BackendType::Null;
    desc.uploadRingBytes = 4096u;
    auto dev = NullDevice::Create(a, desc);
    REQUIRE_RETIRE(dev);
    auto& d = *dev.Value();
    TextureDesc td{};
    td.extent = {4u, 4u, 1u};
    td.format = Format::RGBA8Unorm;
    td.usage = TextureUsage::Sampled | TextureUsage::CopyDst;
    if (offscreen) td.usage = td.usage | TextureUsage::ColorAttachment;
    auto tex = d.CreateTexture(td);
    REQUIRE_RETIRE(tex);
    const auto t = tex.Value();
    const auto retire = [&](TextureViewHandle view) {
        return offscreen ? d.RetireOffscreenTexture(t, view) : d.RetireTexture(t, view);
    };
    if (!offscreen) {
        REQUIRE_RETIRE(d.RetireOffscreenTexture(t).Code() == ErrorCode::InvalidArgument);
    }
    auto attachment = td;
    attachment.usage = TextureUsage::Sampled | TextureUsage::ColorAttachment;
    const auto borrowed = d.CreateTexture(attachment);
    REQUIRE_RETIRE(borrowed);
    REQUIRE_RETIRE(d.RetireTexture(borrowed.Value()).Code() == ErrorCode::InvalidArgument);
    const auto wrongView = d.CreateTextureView(borrowed.Value(), {});
    REQUIRE_RETIRE(wrongView);
    REQUIRE_RETIRE(retire(wrongView.Value()).Code() == ErrorCode::InvalidArgument);
    REQUIRE_RETIRE(d.DestroyTextureView(wrongView.Value()));
    REQUIRE_RETIRE(d.DestroyTexture(borrowed.Value()));
    const auto destroyed = d.Stats().resourcesDestroyed;
    auto own = d.CreateTextureView(t, {});
    auto external = d.CreateTextureView(t, {});
    REQUIRE_RETIRE(own && external);
    REQUIRE_RETIRE(d.DestroyTexture(t).Code() == ErrorCode::InvalidState);
    BufferDesc bd{};
    bd.size = 32u;
    bd.usage = BufferUsage::CopySrc | BufferUsage::CopyDst;
    BufferHandle fill[256]{};
    for (auto& item : fill) {
        const auto result = d.CreateBuffer(bd);
        REQUIRE_RETIRE(result);
        item = result.Value();
    }
    const auto src = d.CreateBuffer(bd);
    const auto dst = d.CreateBuffer(bd);
    REQUIRE_RETIRE(src && dst);
    SubmissionToken first{}, second{};
    REQUIRE_RETIRE(SubmitRetirementCopy(context, d, a, src.Value(), dst.Value(), first));
    for (auto item : fill) REQUIRE_RETIRE(d.DestroyBuffer(item));
    REQUIRE_RETIRE(d.PendingDeferredCount() == 256u);
    REQUIRE_RETIRE(SubmitRetirementCopy(context, d, a, src.Value(), dst.Value(), second));
    REQUIRE_RETIRE(first.value < second.value && !d.IsComplete(first));
    // The queue is full. Transferred objects still have records, but a previously
    // encoded command cannot publish new work or mark their contents written.
    CommandEncoder encoder;
    REQUIRE_RETIRE(encoder.Initialize(d, a, {}));
    if (offscreen) {
        RenderPassColorAttachment color{};
        color.view = own.Value();
        color.loadOp = LoadOp::Clear;
        color.storeOp = StoreOp::Store;
        RenderPassDesc pass{};
        pass.colorAttachments = {&color, 1u};
        REQUIRE_RETIRE(encoder.BeginRenderPass(pass) && encoder.EndRenderPass());
    } else {
        BufferTextureCopy copy{};
        copy.buffer = src.Value();
        copy.texture = t;
        copy.bytesPerRow = 16;
        copy.rowsPerImage = 2;
        copy.extent = {4u, 2u, 1u};
        REQUIRE_RETIRE(encoder.CopyBufferToTexture(copy));
    }
    const auto command = encoder.Finish();
    REQUIRE_RETIRE(command);
    PlannedSegmentDesc segment{&command.Value(), 7u};
    FramePreflightRequest request{};
    request.expectedEpoch = d.GetEpoch();
    request.segments = {&segment, 1u};
    const auto valid = d.PreflightFrame(request);
    REQUIRE_RETIRE(valid && valid.Value().ok);
    d.ReleasePreflightReservation(valid.Value().reservationId);
    REQUIRE_RETIRE(retire(own.Value()));
    const auto stale = d.PreflightFrame(request);
    REQUIRE_RETIRE(stale && !stale.Value().ok && stale.Value().firstError.code == ErrorCode::InvalidState);
    REQUIRE_RETIRE(d.Submit(command.Value()).Code() == ErrorCode::InvalidState);
    PlannedUploadDesc upload{};
    upload.kind = ResourceKind::Texture;
    upload.handleRaw = t.value;
    upload.uploadIndex = 7u;
    upload.bytesPerRow = 16;
    upload.rowsPerImage = 2;
    upload.extent = {4u, 2u, 1u};
    request.uploads = {&upload, 1u};
    const auto late = d.PreflightFrame(request);
    REQUIRE_RETIRE(late && !late.Value().ok && late.Value().firstError.code == ErrorCode::InvalidState &&
                   late.Value().firstError.uploadIndex == 7u && late.Value().firstError.resourceHandle == t.value);
    REQUIRE_RETIRE(d.LastSubmittedToken().value == second.value &&
                   !d.IsTextureRegionWritten(t, 0, 0, TextureAspect::Color, {}, upload.extent));
    auto s = d.TextureRetirements();
    REQUIRE_RETIRE(s.pendingTextures == 1u && s.pendingViews == 1u && s.queueFullRetries > 0u);
    REQUIRE_RETIRE(retire(own.Value()).Code() == ErrorCode::InvalidState);
    REQUIRE_RETIRE(d.DestroyTextureView(own.Value()).Code() == ErrorCode::InvalidState);
    REQUIRE_RETIRE(d.DestroyTexture(t).Code() == ErrorCode::InvalidState);
    REQUIRE_RETIRE(d.CreateTextureView(t, {}).Code() == ErrorCode::InvalidState);
    d.CollectGarbage();
    REQUIRE_RETIRE(d.PendingDeferredCount() == 256u && d.Stats().resourcesDestroyed - destroyed == 0u);
    if (lose) {
        d.SimulateDeviceLost();
        REQUIRE_RETIRE(d.IsLost());
        s = d.TextureRetirements();
        REQUIRE_RETIRE(s.pendingTextures == 0u && s.pendingViews == 0u);
        REQUIRE_RETIRE(s.abandonedTextures == 1u && s.abandonedViews == 1u);
        REQUIRE_RETIRE(s.reclaimedTextures == 0u && s.reclaimedViews == 0u);
        auto next = NullDevice::Create(a, desc);
        REQUIRE_RETIRE(next && next.Value()->GetEpoch() != d.GetEpoch());
        REQUIRE_RETIRE(next.Value()->GetTextureDesc(t).Code() == ErrorCode::CrossContext);
        REQUIRE_RETIRE(next.Value()->TextureRetirements().pendingTextures == 0u);
        return true;
    }
    d.CompleteSubmissionsUpTo(first.value);
    d.CollectGarbage();
    s = d.TextureRetirements();
    REQUIRE_RETIRE(s.pendingViews == 0u && s.pendingTextures == 1u);
    REQUIRE_RETIRE(s.reclaimedViews == 1u && !d.IsComplete(second));
    REQUIRE_RETIRE(d.Stats().resourcesDestroyed - destroyed == 256u);
    REQUIRE_RETIRE(d.GetTextureViewTexture(external.Value()));
    REQUIRE_RETIRE(d.DestroyTextureView(external.Value()));
    d.CollectGarbage();
    REQUIRE_RETIRE(d.Stats().resourcesDestroyed - destroyed == 256u);
    REQUIRE_RETIRE(d.PendingDeferredCount() == 3u);
    d.CompleteSubmissionsUpTo(second.value);
    d.CollectGarbage();
    s = d.TextureRetirements();
    REQUIRE_RETIRE(s.pendingTextures == 0u && s.reclaimedTextures == 1u && s.reclaimedViews == 1u);
    REQUIRE_RETIRE(s.abandonedTextures == 0u && s.abandonedViews == 0u);
    REQUIRE_RETIRE(d.PendingDeferredCount() == 0u && d.Stats().resourcesDestroyed - destroyed == 259u);
    REQUIRE_RETIRE(d.GetTextureDesc(t).IsErr());
    REQUIRE_RETIRE(d.DestroyBuffer(src.Value()) && d.DestroyBuffer(dst.Value()));
    REQUIRE_RETIRE(d.WaitIdle());
    REQUIRE_RETIRE(d.Stats().liveResources == 0u);
    return true;
}

#if NOVA_RHI_ENABLE_SWAPCHAIN
// Simulate an allocation failure after part of the image set is materialized.
// No image has been published, so no callback may wait for unrelated GPU work.
class SwapchainAllocationDevice final : public DeviceBase {
public:
    SwapchainAllocationDevice(AllocatorContext allocator, const DeviceDesc& desc) noexcept
        : DeviceBase(allocator, NullDevice::NullCaps(), desc) {}

    [[nodiscard]] Result<TextureHandle> CreateTexture(const TextureDesc& desc) override {
        if (failTexture != 0u && --failTexture == 0u) {
            return Result<TextureHandle>::Failure(MakeError(ErrorCode::OutOfMemory, "swapchain test texture"));
        }
        return DeviceBase::CreateTexture(desc);
    }

    [[nodiscard]] Result<TextureViewHandle> CreateTextureView(TextureHandle texture,
                                                            const TextureViewDesc& desc) override {
        if (failView != 0u && --failView == 0u) {
            return Result<TextureViewHandle>::Failure(MakeError(ErrorCode::OutOfMemory, "swapchain test view"));
        }
        return DeviceBase::CreateTextureView(texture, desc);
    }

    void OnBackendDestroy(ResourceKind kind, u64, u64) noexcept override {
        if (kind == ResourceKind::Texture) ++texturesDestroyed;
        if (kind == ResourceKind::TextureView) ++viewsDestroyed;
    }

    u32 failTexture = 0u;
    u32 failView = 0u;
    u32 texturesDestroyed = 0u;
    u32 viewsDestroyed = 0u;
};

bool ExerciseSwapchainRollback(TestContext& context, AllocatorContext allocator, u32 fillCount) {
    DeviceDesc deviceDesc{};
    deviceDesc.backend = BackendType::Null;
    deviceDesc.uploadRingBytes = 4096u;
    NullSurface surface(Extent2D{80u, 60u}, Format::RGBA8Unorm);
    SwapchainAllocationDevice device(allocator, deviceDesc);
    REQUIRE_RETIRE(device.IsInitialized());
    SwapchainDesc desc{};
    desc.surface = &surface;
    desc.imageCount = 3u;
    desc.format = Format::RGBA8Unorm;

    BufferDesc bufferDesc{};
    bufferDesc.size = 32u;
    bufferDesc.usage = BufferUsage::CopySrc | BufferUsage::CopyDst;
    const auto src = device.CreateBuffer(bufferDesc);
    const auto dst = device.CreateBuffer(bufferDesc);
    REQUIRE_RETIRE(src && dst);
    SubmissionToken token{};
    REQUIRE_RETIRE(SubmitRetirementCopy(context, device, allocator, src.Value(), dst.Value(), token));
    for (u32 i = 0; i < fillCount; ++i) {
        const auto buffer = device.CreateBuffer(bufferDesc);
        REQUIRE_RETIRE(buffer && device.DestroyBuffer(buffer.Value()));
    }
    REQUIRE_RETIRE(device.PendingDeferredCount() == fillCount);

    for (u32 pass = 1u; pass <= 3u; ++pass) {
        device.failTexture = 2u;
        REQUIRE_RETIRE(device.CreateSwapchain(desc).Code() == ErrorCode::OutOfMemory);
        REQUIRE_RETIRE(device.LiveTextureCount() == 0u && device.LiveTextureViewCount() == 0u);
        device.failView = 3u;
        REQUIRE_RETIRE(device.CreateSwapchain(desc).Code() == ErrorCode::OutOfMemory);
        REQUIRE_RETIRE(device.LiveTextureCount() == 0u && device.LiveTextureViewCount() == 0u);
        REQUIRE_RETIRE(device.LiveSwapchainCount() == 0u && device.PendingDeferredCount() == fillCount);
        REQUIRE_RETIRE(device.texturesDestroyed == pass * 4u && device.viewsDestroyed == pass * 3u);
        REQUIRE_RETIRE(!device.IsComplete(token));
    }

    const auto chain = device.CreateSwapchain(desc);
    REQUIRE_RETIRE(chain && device.LiveTextureCount() == 3u && device.LiveTextureViewCount() == 3u);
    REQUIRE_RETIRE(device.WaitIdle() && device.IsComplete(token) && device.PendingDeferredCount() == 0u);
    REQUIRE_RETIRE(device.DestroySwapchain(chain.Value()));
    REQUIRE_RETIRE(device.DestroyBuffer(src.Value()) && device.DestroyBuffer(dst.Value()));
    REQUIRE_RETIRE(device.WaitIdle());
    REQUIRE_RETIRE(device.LiveSwapchainCount() == 0u && device.LiveBufferCount() == 0u);
    REQUIRE_RETIRE(device.LiveTextureCount() == 0u && device.LiveTextureViewCount() == 0u);
    REQUIRE_RETIRE(device.texturesDestroyed == 15u && device.viewsDestroyed == 12u);
    return true;
}

void Null10SwapchainRollback(TestContext& context) {
    TestAllocator allocator;
    NOVA_CHECK(context, ExerciseSwapchainRollback(context, allocator.Context(), 255u));
    NOVA_CHECK(context, ExerciseSwapchainRollback(context, allocator.Context(), 256u));
    NOVA_CHECK(context, allocator.ActiveBlocks() == 0u);
}
#endif

// Preserve the original Destroy* rejection contract. Only a successful transfer
// permits a host to forget its handles, even when a new submission is in flight.
bool ExerciseOwnedRetirement(TestContext& context, AllocatorContext a, bool lose) {
    auto dev = MakeDevice(a);
    REQUIRE_RETIRE(dev);
    auto& d = *dev.Value();
    BufferDesc bd{};
    bd.size = 32u;
    bd.usage = BufferUsage::CopySrc | BufferUsage::CopyDst;
    BufferHandle fill[256]{};
    for (auto& item : fill) {
        const auto created = d.CreateBuffer(bd);
        REQUIRE_RETIRE(created);
        item = created.Value();
    }
    const auto src = d.CreateBuffer(bd);
    const auto dst = d.CreateBuffer(bd);
    const auto owned = d.CreateBuffer(bd);
    REQUIRE_RETIRE(src && dst && owned);
    const auto vs = d.CreateShaderModule(ShaderDesc(ShaderStage::Vertex));
    const auto fs = d.CreateShaderModule(ShaderDesc(ShaderStage::Fragment));
    const auto group = d.CreateBindGroupLayout({});
    REQUIRE_RETIRE(vs && fs && group);
    PipelineLayoutDesc layoutDesc{};
    layoutDesc.layouts = {&group.Value(), 1u};
    const auto layout = d.CreatePipelineLayout(layoutDesc);
    REQUIRE_RETIRE(layout);
    RenderPipelineDesc pipelineDesc{};
    pipelineDesc.layout = layout.Value();
    pipelineDesc.vertexShader = vs.Value();
    pipelineDesc.fragmentShader = fs.Value();
    ColorTargetState color{};
    color.format = Format::RGBA8Unorm;
    pipelineDesc.colorTargets = {&color, 1u};
    const auto pipeline = d.CreateRenderPipeline(pipelineDesc);
    REQUIRE_RETIRE(pipeline);

    SubmissionToken first{}, second{};
    REQUIRE_RETIRE(SubmitRetirementCopy(context, d, a, src.Value(), dst.Value(), first));
    for (auto item : fill) REQUIRE_RETIRE(d.DestroyBuffer(item));
    REQUIRE_RETIRE(SubmitRetirementCopy(context, d, a, src.Value(), dst.Value(), second));
    REQUIRE_RETIRE(d.DestroyBuffer(owned.Value()).Code() == ErrorCode::OutOfCapacity);
    REQUIRE_RETIRE(d.GetBufferDesc(owned.Value()));
    REQUIRE_RETIRE(d.DestroyPipelineLayout(layout.Value()).Code() == ErrorCode::InvalidState);
    REQUIRE_RETIRE(d.DestroyShaderModule(vs.Value()).Code() == ErrorCode::InvalidState);
    REQUIRE_RETIRE(d.DestroyBindGroupLayout(group.Value()).Code() == ErrorCode::InvalidState);
    BindGroupDesc gd{};
    gd.layout = group.Value();
    const auto activeGroup = d.CreateBindGroup(gd);
    REQUIRE_RETIRE(activeGroup);
    REQUIRE_RETIRE(d.RetireBindGroupLayout(group.Value()));
    REQUIRE_RETIRE(d.GetBindGroupGroup(activeGroup.Value()) && d.GetRenderPipelineInfo(pipeline.Value()));
    REQUIRE_RETIRE(!d.CreateBindGroup(gd) && !d.CreatePipelineLayout(layoutDesc));
    REQUIRE_RETIRE(d.CreateRenderPipeline(pipelineDesc).Code() == ErrorCode::InvalidState);
    REQUIRE_RETIRE(d.RetirePipelineLayout(layout.Value()));
    REQUIRE_RETIRE(d.RetireShaderModule(fs.Value()));
    REQUIRE_RETIRE(d.GetRenderPipelineInfo(pipeline.Value()) && d.GetPipelineLayoutGroup(layout.Value(), 0u));
    REQUIRE_RETIRE(d.RetireBuffer(owned.Value()));
    REQUIRE_RETIRE(d.RetireBuffer(owned.Value()).Code() == ErrorCode::InvalidState);
    REQUIRE_RETIRE(d.DestroyBuffer(owned.Value()).Code() == ErrorCode::InvalidState);
    REQUIRE_RETIRE(d.RetireRenderPipeline(pipeline.Value()));
    REQUIRE_RETIRE(d.RetireShaderModule(vs.Value()));
    REQUIRE_RETIRE(!d.CreateRenderPipeline(pipelineDesc) && !d.CreatePipelineLayout(layoutDesc));
    // A new request may reuse one of the 256 detached slots, never the
    // transferred buffer's live slot. Repeated polls cannot advance a token.
    const auto fresh = d.CreateBuffer(bd);
    REQUIRE_RETIRE(fresh && fresh.Value().Index() != owned.Value().Index());
    d.Poll();
    d.Poll();
    REQUIRE_RETIRE(d.PendingDeferredCount() == 256u && d.Stats().resourcesDestroyed == 0u);
    REQUIRE_RETIRE(d.LiveBufferCount() == 4u && d.LiveRenderPipelineCount() == 1u &&
                   d.LivePipelineLayoutCount() == 1u && d.LiveBindGroupLayoutCount() == 1u &&
                   d.LiveShaderCount() == 2u);
    if (lose) {
        d.SimulateDeviceLost();
        REQUIRE_RETIRE(!d.RetireBuffer(fresh.Value()));
        auto next = MakeDevice(a);
        REQUIRE_RETIRE(next && next.Value()->RetireBuffer(owned.Value()).Code() == ErrorCode::CrossContext);
        return true;
    }
    d.CompleteSubmissionsUpTo(first.value);
    REQUIRE_RETIRE(!d.IsComplete(second) && d.GetBufferDesc(fresh.Value()));
    REQUIRE_RETIRE(d.PendingDeferredCount() == 5u && d.Stats().resourcesDestroyed == 256u);
    REQUIRE_RETIRE(d.GetBindGroupGroup(activeGroup.Value()) && d.LiveBindGroupLayoutCount() == 1u);
    REQUIRE_RETIRE(d.DestroyBindGroup(activeGroup.Value()));
    d.Poll();
    REQUIRE_RETIRE(d.PendingDeferredCount() == 7u);
    REQUIRE_RETIRE(d.LiveBufferCount() == 3u && !d.LiveRenderPipelineCount() &&
                   !d.LivePipelineLayoutCount() && !d.LiveBindGroupLayoutCount() && !d.LiveShaderCount());
    d.CompleteAllSubmissions();
    d.Poll();
    REQUIRE_RETIRE(!d.PendingDeferredCount() && d.Stats().resourcesDestroyed == 263u);
    REQUIRE_RETIRE(d.DestroyBuffer(src.Value()) && d.DestroyBuffer(dst.Value()) && d.DestroyBuffer(fresh.Value()));
    REQUIRE_RETIRE(d.Stats().resourcesDestroyed == 266u && !d.Stats().liveResources && !d.LiveBufferCount());
    return true;
}

bool ExerciseBoundRetirement(TestContext& context, AllocatorContext a, bool invalidate) {
    auto dev = MakeDevice(a);
    REQUIRE_RETIRE(dev);
    auto& d = *dev.Value();
    BufferDesc bd{};
    bd.size = 256u;
    bd.usage = BufferUsage::CopyDst | BufferUsage::CopySrc | BufferUsage::Uniform;
    const auto buffer = d.CreateBuffer(bd);
    const auto src = d.CreateBuffer(bd);
    REQUIRE_RETIRE(buffer && src);
    BindingLayoutEntry uniform{};
    uniform.type = BindingType::UniformBuffer;
    uniform.visibility = ShaderStage::Vertex;
    BindGroupLayoutDesc gd{};
    gd.entries = {&uniform, 1u};
    const auto groupLayout = d.CreateBindGroupLayout(gd);
    REQUIRE_RETIRE(groupLayout);
    BindGroupEntry entry{};
    entry.resource = BindGroupResource::FromBuffer(buffer.Value(), 0u, UINT64_MAX);
    BindGroupDesc groupDesc{};
    groupDesc.layout = groupLayout.Value();
    groupDesc.entries = {&entry, 1u};
    const auto group = d.CreateBindGroup(groupDesc);
    REQUIRE_RETIRE(group);
    PipelineLayoutDesc layoutDesc{};
    layoutDesc.layouts = {&groupLayout.Value(), 1u};
    const auto layout = d.CreatePipelineLayout(layoutDesc);
    const auto vs = d.CreateShaderModule(ShaderDesc(ShaderStage::Vertex));
    const auto fs = d.CreateShaderModule(ShaderDesc(ShaderStage::Fragment));
    REQUIRE_RETIRE(layout && vs && fs);
    RenderPipelineDesc pd{};
    pd.layout = layout.Value();
    pd.vertexShader = vs.Value();
    pd.fragmentShader = fs.Value();
    ColorTargetState color{};
    color.format = Format::RGBA8Unorm;
    pd.colorTargets = {&color, 1u};
    const auto pipeline = d.CreateRenderPipeline(pd);
    REQUIRE_RETIRE(pipeline);
    if (invalidate) {
        auto copy = MakeEncoder(d, a);
        REQUIRE_RETIRE(copy && copy.Value().CopyBufferToBuffer(src.Value(), 0u, buffer.Value(), 0u, 16u));
        auto cmd = copy.Value().Finish();
        REQUIRE_RETIRE(cmd);
        d.SimulateNextSubmitPartialFailure(1u);
        REQUIRE_RETIRE(!d.Submit(cmd.Value()));
        REQUIRE_RETIRE(d.IsResourceContentsInvalidated(ResourceKind::Buffer, buffer.Value().value));
    }
    REQUIRE_RETIRE(d.DestroyBuffer(buffer.Value()).Code() == ErrorCode::InvalidState);
    REQUIRE_RETIRE(d.RetireBuffer(buffer.Value()));
    REQUIRE_RETIRE(d.CreateBindGroup(groupDesc).Code() == ErrorCode::InvalidState);
    const u8 bytes[4]{};
    REQUIRE_RETIRE(!d.WriteBuffer(buffer.Value(), 0u, {bytes, sizeof(bytes)}));
    REQUIRE_RETIRE(d.RetireBindGroupLayout(groupLayout.Value()));
    REQUIRE_RETIRE(!d.CreateRenderPipeline(pd));
    REQUIRE_RETIRE(d.RetirePipelineLayout(layout.Value()));
    REQUIRE_RETIRE(d.RetireShaderModule(vs.Value()) && d.RetireShaderModule(fs.Value()));
    d.Poll();
    REQUIRE_RETIRE(d.GetBufferDesc(buffer.Value()) && d.GetBindGroupEntries(group.Value()));
    const auto texture = d.CreateTexture(ColorTextureDesc(32u, 32u, Format::RGBA8Unorm));
    REQUIRE_RETIRE(texture);
    const auto view = d.CreateTextureView(texture.Value(), {});
    REQUIRE_RETIRE(view);
    RenderPassColorAttachment attachment{};
    attachment.view = view.Value();
    attachment.loadOp = LoadOp::Clear;
    attachment.storeOp = StoreOp::Store;
    RenderPassDesc pass{};
    pass.colorAttachments = {&attachment, 1u};
    auto draw = MakeEncoder(d, a);
    REQUIRE_RETIRE(draw && draw.Value().BeginRenderPass(pass));
    REQUIRE_RETIRE(draw.Value().SetPipeline(pipeline.Value()) && draw.Value().SetBindGroup(0u, group.Value()));
    REQUIRE_RETIRE(draw.Value().Draw(3u) && draw.Value().EndRenderPass());
    auto commands = draw.Value().Finish();
    REQUIRE_RETIRE(commands);
    const auto submitted = d.Submit(commands.Value());
    REQUIRE_RETIRE(invalidate ? submitted.Code() == ErrorCode::InvalidState : submitted.IsOk());
    REQUIRE_RETIRE(d.IsResourceContentsInvalidated(ResourceKind::Buffer, buffer.Value().value) == invalidate);
    d.CompleteAllSubmissions();
    REQUIRE_RETIRE(d.DestroyRenderPipeline(pipeline.Value()));
    d.Poll();
    REQUIRE_RETIRE(d.LiveBindGroupLayoutCount() == 1u && d.LiveBufferCount() == 2u);
    REQUIRE_RETIRE(d.DestroyBindGroup(group.Value()));
    d.Poll();
    REQUIRE_RETIRE(d.DestroyTextureView(view.Value()) && d.DestroyTexture(texture.Value()));
    REQUIRE_RETIRE(d.DestroyBuffer(src.Value()));
    REQUIRE_RETIRE(!d.LiveBufferCount() && !d.LiveBindGroupLayoutCount() && !d.Stats().liveResources);
    return true;
}

// Reach the counter boundary without allocating billions of bind entries.
// Also model backend rollback after the front-end accepted a provisional group.
class ReferenceTestDevice final : public DeviceBase {
public:
    explicit ReferenceTestDevice(AllocatorContext a) noexcept : DeviceBase(a, NullDevice::NullCaps(), {}) {}
    void Inject(u32 count) noexcept { m_buffers.Slots()[0].record.bindingReferences = count; }
    u32 References() const noexcept { return m_buffers.Slots()[0].record.bindingReferences; }
    void Rollback(BindGroupHandle h) noexcept { DiscardUnpublished(h); }
    bool LoseEpoch() noexcept {
        MarkDeviceLost(ErrorCode::DeviceLost);
        if (!ResetResourceTablesForNewEpoch(AllocateNextDeviceEpoch())) return false;
        m_lost = false;
        m_lostReason = ErrorCode::Ok;
        return true;
    }
};

bool ExerciseReferenceCounts(TestContext& context, AllocatorContext a) {
    ReferenceTestDevice d(a);
    REQUIRE_RETIRE(d.IsInitialized());
    BufferDesc bd{};
    bd.size = 256u;
    bd.usage = BufferUsage::Uniform;
    const auto buffer = d.CreateBuffer(bd);
    REQUIRE_RETIRE(buffer);
    BindingLayoutEntry layoutEntries[2]{};
    BindGroupEntry entries[2]{};
    for (u32 i = 0; i < 2; ++i) {
        layoutEntries[i].binding = i;
        layoutEntries[i].type = BindingType::UniformBuffer;
        layoutEntries[i].visibility = ShaderStage::Vertex;
        entries[i].binding = i;
        entries[i].resource = BindGroupResource::FromBuffer(buffer.Value(), 0u, UINT64_MAX);
    }
    BindGroupLayoutDesc gd{};
    gd.entries = {layoutEntries, 2u};
    const auto layout = d.CreateBindGroupLayout(gd);
    REQUIRE_RETIRE(layout);
    BindGroupDesc desc{};
    desc.layout = layout.Value();
    desc.entries = {entries, 2u};
    entries[1].resource = BindGroupResource::FromBuffer(buffer.Value(), 0u, 512u);
    REQUIRE_RETIRE(!d.CreateBindGroup(desc) && !d.References());
    entries[1].resource = entries[0].resource;
    d.Inject(0x7ffffffeu);
    REQUIRE_RETIRE(d.CreateBindGroup(desc).Code() == ErrorCode::OutOfCapacity);
    REQUIRE_RETIRE(d.References() == 0x7ffffffeu && !d.LiveBindGroupCount());
    d.Inject(0x7ffffffdu);
    const auto last = d.CreateBindGroup(desc);
    REQUIRE_RETIRE(last && d.References() == 0x7fffffffu);
    REQUIRE_RETIRE(!d.CreateBindGroup(desc) && d.References() == 0x7fffffffu);
    d.Rollback(last.Value());
    REQUIRE_RETIRE(d.References() == 0x7ffffffdu && !d.LiveBindGroupCount());
    d.Inject(0u);
    const auto first = d.CreateBindGroup(desc);
    const auto second = d.CreateBindGroup(desc);
    REQUIRE_RETIRE(first && second && d.References() == 4u);
    REQUIRE_RETIRE(!d.DestroyBindGroup(last.Value()) && d.References() == 4u);
    REQUIRE_RETIRE(d.RetireBuffer(buffer.Value()) && !d.CreateBindGroup(desc));
    REQUIRE_RETIRE(d.DestroyBindGroup(first.Value()) && d.References() == 2u);
    d.Poll();
    REQUIRE_RETIRE(d.GetBufferDesc(buffer.Value()));
    REQUIRE_RETIRE(d.DestroyBindGroup(second.Value()) && !d.References());
    d.Poll();
    REQUIRE_RETIRE(!d.LiveBufferCount() && !d.LiveBindGroupCount());

    const auto reused = d.CreateBuffer(bd);
    REQUIRE_RETIRE(reused && !d.References());
    entries[0].resource = entries[1].resource = BindGroupResource::FromBuffer(reused.Value(), 0u, UINT64_MAX);
    const auto old = d.CreateBindGroup(desc);
    REQUIRE_RETIRE(old && d.RetireBuffer(reused.Value()) && d.LoseEpoch());
    REQUIRE_RETIRE(!d.LiveBindGroupCount() && !d.LiveBufferCount());
    const auto fresh = d.CreateBuffer(bd);
    const auto freshLayout = d.CreateBindGroupLayout(gd);
    REQUIRE_RETIRE(fresh && freshLayout && !d.References());
    entries[0].resource = entries[1].resource = BindGroupResource::FromBuffer(fresh.Value(), 0u, UINT64_MAX);
    desc.layout = freshLayout.Value();
    const auto provisional = d.CreateBindGroup(desc);
    REQUIRE_RETIRE(provisional && d.References() == 2u);
    d.Rollback(old.Value());
    REQUIRE_RETIRE(d.References() == 2u && !d.DestroyBuffer(fresh.Value()));
    d.Rollback(provisional.Value());
    REQUIRE_RETIRE(!d.References() && d.DestroyBuffer(fresh.Value()) && d.DestroyBindGroupLayout(freshLayout.Value()));
    return true;
}

#undef REQUIRE_RETIRE

void Null09TextureRetirement(TestContext& context) {
    TestAllocator allocator;
    NOVA_CHECK(context, ExerciseTextureRetirement(context, MakeAllocatorContext(allocator), false, false));
    NOVA_CHECK(context, ExerciseTextureRetirement(context, MakeAllocatorContext(allocator), true, false));
    NOVA_CHECK(context, allocator.ActiveBlocks() == 0u);
}

void Null12OffscreenRetirement(TestContext& context) {
    TestAllocator allocator;
    NOVA_CHECK(context, ExerciseReferenceCounts(context, MakeAllocatorContext(allocator)));
    NOVA_CHECK(context, ExerciseBoundRetirement(context, MakeAllocatorContext(allocator), false));
    NOVA_CHECK(context, ExerciseBoundRetirement(context, MakeAllocatorContext(allocator), true));
    NOVA_CHECK(context, ExerciseOwnedRetirement(context, MakeAllocatorContext(allocator), false));
    NOVA_CHECK(context, ExerciseOwnedRetirement(context, MakeAllocatorContext(allocator), true));
    NOVA_CHECK(context, ExerciseTextureRetirement(context, MakeAllocatorContext(allocator), false, true));
    NOVA_CHECK(context, ExerciseTextureRetirement(context, MakeAllocatorContext(allocator), true, true));
    NOVA_CHECK(context, allocator.ActiveBlocks() == 0u);
}

} // namespace

void RunNullTests(TestContext& context) {
    RunCase(context, "NULL-01 command interpretation, missing pipeline/bind group and trace",
            Null01CommandInterpretationAndTrace);
    RunCase(context, "NULL-02 injected submit failure, retry equivalence and unreadable data",
            Null02InjectSubmitFailureAndRetry);
    RunCase(context, "NULL-03 destroy order, zero live counts and duplicate reclaim diagnostics",
            Null03DestroyOrderAndReclaimErrors);
    RunCase(context, "NULL-04 in-stream barrier audit ordering and zero-write pre-validation negatives",
            Null04InStreamBarriersAndZeroWritePreflight);
    RunCase(context, "NULL-05 segmented submit preflight zero-write and 1st-segment prefix publication",
            Null05SegmentedSubmitPreflightAndPrefix);
    RunCase(context, "NULL-06 TD-015 buffer and texture copy validity propagation without laundering",
            Null06CopyValidityNoLaundering);
    RunCase(context, "NULL-07 partial failure, reverse order rejection and cross-segment recovery",
            Null07FrameRecovery);
    RunCase(context, "NULL-08 planned host restore only at the declaring segment", Null08PlannedRecovery);
    RunCase(context, "NULL-09 texture retirement, queue pressure, token order and loss", Null09TextureRetirement);
#if NOVA_RHI_ENABLE_SWAPCHAIN
    RunCase(context, "NULL-10 unpublished swapchain rollback under queue pressure", Null10SwapchainRollback);
#endif
    RunCase(context, "NULL-12 offscreen ownership, queue pressure, token order and loss", Null12OffscreenRetirement);
}

} // namespace nova::rhi::test

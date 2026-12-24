#include <utility>

#include "test_harness.hpp"

namespace nova::render::test {

namespace {

using rhi::ColorF;
using rhi::CommandEncoder;
using rhi::RenderPassColorAttachment;
using rhi::RenderPassDepthStencilAttachment;
using rhi::RenderPassDesc;

[[nodiscard]] Result<Unique<rhi::NullDevice>> MakeDevice(AllocatorContext allocator) {
    rhi::DeviceDesc desc;
    desc.uploadRingBytes = 4096;
    return rhi::NullDevice::Create(allocator, desc);
}

[[nodiscard]] bool MakeSimpleTarget(rhi::IDevice& device, rhi::u32 width, rhi::u32 height,
                                    rhi::TextureHandle& texture, rhi::TextureViewHandle& view) {
    rhi::TextureDesc desc;
    desc.dimension = rhi::TextureDimension::Dim2D;
    desc.format = rhi::Format::RGBA8Unorm;
    desc.extent.width = width;
    desc.extent.height = height;
    desc.extent.depth = 1;
    desc.mipLevels = 1;
    desc.arrayLayers = 1;
    desc.sampleCount = 1;
    desc.usage = rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::Sampled | rhi::TextureUsage::CopySrc;
    const Result<rhi::TextureHandle> created = device.CreateTexture(desc);
    if (created.IsErr()) return false;
    rhi::TextureViewDesc viewDesc;
    const Result<rhi::TextureViewHandle> createdView = device.CreateTextureView(created.Value(), viewDesc);
    if (createdView.IsErr()) return false;
    texture = created.Value();
    view = createdView.Value();
    return true;
}

struct NoopPass final : IRenderPass {
    const char* name = "Noop";
    PassSlot slot = PassSlot::PreWorld2D;
    bool enabled = true;
    mutable u32 executeCount = 0;

    NoopPass(const char* passName, PassSlot passSlot) : name(passName), slot(passSlot) {}
    [[nodiscard]] StringView Name() const override { return StringView(name); }
    [[nodiscard]] PassSlot Slot() const override { return slot; }
    [[nodiscard]] bool IsEnabled(const RenderContext&) const override { return enabled; }
    [[nodiscard]] Result<void> DescribeUses(const RenderContext&, PassUsageList&) const override {
        return Result<void>::Success();
    }
    [[nodiscard]] Result<void> Execute(RenderContext&) override {
        ++executeCount;
        return Result<void>::Success();
    }
};

struct ClearColorPass final : IRenderPass {
    const char* name = "Clear";
    PassSlot slot = PassSlot::PreWorld2D;
    rhi::u64 textureRaw = 0;
    rhi::TextureViewHandle view{};
    ColorF clearValue{0.1f, 0.2f, 0.3f, 1.0f};
    bool enabled = true;
    bool includeDepth = false;
    rhi::u64 depthRaw = 0;
    rhi::TextureViewHandle depthView{};
    mutable u32 executeCount = 0;

    ClearColorPass(const char* passName, PassSlot passSlot, rhi::u64 colorTextureRaw, rhi::TextureViewHandle colorView)
        : name(passName), slot(passSlot), textureRaw(colorTextureRaw), view(colorView) {}
    [[nodiscard]] StringView Name() const override { return StringView(name); }
    [[nodiscard]] PassSlot Slot() const override { return slot; }
    [[nodiscard]] bool IsEnabled(const RenderContext&) const override { return enabled; }
    [[nodiscard]] Result<void> DescribeUses(const RenderContext&, PassUsageList& out) const override {
        const Result<void> color = out.Add(PassUsage::ColorAttachmentClear(textureRaw));
        if (color.IsErr()) return color;
        if (includeDepth) {
            return out.Add(PassUsage::DepthAttachmentClear(depthRaw));
        }
        return Result<void>::Success();
    }
    [[nodiscard]] Result<void> Execute(RenderContext& context) override {
        ++executeCount;
        RenderPassColorAttachment attachment;
        attachment.view = view;
        attachment.loadOp = rhi::LoadOp::Clear;
        attachment.storeOp = rhi::StoreOp::Store;
        attachment.clearValue = clearValue;
        RenderPassDepthStencilAttachment depth;
        depth.view = depthView;
        depth.depthLoadOp = rhi::LoadOp::Clear;
        depth.depthStoreOp = rhi::StoreOp::Store;
        depth.depthClearValue = 1.0f;
        RenderPassDesc desc;
        desc.colorAttachments = Span<const RenderPassColorAttachment>(&attachment, 1);
        desc.depthStencil = includeDepth ? &depth : nullptr;
        const Result<void> began = context.encoder->BeginRenderPass(desc);
        if (began.IsErr()) return began;
        return context.encoder->EndRenderPass();
    }
};

struct LoadColorPass final : IRenderPass {
    const char* name = "Load";
    PassSlot slot = PassSlot::World2DOpaque;
    rhi::u64 textureRaw = 0;
    rhi::TextureViewHandle view{};
    bool enabled = true;
    mutable u32 executeCount = 0;

    LoadColorPass(const char* passName, PassSlot passSlot, rhi::u64 colorTextureRaw, rhi::TextureViewHandle colorView)
        : name(passName), slot(passSlot), textureRaw(colorTextureRaw), view(colorView) {}
    [[nodiscard]] StringView Name() const override { return StringView(name); }
    [[nodiscard]] PassSlot Slot() const override { return slot; }
    [[nodiscard]] bool IsEnabled(const RenderContext&) const override { return enabled; }
    [[nodiscard]] Result<void> DescribeUses(const RenderContext&, PassUsageList& out) const override {
        return out.Add(PassUsage::ColorAttachmentLoad(textureRaw));
    }
    [[nodiscard]] Result<void> Execute(RenderContext& context) override {
        ++executeCount;
        RenderPassColorAttachment attachment;
        attachment.view = view;
        attachment.loadOp = rhi::LoadOp::Load;
        attachment.storeOp = rhi::StoreOp::Store;
        RenderPassDesc desc;
        desc.colorAttachments = Span<const RenderPassColorAttachment>(&attachment, 1);
        const Result<void> began = context.encoder->BeginRenderPass(desc);
        if (began.IsErr()) return began;
        return context.encoder->EndRenderPass();
    }
};

struct SampleTexturePass final : IRenderPass {
    const char* name = "Sample";
    PassSlot slot = PassSlot::World2DOpaque;
    rhi::u64 textureRaw = 0;
    bool enabled = true;
    mutable u32 executeCount = 0;

    SampleTexturePass(const char* passName, PassSlot passSlot, rhi::u64 texture) : name(passName), slot(passSlot), textureRaw(texture) {}
    [[nodiscard]] StringView Name() const override { return StringView(name); }
    [[nodiscard]] PassSlot Slot() const override { return slot; }
    [[nodiscard]] bool IsEnabled(const RenderContext&) const override { return enabled; }
    [[nodiscard]] Result<void> DescribeUses(const RenderContext&, PassUsageList& out) const override {
        return out.Add(PassUsage::SampledTextureRead(textureRaw));
    }
    [[nodiscard]] Result<void> Execute(RenderContext&) override {
        ++executeCount;
        return Result<void>::Success();
    }
};

struct FeedbackPass final : IRenderPass {
    const char* name = "Feedback";
    PassSlot slot = PassSlot::World2DOpaque;
    rhi::u64 textureRaw = 0;
    rhi::TextureViewHandle view{};
    bool loadInsteadOfClear = false;
    mutable u32 executeCount = 0;

    FeedbackPass(const char* passName, PassSlot passSlot, rhi::u64 texture, rhi::TextureViewHandle colorView)
        : name(passName), slot(passSlot), textureRaw(texture), view(colorView) {}
    [[nodiscard]] StringView Name() const override { return StringView(name); }
    [[nodiscard]] PassSlot Slot() const override { return slot; }
    [[nodiscard]] bool IsEnabled(const RenderContext&) const override { return true; }
    [[nodiscard]] Result<void> DescribeUses(const RenderContext&, PassUsageList& out) const override {
        const Result<void> attachment =
                out.Add(loadInsteadOfClear ? PassUsage::ColorAttachmentLoad(textureRaw)
                                           : PassUsage::ColorAttachmentClear(textureRaw));
        if (attachment.IsErr()) return attachment;
        return out.Add(PassUsage::SampledTextureRead(textureRaw));
    }
    [[nodiscard]] Result<void> Execute(RenderContext&) override {
        ++executeCount;
        return Result<void>::Success();
    }
};

struct OpenPass final : IRenderPass {
    const char* name = "Open";
    PassSlot slot = PassSlot::World2DOpaque;
    rhi::u64 textureRaw = 0;
    rhi::TextureViewHandle view{};
    mutable u32 executeCount = 0;

    OpenPass(const char* passName, rhi::u64 texture, rhi::TextureViewHandle colorView)
        : name(passName), textureRaw(texture), view(colorView) {}
    [[nodiscard]] StringView Name() const override { return StringView(name); }
    [[nodiscard]] PassSlot Slot() const override { return slot; }
    [[nodiscard]] bool IsEnabled(const RenderContext&) const override { return true; }
    [[nodiscard]] Result<void> DescribeUses(const RenderContext&, PassUsageList& out) const override {
        return out.Add(PassUsage::ColorAttachmentClear(textureRaw));
    }
    [[nodiscard]] Result<void> Execute(RenderContext& context) override {
        ++executeCount;
        RenderPassColorAttachment attachment;
        attachment.view = view;
        attachment.loadOp = rhi::LoadOp::Clear;
        attachment.storeOp = rhi::StoreOp::Store;
        RenderPassDesc desc;
        desc.colorAttachments = Span<const RenderPassColorAttachment>(&attachment, 1);
        return context.encoder->BeginRenderPass(desc);
    }
};

struct UndeclaredPass final : IRenderPass {
    const char* name = "Undeclared";
    PassSlot slot = PassSlot::World2DOpaque;
    rhi::TextureViewHandle view{};
    mutable u32 executeCount = 0;

    explicit UndeclaredPass(rhi::TextureViewHandle colorView) : view(colorView) {}
    [[nodiscard]] StringView Name() const override { return StringView(name); }
    [[nodiscard]] PassSlot Slot() const override { return slot; }
    [[nodiscard]] bool IsEnabled(const RenderContext&) const override { return true; }
    [[nodiscard]] Result<void> DescribeUses(const RenderContext&, PassUsageList&) const override {
        return Result<void>::Success();
    }
    [[nodiscard]] Result<void> Execute(RenderContext& context) override {
        ++executeCount;
        RenderPassColorAttachment attachment;
        attachment.view = view;
        attachment.loadOp = rhi::LoadOp::Clear;
        attachment.storeOp = rhi::StoreOp::Store;
        RenderPassDesc desc;
        desc.colorAttachments = Span<const RenderPassColorAttachment>(&attachment, 1);
        const Result<void> began = context.encoder->BeginRenderPass(desc);
        if (began.IsErr()) return began;
        return context.encoder->EndRenderPass();
    }
};

struct InvalidUsagePass final : IRenderPass {
    const char* name = "InvalidUsage";
    PassSlot slot = PassSlot::World2DOpaque;
    rhi::u64 textureRaw = 0;
    rhi::LoadOp loadOp = rhi::LoadOp::Load;
    bool discardContents = false;
    [[nodiscard]] StringView Name() const override { return StringView(name); }
    [[nodiscard]] PassSlot Slot() const override { return slot; }
    [[nodiscard]] bool IsEnabled(const RenderContext&) const override { return true; }
    [[nodiscard]] Result<void> DescribeUses(const RenderContext&, PassUsageList& out) const override {
        rhi::ResourceUse use = rhi::MakeTextureUse(textureRaw, 0, 1, 0, 1, rhi::TextureAspect::Color,
                                                   rhi::PipelineStage::ColorAttachmentOutput,
                                                   rhi::AccessFlags::ColorAttachmentWrite,
                                                   rhi::ResourceLayout::ColorAttachment, true, false, true, true,
                                                   discardContents);
        return out.Add(PassUsage::FromUse(use, true, loadOp, rhi::StoreOp::Store));
    }
    [[nodiscard]] Result<void> Execute(RenderContext&) override { return Result<void>::Success(); }
};

[[nodiscard]] Result<CommandEncoder> MakeEncoder(rhi::IDevice& device, AllocatorContext allocator,
                                                size_t arenaBytes = 32768) {
    CommandEncoder encoder;
    rhi::CommandEncoderDescriptor desc;
    desc.arenaCapacityBytes = arenaBytes;
    const Result<void> initialized = encoder.Initialize(device, allocator, desc);
    if (initialized.IsErr()) return Result<CommandEncoder>::Failure(initialized.GetError());
    return Result<CommandEncoder>::Success(std::move(encoder));
}

void Pass01OrderedSlots(TestContext& context) {
    TestAllocator allocator;
    {
        auto created = MakeDevice(allocator.Context());
        NOVA_CHECK(context, created.IsOk());
        if (created.IsErr()) return;
        Unique<rhi::NullDevice> device = std::move(created.Value());
        RenderPipeline pipeline;
        NOVA_CHECK(context, pipeline.Initialize(allocator.Context(), 16).IsOk());
        NOVA_CHECK(context, pipeline.IsInitialized() && pipeline.PassCount() == 0);
        NoopPass preA("PreA", PassSlot::PreWorld2D);
        NoopPass preB("PreB", PassSlot::PreWorld2D);
        NoopPass background("Background", PassSlot::World2DOpaque);
        NoopPass opaque("Opaque", PassSlot::World2DOpaque);
        NoopPass transparent("Transparent", PassSlot::World2D);
        NoopPass post("Post", PassSlot::PostProcess);
        NoopPass screen("ScreenUI", PassSlot::ScreenUI);
        NoopPass overlay("Overlay", PassSlot::Overlay);
        NoopPass present("Present", PassSlot::PresentBlit);
        NOVA_CHECK(context, static_cast<rhi::u8>(PassSlot::World2D) ==
                                           static_cast<rhi::u8>(PassSlot::World2DTransparent));
        NOVA_CHECK(context, static_cast<rhi::u8>(PassSlot::ScreenUI) ==
                                           static_cast<rhi::u8>(PassSlot::ScreenCanvasUI));
        NOVA_CHECK(context, StringView(PassSlotName(PassSlot::PreWorld2D)) == StringView("PreWorld2D"));
        NOVA_CHECK(context, StringView(PassSlotName(PassSlot::World2DOpaque)) == StringView("World2DOpaque"));
        NOVA_CHECK(context, StringView(PassSlotName(PassSlot::World2D)) == StringView("World2DTransparent"));
        NOVA_CHECK(context, StringView(PassSlotName(PassSlot::ScreenUI)) == StringView("ScreenCanvasUI"));
        NOVA_CHECK(context, StringView(PassSlotName(PassSlot::Overlay)) == StringView("Overlay"));
        NOVA_CHECK(context, pipeline.RegisterPass(&transparent).IsOk());
        NOVA_CHECK(context, pipeline.RegisterPass(&overlay).IsOk());
        NOVA_CHECK(context, pipeline.RegisterPass(&preA).IsOk());
        NOVA_CHECK(context, pipeline.RegisterPass(&background).IsOk());
        NOVA_CHECK(context, pipeline.RegisterPass(&screen).IsOk());
        NOVA_CHECK(context, pipeline.RegisterPass(&opaque).IsOk());
        NOVA_CHECK(context, pipeline.RegisterPass(&preB).IsOk());
        NOVA_CHECK(context, pipeline.RegisterPass(&post).IsOk());
        NOVA_CHECK(context, pipeline.RegisterPass(&present).IsOk());
        NOVA_CHECK(context, pipeline.PassCount() == 9);
        IRenderPass* expectedOrder[9] = {&preA, &preB, &background, &opaque, &transparent,
                                         &post, &screen, &overlay, &present};
        for (size_t i = 0; i < 9; ++i) {
            NOVA_CHECK(context, pipeline.PassAt(i) == expectedOrder[i]);
        }
        NOVA_CHECK(context, pipeline.RegisterPass(&preB).Code() == ErrorCode::AlreadyExists);
        NoopPass duplicateName("Background", PassSlot::World2DOpaque);
        NOVA_CHECK(context, pipeline.RegisterPass(&duplicateName).Code() == ErrorCode::AlreadyExists);
        NOVA_CHECK(context, pipeline.RegisterPass(nullptr).Code() == ErrorCode::InvalidArgument);
        NoopPass retired("Retired", static_cast<PassSlot>(1));
        NOVA_CHECK(context, pipeline.RegisterPass(&retired).Code() == ErrorCode::InvalidArgument);
        NOVA_CHECK(context, pipeline.PassCount() == 9);

        RenderContext ctx;
        ctx.device = device.Get();
        ctx.encoder = nullptr;
        NOVA_CHECK(context, pipeline.Render(ctx).Code() == ErrorCode::InvalidArgument);
        CommandEncoder encoder = std::move(MakeEncoder(*device, allocator.Context()).Value());
        ctx.encoder = &encoder;
        const Result<void> rendered = pipeline.Render(ctx);
        NOVA_CHECK(context, rendered.IsOk());
        NOVA_CHECK(context, pipeline.RenderCount() == 1 && pipeline.LastExecutedPassCount() == 9);
        const Span<const PassSlot> executed = pipeline.LastExecutedSlots();
        NOVA_CHECK(context, executed[0] == PassSlot::PreWorld2D && executed[1] == PassSlot::PreWorld2D &&
                                   executed[2] == PassSlot::World2DOpaque && executed[3] == PassSlot::World2DOpaque &&
                                   executed[4] == PassSlot::World2DTransparent &&
                                   executed[5] == PassSlot::PostProcess &&
                                   executed[6] == PassSlot::ScreenUI && executed[7] == PassSlot::Overlay &&
                                   executed[8] == PassSlot::PresentBlit);
        NOVA_CHECK(context, preA.executeCount == 1 && preB.executeCount == 1 && background.executeCount == 1 &&
                                   transparent.executeCount == 1 && overlay.executeCount == 1 &&
                                   present.executeCount == 1);
        Result<rhi::CommandBuffer> emptyBuffer = encoder.Finish();
        NOVA_CHECK(context, emptyBuffer.IsOk() && emptyBuffer.Value().IsSealed() &&
                                   emptyBuffer.Value().IsEmpty() && device->Submit(emptyBuffer.Value()).IsOk());
        opaque.enabled = false;
        overlay.enabled = false;
        CommandEncoder encoder2 = std::move(MakeEncoder(*device, allocator.Context()).Value());
        ctx.encoder = &encoder2;
        NOVA_CHECK(context, pipeline.Render(ctx).IsOk());
        NOVA_CHECK(context, pipeline.LastExecutedPassCount() == 7 && opaque.executeCount == 1 &&
                                   overlay.executeCount == 1 && preA.executeCount == 2 &&
                                   screen.executeCount == 2);
        const Span<const PassSlot> executed2 = pipeline.LastExecutedSlots();
        for (size_t i = 0; i < executed2.Size(); ++i) {
            NOVA_CHECK(context, (executed2[i] == PassSlot::World2DOpaque) == (i == 2) &&
                                       executed2[i] != PassSlot::Overlay);
        }
        NOVA_CHECK(context, pipeline.UnregisterPass(&preB).IsOk() && pipeline.PassCount() == 8);
        NOVA_CHECK(context, pipeline.UnregisterPass(&preB).Code() == ErrorCode::NotFound);
        CommandEncoder encoder3 = std::move(MakeEncoder(*device, allocator.Context()).Value());
        ctx.encoder = &encoder3;
        NOVA_CHECK(context, pipeline.Render(ctx).IsOk());
        NOVA_CHECK(context, pipeline.LastExecutedPassCount() == 6 && preB.executeCount == 2);
        NoopPass replacement("PreB", PassSlot::PreWorld2D);
        NOVA_CHECK(context, pipeline.RegisterPass(&replacement).IsOk());
        NOVA_CHECK(context, pipeline.PassCount() == 9);
        NOVA_CHECK(context, pipeline.PassAt(0) == &preA && pipeline.PassAt(1) == &replacement);
        NOVA_CHECK(context, pipeline.RenderCount() == 3 && pipeline.AbortedCount() == 0);
    }
    NOVA_CHECK(context, allocator.ActiveBlocks() == 0);
    RenderPipeline uninitialized;
    NOVA_CHECK(context, !uninitialized.IsInitialized());
    NOVA_CHECK(context, uninitialized.RegisterPass(nullptr).Code() == ErrorCode::InvalidState);
}

void Pass02AttachmentReadsAndDisabledClear(TestContext& context) {
    TestAllocator allocator;
    {
        auto created = MakeDevice(allocator.Context());
        NOVA_CHECK(context, created.IsOk());
        if (created.IsErr()) return;
        Unique<rhi::NullDevice> device = std::move(created.Value());
        rhi::TextureHandle texture;
        rhi::TextureViewHandle view;
        NOVA_CHECK(context, MakeSimpleTarget(*device, 64, 64, texture, view));
        ClearColorPass clearPass("Clear", PassSlot::PreWorld2D, texture.value, view);
        LoadColorPass loadPass("Load", PassSlot::World2DOpaque, texture.value, view);
        RenderPipeline pipeline;
        NOVA_CHECK(context, pipeline.Initialize(allocator.Context()).IsOk());
        NOVA_CHECK(context, pipeline.RegisterPass(&loadPass).IsOk());
        NOVA_CHECK(context, pipeline.RegisterPass(&clearPass).IsOk());
        CommandEncoder encoder = std::move(MakeEncoder(*device, allocator.Context()).Value());
        RenderContext ctx;
        ctx.device = device.Get();
        ctx.encoder = &encoder;
        NOVA_CHECK(context, pipeline.Render(ctx).IsOk());
        NOVA_CHECK(context, clearPass.executeCount == 1 && loadPass.executeCount == 1 &&
                                   pipeline.LastExecutedPassCount() == 2);
        Result<rhi::CommandBuffer> buffer = encoder.Finish();
        NOVA_CHECK(context, buffer.IsOk());
        if (buffer.IsOk()) {
            rhi::CommandStreamReader reader = buffer.Value().Reader();
            rhi::CommandRecordView record;
            NOVA_CHECK(context, reader.Next(record) && record.op == rhi::CommandOp::Barriers);
            NOVA_CHECK(context, reader.Next(record) && record.op == rhi::CommandOp::BeginRenderPass);
            const rhi::CommandBeginRenderPassPayload* begin = record.TryAs<rhi::CommandBeginRenderPassPayload>();
            NOVA_CHECK(context, begin != nullptr && begin->colorCount == 1 &&
                                       begin->colorAttachments[0].loadOp == rhi::LoadOp::Clear &&
                                       begin->colorAttachments[0].storeOp == rhi::StoreOp::Store);
            NOVA_CHECK(context, reader.Next(record) && record.op == rhi::CommandOp::EndRenderPass);
            NOVA_CHECK(context, reader.Next(record) && record.op == rhi::CommandOp::Barriers);
            NOVA_CHECK(context, reader.Next(record) && record.op == rhi::CommandOp::BeginRenderPass);
            begin = record.TryAs<rhi::CommandBeginRenderPassPayload>();
            NOVA_CHECK(context, begin != nullptr && begin->colorAttachments[0].loadOp == rhi::LoadOp::Load);
            NOVA_CHECK(context, reader.Next(record) && record.op == rhi::CommandOp::EndRenderPass);
            NOVA_CHECK(context, !reader.Next(record));
            NOVA_CHECK(context, buffer.Value().Barriers().Size() == 2);
            if (buffer.Value().Barriers().Size() == 2) {
                const rhi::Barrier& first = buffer.Value().Barriers()[0];
                const rhi::Barrier& second = buffer.Value().Barriers()[1];
                NOVA_CHECK(context, first.oldLayout == rhi::ResourceLayout::Undefined &&
                                           first.newLayout == rhi::ResourceLayout::ColorAttachment &&
                                           first.srcStageMask == rhi::PipelineStage::TopOfPipe);
                NOVA_CHECK(context, second.oldLayout == rhi::ResourceLayout::ColorAttachment &&
                                           second.newLayout == rhi::ResourceLayout::ColorAttachment &&
                                           second.srcStageMask == rhi::PipelineStage::ColorAttachmentOutput);
            }
            NOVA_CHECK(context, device->Submit(buffer.Value()).IsOk());
            NOVA_CHECK(context, device->Stats().barriersRecorded == 2 &&
                                       device->Stats().renderPasses == 2);
        }
        const Result<rhi::ResourceSnapshot> committed =
                pipeline.StateTracker().Query(rhi::ResourceKind::Texture, texture.value, 0, 0,
                                              rhi::TextureAspect::Color);
        NOVA_CHECK(context, committed.IsOk() &&
                                   committed.Value().layout == rhi::ResourceLayout::ColorAttachment &&
                                   committed.Value().contentsValid && committed.Value().lastWasWrite);
        NOVA_CHECK(context, pipeline.StateTracker().CommitCount() == 1);

        // Disable the first clear: the load pass must be rejected as an uninitialized read.
        rhi::TextureHandle texture2;
        rhi::TextureViewHandle view2;
        NOVA_CHECK(context, MakeSimpleTarget(*device, 32, 32, texture2, view2));
        ClearColorPass disabledClear("Clear", PassSlot::PreWorld2D, texture2.value, view2);
        disabledClear.enabled = false;
        LoadColorPass illegalLoad("Load", PassSlot::World2DOpaque, texture2.value, view2);
        RenderPipeline failingPipeline;
        NOVA_CHECK(context, failingPipeline.Initialize(allocator.Context()).IsOk());
        NOVA_CHECK(context, failingPipeline.RegisterPass(&disabledClear).IsOk());
        NOVA_CHECK(context, failingPipeline.RegisterPass(&illegalLoad).IsOk());
        CommandEncoder failEncoder = std::move(MakeEncoder(*device, allocator.Context()).Value());
        RenderContext failCtx;
        failCtx.device = device.Get();
        failCtx.encoder = &failEncoder;
        const Result<void> rejected = failingPipeline.Render(failCtx);
        NOVA_CHECK(context, rejected.IsErr() && rejected.Code() == ErrorCode::InvalidState);
        NOVA_CHECK(context, StringView(failingPipeline.LastFailedPassName()) == StringView("Load"));
        NOVA_CHECK(context, failingPipeline.LastExecutedPassCount() == 0 && illegalLoad.executeCount == 0 &&
                                   failingPipeline.AbortedCount() == 1 && failingPipeline.RenderCount() == 0);
        NOVA_CHECK(context, failEncoder.CommandCount() == 0 && !failEncoder.InRenderPass());
        const Result<rhi::ResourceSnapshot> untouched =
                failingPipeline.StateTracker().Query(rhi::ResourceKind::Texture, texture2.value);
        NOVA_CHECK(context, untouched.IsOk() &&
                                   untouched.Value().layout == rhi::ResourceLayout::Undefined &&
                                   !untouched.Value().contentsValid);
        // Enable the clear: load after clear now succeeds and the frame commits.
        disabledClear.enabled = true;
        CommandEncoder recoveryEncoder = std::move(MakeEncoder(*device, allocator.Context()).Value());
        failCtx.encoder = &recoveryEncoder;
        NOVA_CHECK(context, failingPipeline.Render(failCtx).IsOk());
        NOVA_CHECK(context, failingPipeline.LastExecutedPassCount() == 2 &&
                                   illegalLoad.executeCount == 1 && failingPipeline.RenderCount() == 1 &&
                                   failingPipeline.AbortedCount() == 1);
        const Result<rhi::ResourceSnapshot> loaded =
                failingPipeline.StateTracker().Query(rhi::ResourceKind::Texture, texture2.value);
        NOVA_CHECK(context, loaded.IsOk() && loaded.Value().contentsValid &&
                                   loaded.Value().layout == rhi::ResourceLayout::ColorAttachment);
        Result<rhi::CommandBuffer> recoveredBuffer = recoveryEncoder.Finish();
        NOVA_CHECK(context, recoveredBuffer.IsOk() && device->Submit(recoveredBuffer.Value()).IsOk());
        NOVA_CHECK(context, device->Stats().renderPasses == 4);

        // Undeclared access and invalid attachment declarations abort the frame.
        rhi::TextureHandle texture3;
        rhi::TextureViewHandle view3;
        NOVA_CHECK(context, MakeSimpleTarget(*device, 16, 16, texture3, view3));
        UndeclaredPass undeclared(view3);
        RenderPipeline undeclaredPipeline;
        NOVA_CHECK(context, undeclaredPipeline.Initialize(allocator.Context()).IsOk());
        NOVA_CHECK(context, undeclaredPipeline.RegisterPass(&undeclared).IsOk());
        CommandEncoder undeclaredEncoder = std::move(MakeEncoder(*device, allocator.Context()).Value());
        RenderContext undeclaredCtx;
        undeclaredCtx.device = device.Get();
        undeclaredCtx.encoder = &undeclaredEncoder;
        const Result<void> undeclaredResult = undeclaredPipeline.Render(undeclaredCtx);
        NOVA_CHECK(context, undeclaredResult.IsErr() &&
                                   undeclaredResult.Code() == ErrorCode::InvalidState);
        NOVA_CHECK(context, StringView(undeclaredPipeline.LastFailedPassName()) ==
                                           StringView("Undeclared"));
        NOVA_CHECK(context, undeclared.executeCount == 1 && undeclaredEncoder.CommandCount() == 0);
        InvalidUsagePass invalidUsage;
        invalidUsage.textureRaw = texture3.value;
        RenderPipeline invalidPipeline;
        NOVA_CHECK(context, invalidPipeline.Initialize(allocator.Context()).IsOk());
        NOVA_CHECK(context, invalidPipeline.RegisterPass(&invalidUsage).IsOk());
        CommandEncoder invalidEncoder = std::move(MakeEncoder(*device, allocator.Context()).Value());
        RenderContext invalidCtx;
        invalidCtx.device = device.Get();
        invalidCtx.encoder = &invalidEncoder;
        NOVA_CHECK(context, invalidPipeline.Render(invalidCtx).Code() == ErrorCode::InvalidArgument);
        // Store must not silently invalidate the next pass's contents.
        invalidUsage.loadOp = rhi::LoadOp::Clear;
        invalidUsage.discardContents = true;
        CommandEncoder discardEncoder = std::move(MakeEncoder(*device, allocator.Context()).Value());
        invalidCtx.encoder = &discardEncoder;
        NOVA_CHECK(context, invalidPipeline.Render(invalidCtx).Code() == ErrorCode::InvalidArgument);
        NOVA_CHECK(context, discardEncoder.CommandCount() == 0 && invalidPipeline.StateTracker().CommitCount() == 0);
        OpenPass openPass("Open", texture3.value, view3);
        RenderPipeline openPipeline;
        NOVA_CHECK(context, openPipeline.Initialize(allocator.Context()).IsOk());
        NOVA_CHECK(context, openPipeline.RegisterPass(&openPass).IsOk());
        CommandEncoder openEncoder = std::move(MakeEncoder(*device, allocator.Context()).Value());
        RenderContext openCtx;
        openCtx.device = device.Get();
        openCtx.encoder = &openEncoder;
        const Result<void> openResult = openPipeline.Render(openCtx);
        NOVA_CHECK(context, openResult.IsErr() && openResult.Code() == ErrorCode::InvalidState);
        NOVA_CHECK(context, openPipeline.AbortedCount() == 1 && openEncoder.CommandCount() == 0 &&
                                   !openEncoder.InRenderPass());
    }
    NOVA_CHECK(context, allocator.ActiveBlocks() == 0);
}

void Pass03OffscreenAndFeedback(TestContext& context) {
    TestAllocator allocator;
    {
        auto created = MakeDevice(allocator.Context());
        NOVA_CHECK(context, created.IsOk());
        if (created.IsErr()) return;
        Unique<rhi::NullDevice> device = std::move(created.Value());
        RenderTarget target;
        RenderTargetDesc desc;
        desc.extent = rhi::Extent2D{64, 64};
        desc.colorFormat = rhi::Format::RGBA8Unorm;
        desc.hasDepth = true;
        desc.depthFormat = rhi::Format::D32Float;
        desc.sampleCount = 1;
        NOVA_CHECK(context, target.Create(*device, desc).IsOk());
        NOVA_CHECK(context, target.IsValid() && target.HasDepth() && target.Extent().width == 64 &&
                                   target.Extent().height == 64 && target.Generation() == 1);
        NOVA_CHECK(context, target.Create(*device, desc).Code() == ErrorCode::InvalidState);
        NOVA_CHECK(context, device->GetTextureDesc(target.ColorTexture()).IsOk() &&
                                   device->GetTextureDesc(target.DepthTexture()).IsOk());
        ClearColorPass offscreenClear("OffscreenClear", PassSlot::PreWorld2D, target.ColorTexture().value,
                                      target.ColorView());
        offscreenClear.includeDepth = true;
        offscreenClear.depthRaw = target.DepthTexture().value;
        offscreenClear.depthView = target.DepthView();
        SampleTexturePass offscreenSample("OffscreenSample", PassSlot::World2DOpaque, target.ColorTexture().value);
        RenderPipeline pipeline;
        NOVA_CHECK(context, pipeline.Initialize(allocator.Context()).IsOk());
        NOVA_CHECK(context, pipeline.RegisterPass(&offscreenSample).IsOk());
        NOVA_CHECK(context, pipeline.RegisterPass(&offscreenClear).IsOk());
        CommandEncoder encoder = std::move(MakeEncoder(*device, allocator.Context()).Value());
        RenderContext ctx;
        ctx.device = device.Get();
        ctx.encoder = &encoder;
        NOVA_CHECK(context, pipeline.Render(ctx).IsOk());
        NOVA_CHECK(context, offscreenClear.executeCount == 1 && offscreenSample.executeCount == 1);
        Result<rhi::CommandBuffer> buffer = encoder.Finish();
        NOVA_CHECK(context, buffer.IsOk());
        if (buffer.IsOk()) {
            NOVA_CHECK(context, buffer.Value().CommandCount() == 4 &&
                                       buffer.Value().Barriers().Size() == 3);
            if (buffer.Value().Barriers().Size() == 3) {
                const rhi::Barrier& colorToSample = buffer.Value().Barriers()[2];
                NOVA_CHECK(context, colorToSample.kind == rhi::ResourceKind::Texture &&
                                           colorToSample.handle == target.ColorTexture().value &&
                                           colorToSample.oldLayout == rhi::ResourceLayout::ColorAttachment &&
                                           colorToSample.newLayout == rhi::ResourceLayout::ShaderReadOnly);
            }
            NOVA_CHECK(context, device->Submit(buffer.Value()).IsOk());
            NOVA_CHECK(context, device->Stats().barriersRecorded == 3);
        }
        const Result<rhi::ResourceSnapshot> sampled =
                pipeline.StateTracker().Query(rhi::ResourceKind::Texture, target.ColorTexture().value, 0, 0,
                                              rhi::TextureAspect::Color);
        const Result<rhi::ResourceSnapshot> depthState =
                pipeline.StateTracker().Query(rhi::ResourceKind::Texture, target.DepthTexture().value, 0, 0,
                                              rhi::TextureAspect::Depth);
        NOVA_CHECK(context, sampled.IsOk() && sampled.Value().layout == rhi::ResourceLayout::ShaderReadOnly &&
                                   sampled.Value().contentsValid && sampled.Value().hasReaders &&
                                   !sampled.Value().lastWasWrite);
        NOVA_CHECK(context, depthState.IsOk() &&
                                   depthState.Value().layout == rhi::ResourceLayout::DepthStencilAttachment &&
                                   depthState.Value().contentsValid && depthState.Value().lastWasWrite);

        // Same texture as attachment and sampled source in the same pass is rejected.
        FeedbackPass feedback("Feedback", PassSlot::World2DOpaque, target.ColorTexture().value, target.ColorView());
        RenderPipeline feedbackPipeline;
        NOVA_CHECK(context, feedbackPipeline.Initialize(allocator.Context()).IsOk());
        NOVA_CHECK(context, feedbackPipeline.RegisterPass(&feedback).IsOk());
        CommandEncoder feedbackEncoder = std::move(MakeEncoder(*device, allocator.Context()).Value());
        RenderContext feedbackCtx;
        feedbackCtx.device = device.Get();
        feedbackCtx.encoder = &feedbackEncoder;
        const Result<void> feedbackResult = feedbackPipeline.Render(feedbackCtx);
        NOVA_CHECK(context, feedbackResult.IsErr() &&
                                   feedbackResult.Code() == ErrorCode::InvalidState);
        NOVA_CHECK(context, StringView(feedbackPipeline.LastFailedPassName()) == StringView("Feedback"));
        NOVA_CHECK(context, feedback.executeCount == 0 && feedbackEncoder.CommandCount() == 0 &&
                                   feedbackPipeline.AbortedCount() == 1);
        const Result<rhi::ResourceSnapshot> untouched =
                feedbackPipeline.StateTracker().Query(rhi::ResourceKind::Texture,
                                                      target.ColorTexture().value);
        NOVA_CHECK(context, untouched.IsOk() && !untouched.Value().contentsValid &&
                                   untouched.Value().layout == rhi::ResourceLayout::Undefined);
        FeedbackPass loadFeedback("LoadFeedback", PassSlot::World2DOpaque, target.ColorTexture().value,
                                  target.ColorView());
        loadFeedback.loadInsteadOfClear = true;
        RenderPipeline loadFeedbackPipeline;
        NOVA_CHECK(context, loadFeedbackPipeline.Initialize(allocator.Context()).IsOk());
        NOVA_CHECK(context, loadFeedbackPipeline.RegisterPass(&loadFeedback).IsOk());
        CommandEncoder loadFeedbackEncoder = std::move(MakeEncoder(*device, allocator.Context()).Value());
        RenderContext loadFeedbackCtx;
        loadFeedbackCtx.device = device.Get();
        loadFeedbackCtx.encoder = &loadFeedbackEncoder;
        NOVA_CHECK(context, loadFeedbackPipeline.Render(loadFeedbackCtx).IsErr());
        NOVA_CHECK(context, loadFeedback.executeCount == 0);

        const rhi::TextureHandle colorTexture = target.ColorTexture();
        const rhi::TextureHandle depthTexture = target.DepthTexture();
        const rhi::TextureViewHandle colorView = target.ColorView();
        NOVA_CHECK(context, target.Destroy(*device).IsOk());
        NOVA_CHECK(context, !target.IsValid());
        NOVA_CHECK(context, device->GetTextureDesc(colorTexture).Code() == ErrorCode::InvalidHandle);
        NOVA_CHECK(context, device->GetTextureDesc(depthTexture).Code() == ErrorCode::InvalidHandle);
        NOVA_CHECK(context, device->GetTextureViewDesc(colorView).Code() == ErrorCode::InvalidHandle);

        // The tracker still remembers the old image as readable after destruction.
        // A declaration-only sample must fail before Execute, even with no draw.
        offscreenClear.enabled = false;
        CommandEncoder staleEncoder = std::move(MakeEncoder(*device, allocator.Context()).Value());
        ctx.encoder = &staleEncoder;
        NOVA_CHECK(context, pipeline.Render(ctx).Code() == ErrorCode::InvalidHandle);
        NOVA_CHECK(context, pipeline.LastFailedPassName() == offscreenSample.Name() &&
                                    offscreenSample.executeCount == 1 && staleEncoder.CommandCount() == 0 &&
                                    pipeline.StateTracker().CommitCount() == 1);

        rhi::TextureHandle replacement;
        rhi::TextureViewHandle replacementView;
        NOVA_CHECK(context, MakeSimpleTarget(*device, 32, 32, replacement, replacementView));
        offscreenClear.enabled = true;
        offscreenClear.includeDepth = false;
        offscreenClear.textureRaw = replacement.value;
        offscreenClear.view = replacementView;
        offscreenSample.textureRaw = replacement.value;
        CommandEncoder retryEncoder = std::move(MakeEncoder(*device, allocator.Context()).Value());
        ctx.encoder = &retryEncoder;
        NOVA_CHECK(context, pipeline.Render(ctx).IsOk());
        NOVA_CHECK(context, pipeline.LastFailedPassName().IsEmpty() && offscreenSample.executeCount == 2 &&
                                    pipeline.StateTracker().CommitCount() == 2);
        Result<rhi::CommandBuffer> retryBuffer = retryEncoder.Finish();
        NOVA_CHECK(context, retryBuffer.IsOk() && device->Submit(retryBuffer.Value()).IsOk());
    }
    NOVA_CHECK(context, allocator.ActiveBlocks() == 0);
}

void Pass04ViewportScalingAndZeroArea(TestContext& context) {
    Viewport viewport;
    NOVA_CHECK(context, viewport.SetReferenceExtent(1280, 720).IsOk());
    NOVA_CHECK(context, viewport.SetRect(0, 0, 1280, 720).IsOk());
    NOVA_CHECK(context, viewport.SetTargetExtent(rhi::Extent2D{1280, 720}).IsOk());
    NOVA_CHECK(context, !viewport.IsEmpty());
    rhi::ViewportRect resolved = viewport.Resolve();
    NOVA_CHECK(context, resolved.x == 0.0f && resolved.y == 0.0f && resolved.width == 1280.0f &&
                               resolved.height == 720.0f && resolved.minDepth == 0.0f &&
                               resolved.maxDepth == 1.0f);
    NOVA_CHECK(context, viewport.ContainsPixel(1279, 719) && !viewport.ContainsPixel(1280, 719));
    const rhi::ViewportRect offscreen = viewport.ResolveForTarget(rhi::Extent2D{640, 360});
    NOVA_CHECK(context, offscreen.width == 640.0f && offscreen.height == 360.0f);
    NOVA_CHECK(context, viewport.TargetExtent().width == 1280 && viewport.TargetExtent().height == 720 &&
                               viewport.Resolve().width == 1280.0f);
    NOVA_CHECK(context, viewport.SetScale(0.5f).IsOk());
    NOVA_CHECK(context, viewport.Resolve().width == 640.0f && viewport.Resolve().height == 360.0f);
    NOVA_CHECK(context, viewport.ResolveForTarget(rhi::Extent2D{640, 360}).width == 320.0f &&
                               viewport.ResolveForTarget(rhi::Extent2D{640, 360}).height == 180.0f);
    NOVA_CHECK(context, viewport.SetScale(0.0f).Code() == ErrorCode::InvalidArgument);
    NOVA_CHECK(context, viewport.SetScale(-1.0f).IsErr());
    NOVA_CHECK(context, viewport.SetReferenceExtent(1280, 0).IsErr());
    NOVA_CHECK(context, viewport.SetRect(-1, 0, 10, 10).IsErr());
    NOVA_CHECK(context, viewport.SetRect(100, 100, 200, 100).IsOk());
    NOVA_CHECK(context, viewport.SetScale(1.0f).IsOk());
    resolved = viewport.Resolve();
    NOVA_CHECK(context, resolved.x == 100.0f && resolved.y == 100.0f && resolved.width == 200.0f &&
                               resolved.height == 100.0f);
    const rhi::Rect2D scissor = viewport.ScissorForTarget(rhi::Extent2D{1280, 720});
    NOVA_CHECK(context, scissor.x == 100 && scissor.y == 100 && scissor.width == 200 &&
                               scissor.height == 100);
    NOVA_CHECK(context, viewport.SetRect(0, 0, 0, 100).IsOk() && viewport.IsEmpty());
    NOVA_CHECK(context, viewport.SetRect(0, 0, 1280, 720).IsOk() && !viewport.IsEmpty());
    viewport.SetEnabled(false);
    NOVA_CHECK(context, viewport.IsEmpty() && viewport.Resolve().width == 0.0f);
    viewport.SetEnabled(true);
    NOVA_CHECK(context, viewport.SetTargetExtent(rhi::Extent2D{0, 0}).IsOk() && viewport.IsEmpty());
    NOVA_CHECK(context, viewport.ScissorForTarget(rhi::Extent2D{0, 0}).width == 0);
    NOVA_CHECK(context, !viewport.ContainsPixel(0, 0));
    NOVA_CHECK(context, viewport.SetTargetExtent(rhi::Extent2D{1280, 720}).IsOk() && !viewport.IsEmpty());

    Canvas canvas;
    NOVA_CHECK(context, canvas.SetLogicalSize(640, 360).IsOk());
    NOVA_CHECK(context, canvas.SetTargetExtent(rhi::Extent2D{1280, 720}).IsOk());
    NOVA_CHECK(context, canvas.Scale() == 2.0f && !canvas.IsEmpty());
    rhi::Rect2D canvasViewport = canvas.ResolvedViewportRect();
    NOVA_CHECK(context, canvasViewport.width == 1280 && canvasViewport.height == 720);
    NOVA_CHECK(context, canvas.SetClipRect(100, 50, 200, 100).IsOk());
    rhi::Rect2D clip = canvas.ResolvedClipRect();
    NOVA_CHECK(context, clip.x == 200 && clip.y == 100 && clip.width == 400 && clip.height == 200);
    NOVA_CHECK(context, canvas.ContainsPixel(250, 150) && !canvas.ContainsPixel(100, 50));
    NOVA_CHECK(context, canvas.SetTargetExtent(rhi::Extent2D{1920, 1080}).IsOk());
    NOVA_CHECK(context, canvas.Scale() == 3.0f);
    clip = canvas.ResolvedClipRect();
    NOVA_CHECK(context, clip.x == 300 && clip.y == 150 && clip.width == 600 && clip.height == 300);
    NOVA_CHECK(context, canvas.SetViewportRect(10, 20, 100, 50).IsOk());
    canvasViewport = canvas.ResolvedViewportRect();
    NOVA_CHECK(context, canvasViewport.x == 30 && canvasViewport.y == 60 &&
                               canvasViewport.width == 300 && canvasViewport.height == 150);
    NOVA_CHECK(context, canvas.SetClipRect(0, 0, 640, 360).IsOk());
    clip = canvas.ResolvedClipRect();
    NOVA_CHECK(context, clip.x == 30 && clip.y == 60 && clip.width == 300 && clip.height == 150);
    NOVA_CHECK(context, canvas.SetClipRect(-1, 0, 10, 10).IsErr());
    NOVA_CHECK(context, canvas.SetViewportScale(0.0f).IsErr());
    NOVA_CHECK(context, canvas.SetViewportScale(0.5f).IsOk());
    canvasViewport = canvas.ResolvedViewportRect();
    NOVA_CHECK(context, canvasViewport.width == 150 && canvasViewport.height == 75);
    NOVA_CHECK(context, canvas.SetLogicalSize(0, 0).IsOk() && canvas.IsEmpty());
    NOVA_CHECK(context, canvas.SetLogicalSize(640, 360).IsOk() && !canvas.IsEmpty());

    // Zero-area viewport skips the frame and recovers when restored.
    TestAllocator allocator;
    {
        auto created = MakeDevice(allocator.Context());
        NOVA_CHECK(context, created.IsOk());
        if (created.IsErr()) return;
        Unique<rhi::NullDevice> device = std::move(created.Value());
        rhi::TextureHandle texture;
        rhi::TextureViewHandle view;
        NOVA_CHECK(context, MakeSimpleTarget(*device, 64, 64, texture, view));
        ClearColorPass clearPass("Clear", PassSlot::PreWorld2D, texture.value, view);
        RenderPipeline pipeline;
        NOVA_CHECK(context, pipeline.Initialize(allocator.Context()).IsOk());
        NOVA_CHECK(context, pipeline.RegisterPass(&clearPass).IsOk());
        Viewport activeViewport;
        NOVA_CHECK(context, activeViewport.SetRect(0, 0, 64, 64).IsOk());
        NOVA_CHECK(context, activeViewport.SetTargetExtent(rhi::Extent2D{0, 0}).IsOk());
        NOVA_CHECK(context, activeViewport.IsEmpty());
        CommandEncoder skippedEncoder = std::move(MakeEncoder(*device, allocator.Context()).Value());
        RenderContext ctx;
        ctx.device = device.Get();
        ctx.encoder = &skippedEncoder;
        ctx.activeViewport = &activeViewport;
        NOVA_CHECK(context, pipeline.Render(ctx).IsOk());
        NOVA_CHECK(context, pipeline.LastExecutedPassCount() == 0 && clearPass.executeCount == 0 &&
                                   skippedEncoder.CommandCount() == 0 && pipeline.RenderCount() == 0);
        Result<rhi::CommandBuffer> skippedBuffer = skippedEncoder.Finish();
        NOVA_CHECK(context, skippedBuffer.IsOk() && skippedBuffer.Value().IsEmpty() &&
                                   device->Submit(skippedBuffer.Value()).IsOk());
        NOVA_CHECK(context, activeViewport.SetTargetExtent(rhi::Extent2D{64, 64}).IsOk() &&
                                   !activeViewport.IsEmpty());
        CommandEncoder resumedEncoder = std::move(MakeEncoder(*device, allocator.Context()).Value());
        ctx.encoder = &resumedEncoder;
        NOVA_CHECK(context, pipeline.Render(ctx).IsOk());
        NOVA_CHECK(context, pipeline.LastExecutedPassCount() == 1 && clearPass.executeCount == 1 &&
                                   pipeline.RenderCount() == 1 && resumedEncoder.CommandCount() == 3);
        Result<rhi::CommandBuffer> resumedBuffer = resumedEncoder.Finish();
        NOVA_CHECK(context, resumedBuffer.IsOk() &&
                                   device->Submit(resumedBuffer.Value()).IsOk());
        NOVA_CHECK(context, device->Stats().renderPasses == 1);
    }
    NOVA_CHECK(context, allocator.ActiveBlocks() == 0);
}

void Pass05WindowTargetRebuild(TestContext& context) {
    TestAllocator allocator;
    {
        auto created = MakeDevice(allocator.Context());
        NOVA_CHECK(context, created.IsOk());
        if (created.IsErr()) return;
        Unique<rhi::NullDevice> device = std::move(created.Value());
        WindowRenderTargets window;
        NOVA_CHECK(context, !window.IsValid());
        NOVA_CHECK(context, window.Resize(*device, rhi::Extent2D{800, 600}).IsOk());
        NOVA_CHECK(context, window.IsValid() && window.Extent().width == 800 &&
                                   window.Extent().height == 600 && window.Generation() == 1 &&
                                   window.ResizeCount() == 1);
        const rhi::TextureHandle oldColor = window.Current().ColorTexture();
        const rhi::TextureViewHandle oldColorView = window.Current().ColorView();
        const rhi::TextureHandle oldDepth = window.Current().DepthTexture();
        const rhi::TextureViewHandle oldDepthView = window.Current().DepthView();
        NOVA_CHECK(context, device->GetTextureDesc(oldColor).IsOk() &&
                                   device->GetTextureDesc(oldDepth).IsOk());
        NOVA_CHECK(context, device->LiveTextureCount() == 2 && device->LiveTextureViewCount() == 2);
        CommandEncoder encoder = std::move(MakeEncoder(*device, allocator.Context()).Value());
        Result<rhi::CommandBuffer> empty = encoder.Finish();
        NOVA_CHECK(context, empty.IsOk());
        const Result<rhi::SubmissionToken> oldToken = device->Submit(empty.Value());
        NOVA_CHECK(context, oldToken.IsOk() && oldToken.Value().value == 1);
        const u64 createdBefore = device->Stats().resourcesCreated;
        const u64 destroyedBefore = device->Stats().resourcesDestroyed;
        NOVA_CHECK(context, window.Resize(*device, rhi::Extent2D{1024, 768}).IsOk());
        NOVA_CHECK(context, window.IsValid() && window.Extent().width == 1024 &&
                                   window.Extent().height == 768 && window.Generation() == 2 &&
                                   window.ResizeCount() == 2);
        NOVA_CHECK(context, window.Current().ColorTexture() != oldColor &&
                                   window.Current().ColorView() != oldColorView);
        const Result<rhi::NormalizedTextureDesc> newColorDesc =
                device->GetTextureDesc(window.Current().ColorTexture());
        NOVA_CHECK(context, newColorDesc.IsOk() && newColorDesc.Value().extent.width == 1024 &&
                                   newColorDesc.Value().extent.height == 768);
        NOVA_CHECK(context, device->GetTextureDesc(oldColor).Code() == ErrorCode::InvalidHandle);
        NOVA_CHECK(context, device->GetTextureViewDesc(oldColorView).Code() == ErrorCode::InvalidHandle);
        NOVA_CHECK(context, device->GetTextureDesc(oldDepth).Code() == ErrorCode::InvalidHandle);
        NOVA_CHECK(context, device->GetTextureViewDesc(oldDepthView).Code() == ErrorCode::InvalidHandle);
        // Old backend resources are retained until the old submission completes.
        NOVA_CHECK(context, device->Stats().resourcesCreated == createdBefore + 4);
        NOVA_CHECK(context, device->Stats().resourcesDestroyed == destroyedBefore);
        NOVA_CHECK(context, device->PendingDeferredCount() == 4);
        NOVA_CHECK(context, device->LiveTextureCount() == 2 && device->LiveTextureViewCount() == 2);
        device->CompleteSubmissionsUpTo(oldToken.Value().value);
        NOVA_CHECK(context, device->Stats().resourcesDestroyed == destroyedBefore + 4);
        NOVA_CHECK(context, device->PendingDeferredCount() == 0);
        NOVA_CHECK(context, device->Stats().liveResources == 4);
        NOVA_CHECK(context, device->GetTextureDesc(oldColor).Code() == ErrorCode::InvalidHandle);
        device->CompleteAllSubmissions();
        NOVA_CHECK(context, device->Stats().resourcesDestroyed == destroyedBefore + 4);
        // Zero extent releases the current targets and a later resize recreates them.
        NOVA_CHECK(context, window.Resize(*device, rhi::Extent2D{0, 0}).IsOk());
        NOVA_CHECK(context, !window.IsValid() && window.Extent().width == 0 &&
                                   window.Extent().height == 0 && window.ResizeCount() == 3);
        NOVA_CHECK(context, device->Stats().liveResources == 0 &&
                                   device->LiveTextureCount() == 0 &&
                                   device->LiveTextureViewCount() == 0);
        NOVA_CHECK(context, window.Resize(*device, rhi::Extent2D{640, 360}).IsOk());
        NOVA_CHECK(context, window.IsValid() && window.Extent().width == 640 &&
                                   window.Current().Extent().width == 640 &&
                                   device->Stats().liveResources == 4 &&
                                   window.Generation() == 4);
        NOVA_CHECK(context, window.Release(*device).IsOk());
        NOVA_CHECK(context, !window.IsValid() && device->Stats().liveResources == 0);
        NOVA_CHECK(context, window.Release(*device).IsOk());
    }
    NOVA_CHECK(context, allocator.ActiveBlocks() == 0);
}

void Core01MaterialWorldAndPipelineCache(TestContext& context) {
    TestAllocator allocatorA;
    TestAllocator allocatorB;
    {
        auto createdA = MakeDevice(allocatorA.Context());
        NOVA_CHECK(context, createdA.IsOk());
        if (createdA.IsErr()) return;
        Unique<rhi::NullDevice> deviceA = std::move(createdA.Value());
        NoopPass pass("Noop", PassSlot::PreWorld2D);
        (void)pass;
        const Result<rhi::ShaderModuleHandle> vsA =
                deviceA->CreateShaderModule(rhi::ShaderModuleDesc{StringView(), rhi::ShaderStage::Vertex,
                                                                  StringView("main"), StringView("src")});
        const Result<rhi::ShaderModuleHandle> fsA =
                deviceA->CreateShaderModule(rhi::ShaderModuleDesc{StringView(), rhi::ShaderStage::Fragment,
                                                                  StringView("main"), StringView("src")});
        rhi::PipelineLayoutDesc emptyLayoutDesc;
        emptyLayoutDesc.layouts = Span<const rhi::BindGroupLayoutHandle>();
        const Result<rhi::PipelineLayoutHandle> layoutA = deviceA->CreatePipelineLayout(emptyLayoutDesc);
        NOVA_CHECK(context, vsA.IsOk() && fsA.IsOk() && layoutA.IsOk());
        if (vsA.IsErr() || fsA.IsErr() || layoutA.IsErr()) return;
        rhi::VertexBufferLayout buffer;
        buffer.slot = 0;
        buffer.stride = 16;
        rhi::VertexAttribute attribute;
        attribute.location = 0;
        attribute.bufferSlot = 0;
        attribute.format = rhi::VertexFormat::Float32x4;
        attribute.offset = 0;
        rhi::VertexLayoutDesc vertexLayout;
        vertexLayout.buffers = Span<const rhi::VertexBufferLayout>(&buffer, 1);
        vertexLayout.attributes = Span<const rhi::VertexAttribute>(&attribute, 1);
        rhi::ColorTargetState color;
        color.format = rhi::Format::RGBA8Unorm;
        rhi::RenderPipelineDesc pipelineDesc;
        pipelineDesc.layout = layoutA.Value();
        pipelineDesc.vertexShader = vsA.Value();
        pipelineDesc.fragmentShader = fsA.Value();
        pipelineDesc.vertexLayout = vertexLayout;
        pipelineDesc.colorTargets = Span<const rhi::ColorTargetState>(&color, 1);
        const rhi::PipelineKey128 keyPost = PipelineCache::ComputeKey(ShaderDomain::PostProcess, pipelineDesc);
        NOVA_CHECK(context, keyPost.IsValid() &&
                                   PipelineCache::ComputeKey(ShaderDomain::PostProcess, pipelineDesc) == keyPost);
        rhi::RenderPipelineDesc relabeled = pipelineDesc;
        relabeled.label = StringView("other label");
        NOVA_CHECK(context, PipelineCache::ComputeKey(ShaderDomain::PostProcess, relabeled) == keyPost);
        NOVA_CHECK(context, PipelineCache::ComputeKey(ShaderDomain::Canvas2D, pipelineDesc) != keyPost);
        rhi::RenderPipelineDesc changedDepth = pipelineDesc;
        changedDepth.depthStencil.format = rhi::Format::D32Float;
        changedDepth.depthStencil.depthWriteEnabled = true;
        changedDepth.depthStencil.depthCompare = rhi::CompareOp::Less;
        NOVA_CHECK(context, PipelineCache::ComputeKey(ShaderDomain::PostProcess, changedDepth) != keyPost);
        rhi::RenderPipelineDesc changedBlend = pipelineDesc;
        rhi::ColorTargetState blendTarget = color;
        blendTarget.blend.enabled = true;
        changedBlend.colorTargets = Span<const rhi::ColorTargetState>(&blendTarget, 1);
        NOVA_CHECK(context, PipelineCache::ComputeKey(ShaderDomain::PostProcess, changedBlend) != keyPost);
        rhi::RenderPipelineDesc changedVertex = pipelineDesc;
        rhi::VertexBufferLayout wider = buffer;
        wider.stride = 20;
        changedVertex.vertexLayout.buffers = Span<const rhi::VertexBufferLayout>(&wider, 1);
        NOVA_CHECK(context, PipelineCache::ComputeKey(ShaderDomain::PostProcess, changedVertex) != keyPost);
        NOVA_CHECK(context, StringView(ShaderDomainName(ShaderDomain::Canvas2D)) == StringView("Canvas2D"));
        NOVA_CHECK(context, StringView(ShaderDomainName(static_cast<ShaderDomain>(1))) == StringView("Unknown"));
        NOVA_CHECK(context, StringView(ShaderDomainName(ShaderDomain::PostProcess)) ==
                                   StringView("PostProcess"));
        NOVA_CHECK(context, StringView(ShaderDomainName(ShaderDomain::ParticleSimulation)) ==
                                   StringView("ParticleSimulation"));

        PipelineCache cache;
        NOVA_CHECK(context, cache.Initialize(allocatorA.Context(), *deviceA).IsOk());
        const auto retired = static_cast<ShaderDomain>(1);
        NOVA_CHECK(context, !PipelineCache::ComputeKey(retired, pipelineDesc).IsValid());
        NOVA_CHECK(context, cache.GetOrCreate(retired, pipelineDesc).Code() == ErrorCode::InvalidArgument);
        const Result<rhi::RenderPipelineHandle> first = cache.GetOrCreate(ShaderDomain::PostProcess, pipelineDesc);
        NOVA_CHECK(context, first.IsOk());
        if (first.IsErr()) return;
        NOVA_CHECK(context, deviceA->Stats().pipelineCompilations == 1 && cache.Misses() == 1 &&
                                   cache.Hits() == 0 && cache.Size() == 1);
        const Result<rhi::RenderPipelineHandle> hit =
                cache.GetOrCreate(ShaderDomain::PostProcess, relabeled);
        NOVA_CHECK(context, hit.IsOk() && hit.Value() == first.Value() &&
                                   deviceA->Stats().pipelineCompilations == 1 && cache.Hits() == 1);
        const Result<rhi::RenderPipelineHandle> second =
                cache.GetOrCreate(ShaderDomain::Canvas2D, pipelineDesc);
        NOVA_CHECK(context, second.IsOk() && second.Value() != first.Value() &&
                                   deviceA->Stats().pipelineCompilations == 2 && cache.Misses() == 2 &&
                                   cache.Size() == 2);
        const Result<rhi::RenderPipelineHandle> depthPipeline =
                cache.GetOrCreate(ShaderDomain::PostProcess, changedDepth);
        NOVA_CHECK(context, depthPipeline.IsOk() && depthPipeline.Value() != first.Value() &&
                                   deviceA->Stats().pipelineCompilations == 3 && cache.Size() == 3);

        Material material;
        const rhi::BindGroupHandle noGroups[1] = {};
        NOVA_CHECK(context, material.Initialize(allocatorA.Context(), StringView("Retired"), retired,
                                                first.Value(), {}, {}).Code() == ErrorCode::InvalidArgument);
        const Result<void> materialInit =
                material.Initialize(allocatorA.Context(), StringView("DefaultMat"), ShaderDomain::PostProcess,
                                    first.Value(), rhi::BindGroupLayoutHandle(),
                                    Span<const rhi::BindGroupHandle>());
        NOVA_CHECK(context, materialInit.IsOk());
        NOVA_CHECK(context, material.IsValid() && material.Name() == StringView("DefaultMat") &&
                                   material.Domain() == ShaderDomain::PostProcess &&
                                   material.Pipeline() == first.Value() && material.BindGroupCount() == 0);
        NOVA_CHECK(context, material.BindGroup(0).Code() == ErrorCode::NotFound);
        (void)noGroups;
        Material badMaterial;
        NOVA_CHECK(context, badMaterial.Initialize(allocatorA.Context(), StringView(), ShaderDomain::Canvas2D,
                                                   first.Value(), rhi::BindGroupLayoutHandle(),
                                                   Span<const rhi::BindGroupHandle>())
                                   .IsErr());
        NOVA_CHECK(context, badMaterial.Initialize(allocatorA.Context(), StringView("Bad"),
                                                   ShaderDomain::Canvas2D, rhi::RenderPipelineHandle(),
                                                   rhi::BindGroupLayoutHandle(),
                                                   Span<const rhi::BindGroupHandle>())
                                   .IsErr());

        RenderWorld world;
        NOVA_CHECK(context, world.Initialize(allocatorA.Context()).IsOk());
        world.SetFrameIndex(7);
        NOVA_CHECK(context, world.AddItem(100, &material, 2).IsOk());
        NOVA_CHECK(context, world.ItemCount() == 1 && world.FrameIndex() == 7);
        const RenderWorld::Item* item = world.TryItem(0);
        NOVA_CHECK(context, item != nullptr && item->objectId == 100 && item->material == &material &&
                                   item->layer == 2);
        NOVA_CHECK(context, world.AddItem(101, nullptr).IsErr());
        world.Clear();
        NOVA_CHECK(context, world.ItemCount() == 0 && world.FrameIndex() == 7);

        // Device rebuild: old handles fail cross-context and new cache misses once.
        auto createdB = MakeDevice(allocatorB.Context());
        NOVA_CHECK(context, createdB.IsOk());
        if (createdB.IsErr()) return;
        Unique<rhi::NullDevice> deviceB = std::move(createdB.Value());
        NOVA_CHECK(context, deviceB->GetEpoch() != deviceA->GetEpoch());
        NOVA_CHECK(context, deviceB->GetRenderPipelineInfo(first.Value()).Code() ==
                                   ErrorCode::CrossContext);
        const Result<rhi::ShaderModuleHandle> vsB =
                deviceB->CreateShaderModule(rhi::ShaderModuleDesc{StringView(), rhi::ShaderStage::Vertex,
                                                                  StringView("main"), StringView("src")});
        const Result<rhi::ShaderModuleHandle> fsB =
                deviceB->CreateShaderModule(rhi::ShaderModuleDesc{StringView(), rhi::ShaderStage::Fragment,
                                                                  StringView("main"), StringView("src")});
        const Result<rhi::PipelineLayoutHandle> layoutB = deviceB->CreatePipelineLayout(emptyLayoutDesc);
        NOVA_CHECK(context, vsB.IsOk() && fsB.IsOk() && layoutB.IsOk());
        if (vsB.IsErr() || fsB.IsErr() || layoutB.IsErr()) return;
        rhi::RenderPipelineDesc pipelineDescB = pipelineDesc;
        pipelineDescB.layout = layoutB.Value();
        pipelineDescB.vertexShader = vsB.Value();
        pipelineDescB.fragmentShader = fsB.Value();
        PipelineCache cacheB;
        NOVA_CHECK(context, cacheB.Initialize(allocatorB.Context(), *deviceB).IsOk());
        const Result<rhi::RenderPipelineHandle> rebuilt =
                cacheB.GetOrCreate(ShaderDomain::PostProcess, pipelineDescB);
        NOVA_CHECK(context, rebuilt.IsOk() && rebuilt.Value() != first.Value() &&
                                   rebuilt.Value().DeviceEpoch() == deviceB->GetEpoch() &&
                                   deviceB->Stats().pipelineCompilations == 1 && cacheB.Misses() == 1);
        const Result<rhi::RenderPipelineHandle> rebuiltHit =
                cacheB.GetOrCreate(ShaderDomain::PostProcess, pipelineDescB);
        NOVA_CHECK(context, rebuiltHit.IsOk() && rebuiltHit.Value() == rebuilt.Value() &&
                                   deviceB->Stats().pipelineCompilations == 1 && cacheB.Hits() == 1);
        NOVA_CHECK(context, deviceB->GetRenderPipelineInfo(first.Value()).Code() ==
                                   ErrorCode::CrossContext);

        deviceA->SimulateDeviceLost(ErrorCode::DeviceLost);
        NOVA_CHECK(context, cache.GetOrCreate(ShaderDomain::PostProcess, pipelineDesc).Code() ==
                                   ErrorCode::DeviceLost);
        cache.Clear();
        NOVA_CHECK(context, cache.Size() == 0);
    }
    NOVA_CHECK(context, allocatorA.ActiveBlocks() == 0 && allocatorB.ActiveBlocks() == 0);
}

// ---- C09-01 RenderGraph Tests ---------------------------------------------

rhi::u64 FakeMonotonicClockNs(void* userData) noexcept {
    rhi::u64* counter = static_cast<rhi::u64*>(userData);
    *counter += 1000u;
    return *counter;
}

struct CountingUsagePass final : IRenderPass {
    const char* name = "Counting";
    PassSlot slot = PassSlot::PreWorld2D;
    bool enabled = true;
    PassUsage usages[8]{};
    u32 usageCount = 0;
    mutable u32 describeCount = 0;
    u32 executeCount = 0;

    CountingUsagePass(const char* passName, PassSlot passSlot) : name(passName), slot(passSlot) {}
    void ClearUsages() noexcept { usageCount = 0; }
    void AddUsage(const PassUsage& u) noexcept {
        if (usageCount < 8u) {
            usages[usageCount++] = u;
        }
    }
    [[nodiscard]] StringView Name() const override { return StringView(name); }
    [[nodiscard]] PassSlot Slot() const override { return slot; }
    [[nodiscard]] bool IsEnabled(const RenderContext&) const override { return enabled; }
    [[nodiscard]] Result<void> DescribeUses(const RenderContext&, PassUsageList& out) const override {
        ++describeCount;
        for (u32 i = 0; i < usageCount; ++i) {
            const Result<void> added = out.Add(usages[i]);
            if (added.IsErr()) {
                return added;
            }
        }
        return Result<void>::Success();
    }
    [[nodiscard]] Result<void> Execute(RenderContext&) override {
        ++executeCount;
        return Result<void>::Success();
    }
};

struct CustomExecPass final : IRenderPass {
    using ExecFn = Result<void> (*)(RenderContext&, void*) noexcept;

    const char* name = "Custom";
    PassSlot slot = PassSlot::World2DOpaque;
    bool enabled = true;
    PassUsage usages[8]{};
    u32 usageCount = 0;
    ExecFn execFn = nullptr;
    void* userData = nullptr;
    mutable u32 describeCount = 0;
    u32 executeCount = 0;

    CustomExecPass(const char* passName, PassSlot passSlot) : name(passName), slot(passSlot) {}
    void ClearUsages() noexcept { usageCount = 0; }
    void AddUsage(const PassUsage& u) noexcept {
        if (usageCount < 8u) {
            usages[usageCount++] = u;
        }
    }
    [[nodiscard]] StringView Name() const override { return StringView(name); }
    [[nodiscard]] PassSlot Slot() const override { return slot; }
    [[nodiscard]] bool IsEnabled(const RenderContext&) const override { return enabled; }
    [[nodiscard]] Result<void> DescribeUses(const RenderContext&, PassUsageList& out) const override {
        ++describeCount;
        for (u32 i = 0; i < usageCount; ++i) {
            const Result<void> added = out.Add(usages[i]);
            if (added.IsErr()) {
                return added;
            }
        }
        return Result<void>::Success();
    }
    [[nodiscard]] Result<void> Execute(RenderContext& ctx) override {
        ++executeCount;
        if (execFn != nullptr) {
            return execFn(ctx, userData);
        }
        return Result<void>::Success();
    }
};

void C0901FrozenInputEdgesAndBarrierMerge(TestContext& context) {
    TestAllocator allocator;
    {
        auto created = MakeDevice(allocator.Context());
        NOVA_CHECK(context, created.IsOk());
        if (created.IsErr()) return;
        Unique<rhi::NullDevice> device = std::move(created.Value());

        // 2-mip, 2-layer texture to verify subresource independence and BarrierCompiler::Merge.
        rhi::TextureDesc texDesc{};
        texDesc.dimension = rhi::TextureDimension::Dim2D;
        texDesc.format = rhi::Format::RGBA8Unorm;
        texDesc.extent = rhi::Extent3D{64, 64, 1};
        texDesc.mipLevels = 2;
        texDesc.arrayLayers = 2;
        texDesc.sampleCount = 1;
        texDesc.usage = rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::Sampled | rhi::TextureUsage::CopyDst;
        const Result<rhi::TextureHandle> texRes = device->CreateTexture(texDesc);
        NOVA_CHECK(context, texRes.IsOk());
        if (texRes.IsErr()) return;
        const rhi::TextureHandle tex = texRes.Value();

        rhi::BufferDesc bufDesc{};
        bufDesc.size = 256;
        bufDesc.usage = rhi::BufferUsage::CopySrc | rhi::BufferUsage::CopyDst | rhi::BufferUsage::Vertex;
        bufDesc.memory = rhi::MemoryType::CPUToGPU;
        const Result<rhi::BufferHandle> bufRes = device->CreateBuffer(bufDesc);
        NOVA_CHECK(context, bufRes.IsOk());
        if (bufRes.IsErr()) return;
        const rhi::BufferHandle buf = bufRes.Value();

        // 1. 4-pass graph on mip0/layer0: Clear -> SampleA -> SampleB -> Clear, plus 1 disabled pass.
        CountingUsagePass p0("ClearFirst", PassSlot::PreWorld2D);
        p0.AddUsage(PassUsage::ColorAttachmentClear(tex.value, rhi::StoreOp::Store, 0, 0));
        CountingUsagePass p1("SampleA", PassSlot::World2DOpaque);
        p1.AddUsage(PassUsage::SampledTextureRead(tex.value, rhi::PipelineStage::FragmentShader, 0, 1, 0, 1));
        CountingUsagePass p2("SampleB", PassSlot::PostProcess);
        p2.AddUsage(PassUsage::SampledTextureRead(tex.value, rhi::PipelineStage::FragmentShader, 0, 1, 0, 1));
        CountingUsagePass p3("ClearAgain", PassSlot::Overlay);
        p3.AddUsage(PassUsage::ColorAttachmentClear(tex.value, rhi::StoreOp::Store, 0, 0));
        CountingUsagePass pDisabled("Disabled", PassSlot::ScreenCanvasUI);
        pDisabled.enabled = false;
        pDisabled.AddUsage(PassUsage::SampledTextureRead(tex.value));

        RenderPipeline pipeline;
        NOVA_CHECK(context, pipeline.Initialize(allocator.Context(), 16, 64).IsOk());
        // Register out of slot order.
        NOVA_CHECK(context, pipeline.RegisterPass(&p3).IsOk());
        NOVA_CHECK(context, pipeline.RegisterPass(&pDisabled).IsOk());
        NOVA_CHECK(context, pipeline.RegisterPass(&p2).IsOk());
        NOVA_CHECK(context, pipeline.RegisterPass(&p0).IsOk());
        NOVA_CHECK(context, pipeline.RegisterPass(&p1).IsOk());

        rhi::u64 clockTick = 1000u;
        CommandEncoder encoder = std::move(MakeEncoder(*device, allocator.Context()).Value());
        RenderContext ctx{};
        ctx.device = device.Get();
        ctx.encoder = &encoder;
        ctx.frameIndex = 1u;
        ctx.clockNowNs = &FakeMonotonicClockNs;
        ctx.clockUserData = &clockTick;

        NOVA_CHECK(context, pipeline.Render(ctx).IsOk());
        // DescribeUses called exactly once per enabled pass, zero for disabled pass.
        NOVA_CHECK(context, p0.describeCount == 1u && p1.describeCount == 1u && p2.describeCount == 1u &&
                                   p3.describeCount == 1u && pDisabled.describeCount == 0u);
        NOVA_CHECK(context, pipeline.LastExecutedPassCount() == 4u);

        // Verify exact dependency edges: RAW(0->1), RAW(0->2), WAR(1->3), WAR(2->3), WAW(0->3). No 1->2 edge!
        const Span<const PassDependencyEdge> edges = pipeline.CompiledEdges();
        bool raw01 = false;
        bool raw02 = false;
        bool war13 = false;
        bool war23 = false;
        bool waw03 = false;
        bool bad12 = false;
        for (size_t i = 0; i < edges.Size(); ++i) {
            const PassDependencyEdge& e = edges[i];
            if (e.fromPassIndex == 0 && e.toPassIndex == 1 && e.kind == DependencyKind::ReadAfterWrite) raw01 = true;
            if (e.fromPassIndex == 0 && e.toPassIndex == 2 && e.kind == DependencyKind::ReadAfterWrite) raw02 = true;
            if (e.fromPassIndex == 1 && e.toPassIndex == 3 && e.kind == DependencyKind::WriteAfterRead) war13 = true;
            if (e.fromPassIndex == 2 && e.toPassIndex == 3 && e.kind == DependencyKind::WriteAfterRead) war23 = true;
            if (e.fromPassIndex == 0 && e.toPassIndex == 3 && e.kind == DependencyKind::WriteAfterWrite) waw03 = true;
            if (e.fromPassIndex == 1 && e.toPassIndex == 2) bad12 = true;
        }
        NOVA_CHECK(context, edges.Size() == 5u && raw01 && raw02 && war13 && war23 && waw03 && !bad12);

        // Verify resource lifetime first=0, last=3 and offscreen peak bytes > 0.
        const Span<const ResourceLifetimeEntry> lifetimes = pipeline.CompiledLifetimes();
        NOVA_CHECK(context, lifetimes.Size() == 1u);
        if (lifetimes.Size() == 1u) {
            NOVA_CHECK(context, lifetimes[0].handle == tex.value && lifetimes[0].firstPassIndex == 0u &&
                                       lifetimes[0].lastPassIndex == 3u && lifetimes[0].written && lifetimes[0].read &&
                                       lifetimes[0].isOffscreenAttachment && lifetimes[0].estimatedBytes > 0u);
        }
        const FramePlanStats& stats = pipeline.LastPlanStats();
        NOVA_CHECK(context, stats.compileDurationAvailable && stats.compileDurationNs > 0u &&
                                   stats.edgeCount == 5u && stats.offscreenTexturePeakBytes > 0u &&
                                   !stats.cacheHit &&
                                   HasInvalidation(stats.invalidationReasons, PlanInvalidationReason::InitialCompile));

        // 2. Disjoint buffer byte ranges [0,64) vs [64,128) and disjoint texture mips/layers emit 0 edges.
        RenderPipeline disjointPipe;
        NOVA_CHECK(context, disjointPipe.Initialize(allocator.Context(), 16, 64).IsOk());
        CountingUsagePass d0("Disjoint0", PassSlot::PreWorld2D);
        d0.AddUsage(PassUsage::BufferWrite(buf.value, rhi::PipelineStage::Transfer, rhi::AccessFlags::TransferWrite,
                                           0u, 64u));
        d0.AddUsage(PassUsage::ColorAttachmentClear(tex.value, rhi::StoreOp::Store, 0, 0));
        CountingUsagePass d1("Disjoint1", PassSlot::World2DOpaque);
        d1.AddUsage(PassUsage::BufferWrite(buf.value, rhi::PipelineStage::Transfer, rhi::AccessFlags::TransferWrite,
                                           64u, 64u));
        d1.AddUsage(PassUsage::ColorAttachmentClear(tex.value, rhi::StoreOp::Store, 1, 0));
        d1.AddUsage(PassUsage::ColorAttachmentClear(tex.value, rhi::StoreOp::Store, 0, 1));
        NOVA_CHECK(context, disjointPipe.RegisterPass(&d0).IsOk());
        NOVA_CHECK(context, disjointPipe.RegisterPass(&d1).IsOk());
        CommandEncoder disjointEnc = std::move(MakeEncoder(*device, allocator.Context()).Value());
        ctx.encoder = &disjointEnc;
        NOVA_CHECK(context, disjointPipe.Render(ctx).IsOk());
        NOVA_CHECK(context, disjointPipe.CompiledEdges().Size() == 0u);

        // 3. BarrierCompiler::Merge coalesces adjacent mip barriers (mip 0..1 on layer 0 -> 1 merged barrier).
        RenderPipeline mergePipe;
        NOVA_CHECK(context, mergePipe.Initialize(allocator.Context(), 16, 64).IsOk());
        CountingUsagePass m0("MergeAllMips", PassSlot::PreWorld2D);
        rhi::ResourceUse fullMipsWrite = rhi::MakeTextureUse(
                tex.value, 0, 2, 0, 1, rhi::TextureAspect::Color, rhi::PipelineStage::Transfer,
                rhi::AccessFlags::TransferWrite, rhi::ResourceLayout::CopyDst, true, false, true, true, false);
        m0.AddUsage(PassUsage::FromUse(fullMipsWrite));
        NOVA_CHECK(context, mergePipe.RegisterPass(&m0).IsOk());
        CommandEncoder mergeEnc = std::move(MakeEncoder(*device, allocator.Context()).Value());
        ctx.encoder = &mergeEnc;
        NOVA_CHECK(context, mergePipe.Render(ctx).IsOk());
        NOVA_CHECK(context, mergePipe.LastPlanStats().rawBarrierCount == 2u &&
                                   mergePipe.LastPlanStats().barrierCount == 1u);
    }
    NOVA_CHECK(context, allocator.ActiveBlocks() == 0);
}

void C0902ReverseChecksAndNegativeRejections(TestContext& context) {
    TestAllocator allocator;
    {
        auto created = MakeDevice(allocator.Context());
        NOVA_CHECK(context, created.IsOk());
        if (created.IsErr()) return;
        Unique<rhi::NullDevice> device = std::move(created.Value());

        // Create 2-mip, 2-layer texture + distinct subresource views.
        rhi::TextureDesc texDesc{};
        texDesc.dimension = rhi::TextureDimension::Dim2D;
        texDesc.format = rhi::Format::RGBA8Unorm;
        texDesc.extent = rhi::Extent3D{64, 64, 1};
        texDesc.mipLevels = 2;
        texDesc.arrayLayers = 2;
        texDesc.sampleCount = 1;
        texDesc.usage = rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::Sampled | rhi::TextureUsage::CopyDst;
        const rhi::TextureHandle tex = device->CreateTexture(texDesc).Value();

        rhi::TextureViewDesc v00Desc{};
        v00Desc.range.aspect = rhi::TextureAspect::Color;
        v00Desc.range.baseMipLevel = 0;
        v00Desc.range.mipLevelCount = 1;
        v00Desc.range.baseArrayLayer = 0;
        v00Desc.range.layerCount = 1;
        const rhi::TextureViewHandle viewMip0Layer0 = device->CreateTextureView(tex, v00Desc).Value();

        rhi::TextureViewDesc v10Desc{};
        v10Desc.range.aspect = rhi::TextureAspect::Color;
        v10Desc.range.baseMipLevel = 1;
        v10Desc.range.mipLevelCount = 1;
        v10Desc.range.baseArrayLayer = 0;
        v10Desc.range.layerCount = 1;
        const rhi::TextureViewHandle viewMip1Layer0 = device->CreateTextureView(tex, v10Desc).Value();

        rhi::TextureViewDesc v01Desc{};
        v01Desc.range.aspect = rhi::TextureAspect::Color;
        v01Desc.range.baseMipLevel = 0;
        v01Desc.range.mipLevelCount = 1;
        v01Desc.range.baseArrayLayer = 1;
        v01Desc.range.layerCount = 1;
        const rhi::TextureViewHandle viewMip0Layer1 = device->CreateTextureView(tex, v01Desc).Value();

        rhi::TextureHandle targetTex;
        rhi::TextureViewHandle targetView;
        NOVA_CHECK(context, MakeSimpleTarget(*device, 32, 32, targetTex, targetView));

        // 1. Pre-Execute compile abort: Pass 0 valid, Pass 1 reads StoreOp::Discard output -> Pass 0 NEVER executes!
        {
            CountingUsagePass p0("DiscardWriter", PassSlot::PreWorld2D);
            p0.AddUsage(PassUsage::ColorAttachmentClear(targetTex.value, rhi::StoreOp::Discard));
            CountingUsagePass p1("ReaderAfterDiscard", PassSlot::World2DOpaque);
            p1.AddUsage(PassUsage::SampledTextureRead(targetTex.value));
            RenderPipeline pipe;
            NOVA_CHECK(context, pipe.Initialize(allocator.Context()).IsOk());
            NOVA_CHECK(context, pipe.RegisterPass(&p0).IsOk());
            NOVA_CHECK(context, pipe.RegisterPass(&p1).IsOk());
            CommandEncoder enc = std::move(MakeEncoder(*device, allocator.Context()).Value());
            RenderContext ctx{};
            ctx.device = device.Get();
            ctx.encoder = &enc;
            const Result<void> res = pipe.Render(ctx);
            NOVA_CHECK(context, res.IsErr() && res.Code() == ErrorCode::InvalidState);
            NOVA_CHECK(context, pipe.LastFailedPassName() == StringView("ReaderAfterDiscard"));
            NOVA_CHECK(context, pipe.LastFailure().resourceHandle == targetTex.value);
            NOVA_CHECK(context, p0.executeCount == 0u && p1.executeCount == 0u && enc.CommandCount() == 0u &&
                                       pipe.StateTracker().CommitCount() == 0u);
        }

        // 2. Bidirectional Store/Discard conflicts (Store+discardContents=true AND Discard+discardContents=false).
        {
            CountingUsagePass badStore("BadStoreDiscard", PassSlot::PreWorld2D);
            rhi::ResourceUse u1 = rhi::MakeTextureUse(
                    targetTex.value, 0, 1, 0, 1, rhi::TextureAspect::Color, rhi::PipelineStage::ColorAttachmentOutput,
                    rhi::AccessFlags::ColorAttachmentWrite, rhi::ResourceLayout::ColorAttachment, true, false, true,
                    true, true);
            badStore.AddUsage(PassUsage::FromUse(u1, true, rhi::LoadOp::Clear, rhi::StoreOp::Store));
            RenderPipeline pipe;
            NOVA_CHECK(context, pipe.Initialize(allocator.Context()).IsOk());
            NOVA_CHECK(context, pipe.RegisterPass(&badStore).IsOk());
            CommandEncoder enc = std::move(MakeEncoder(*device, allocator.Context()).Value());
            RenderContext ctx{};
            ctx.device = device.Get();
            ctx.encoder = &enc;
            NOVA_CHECK(context, pipe.Render(ctx).Code() == ErrorCode::InvalidArgument);
            NOVA_CHECK(context, badStore.executeCount == 0u && enc.CommandCount() == 0u);

            badStore.ClearUsages();
            rhi::ResourceUse u2 = u1;
            u2.discardContents = false;
            badStore.AddUsage(PassUsage::FromUse(u2, true, rhi::LoadOp::Clear, rhi::StoreOp::Discard));
            NOVA_CHECK(context, pipe.Render(ctx).Code() == ErrorCode::InvalidArgument);
            NOVA_CHECK(context, badStore.executeCount == 0u && enc.CommandCount() == 0u);
        }

        // 3. Same texture handle, DIFFERENT subresource (mip 1 bound as attachment while mip 0 declared) -> REJECTED!
        {
            struct AttData {
                rhi::TextureViewHandle view{};
                rhi::LoadOp loadOp = rhi::LoadOp::Clear;
                rhi::StoreOp storeOp = rhi::StoreOp::Store;
            };
            AttData data{viewMip1Layer0, rhi::LoadOp::Clear, rhi::StoreOp::Store};
            CustomExecPass mipMismatch("MipAttachmentMismatch", PassSlot::PreWorld2D);
            mipMismatch.AddUsage(PassUsage::ColorAttachmentClear(tex.value, rhi::StoreOp::Store, 0, 0));
            mipMismatch.userData = &data;
            mipMismatch.execFn = [](RenderContext& c, void* ud) noexcept -> Result<void> {
                const AttData* d = static_cast<const AttData*>(ud);
                RenderPassColorAttachment att{};
                att.view = d->view;
                att.loadOp = d->loadOp;
                att.storeOp = d->storeOp;
                RenderPassDesc rpd{};
                rpd.colorAttachments = Span<const RenderPassColorAttachment>(&att, 1);
                const Result<void> b = c.encoder->BeginRenderPass(rpd);
                return b.IsErr() ? b : c.encoder->EndRenderPass();
            };
            RenderPipeline pipe;
            NOVA_CHECK(context, pipe.Initialize(allocator.Context()).IsOk());
            NOVA_CHECK(context, pipe.RegisterPass(&mipMismatch).IsOk());
            CommandEncoder enc = std::move(MakeEncoder(*device, allocator.Context()).Value());
            RenderContext ctx{};
            ctx.device = device.Get();
            ctx.encoder = &enc;
            NOVA_CHECK(context, pipe.Render(ctx).Code() == ErrorCode::InvalidState);
            NOVA_CHECK(context, pipe.LastFailedPassName() == StringView("MipAttachmentMismatch") &&
                                       pipe.LastFailure().resourceHandle == tex.value && enc.CommandCount() == 0u);

            // Actual StoreOp::Discard when declared StoreOp::Store -> REJECTED!
            data.view = viewMip0Layer0;
            data.storeOp = rhi::StoreOp::Discard;
            NOVA_CHECK(context, pipe.Render(ctx).Code() == ErrorCode::InvalidState);
            NOVA_CHECK(context, enc.CommandCount() == 0u);

            // Fix to mip 0 + StoreOp::Store -> SUCCEEDS!
            data.storeOp = rhi::StoreOp::Store;
            NOVA_CHECK(context, pipe.Render(ctx).IsOk());
        }

        // 4. BindGroup TextureView layer mismatch (layer 1 bound while layer 0 declared) + UBO dynamic offset range mismatch!
        {
            rhi::BufferDesc uboDesc{};
            uboDesc.size = 512;
            uboDesc.usage = rhi::BufferUsage::Uniform | rhi::BufferUsage::CopyDst;
            uboDesc.memory = rhi::MemoryType::CPUToGPU;
            const rhi::BufferHandle ubo = device->CreateBuffer(uboDesc).Value();

            const rhi::SamplerHandle samp = device->CreateSampler(rhi::SamplerDesc{}).Value();
            const rhi::ShaderModuleHandle vs =
                    device->CreateShaderModule({StringView("vs"), rhi::ShaderStage::Vertex, StringView("main"),
                                                StringView("src")})
                            .Value();
            const rhi::ShaderModuleHandle fs =
                    device->CreateShaderModule({StringView("fs"), rhi::ShaderStage::Fragment, StringView("main"),
                                                StringView("src")})
                            .Value();
            const rhi::BindingLayoutEntry bglEntries[3] = {
                    {0, rhi::BindingType::UniformBuffer, rhi::ShaderStage::Fragment, 1},
                    {1, rhi::BindingType::SampledTexture, rhi::ShaderStage::Fragment, 1},
                    {2, rhi::BindingType::Sampler, rhi::ShaderStage::Fragment, 1},
            };
            const rhi::BindGroupLayoutHandle bgl =
                    device->CreateBindGroupLayout({StringView("bgl"), 0,
                                                   Span<const rhi::BindingLayoutEntry>(bglEntries, 3)})
                            .Value();
            const rhi::PipelineLayoutHandle pl =
                    device->CreatePipelineLayout({StringView("pl"), Span<const rhi::BindGroupLayoutHandle>(&bgl, 1)})
                            .Value();
            rhi::ColorTargetState colorTarget{};
            colorTarget.format = rhi::Format::RGBA8Unorm;
            rhi::RenderPipelineDesc rpd{};
            rpd.layout = pl;
            rpd.vertexShader = vs;
            rpd.fragmentShader = fs;
            rpd.colorTargets = Span<const rhi::ColorTargetState>(&colorTarget, 1);
            const rhi::RenderPipelineHandle rpo = device->CreateRenderPipeline(rpd).Value();

            const rhi::BindGroupEntry bgEntries[3] = {
                    {0, rhi::BindGroupResource::FromBuffer(ubo, 0, 256)},
                    {1, rhi::BindGroupResource::FromTextureView(viewMip0Layer1)},
                    {2, rhi::BindGroupResource::FromSampler(samp)},
            };
            const rhi::BindGroupHandle bgLayer1 =
                    device->CreateBindGroup({StringView("bgL1"), bgl, Span<const rhi::BindGroupEntry>(bgEntries, 3)})
                            .Value();

            struct DrawData {
                rhi::TextureViewHandle rtView{};
                rhi::RenderPipelineHandle pipe{};
                rhi::BindGroupHandle bg{};
                rhi::u32 dynOffset = 0u;
            };
            DrawData dd{targetView, rpo, bgLayer1, 0u};

            // Pre-initialize tex mip0 layer0 & layer1 and ubo [0,512) in tracker via Pass 0.
            CountingUsagePass initPass("Init", PassSlot::PreWorld2D);
            initPass.AddUsage(PassUsage::ColorAttachmentClear(tex.value, rhi::StoreOp::Store, 0, 0));
            initPass.AddUsage(PassUsage::ColorAttachmentClear(tex.value, rhi::StoreOp::Store, 0, 1));
            initPass.AddUsage(PassUsage::BufferWrite(ubo.value, rhi::PipelineStage::Transfer,
                                                     rhi::AccessFlags::TransferWrite, 0, 512));

            CustomExecPass drawPass("DrawSubresourceCheck", PassSlot::World2DOpaque);
            drawPass.userData = &dd;
            drawPass.execFn = [](RenderContext& c, void* ud) noexcept -> Result<void> {
                const DrawData* d = static_cast<const DrawData*>(ud);
                RenderPassColorAttachment att{};
                att.view = d->rtView;
                att.loadOp = rhi::LoadOp::Clear;
                att.storeOp = rhi::StoreOp::Store;
                RenderPassDesc passDesc{};
                passDesc.colorAttachments = Span<const RenderPassColorAttachment>(&att, 1);
                Result<void> s = c.encoder->BeginRenderPass(passDesc);
                if (s.IsOk()) s = c.encoder->SetPipeline(d->pipe);
                if (s.IsOk()) {
                    const rhi::u32 offs[1] = {d->dynOffset};
                    s = c.encoder->SetBindGroup(0, d->bg,
                                                d->dynOffset != 0u ? Span<const rhi::u32>(offs, 1)
                                                                   : Span<const rhi::u32>());
                }
                if (s.IsOk()) s = c.encoder->Draw(3, 1, 0, 0);
                if (s.IsOk()) s = c.encoder->EndRenderPass();
                return s;
            };

            RenderPipeline pipe;
            NOVA_CHECK(context, pipe.Initialize(allocator.Context()).IsOk());
            NOVA_CHECK(context, pipe.RegisterPass(&initPass).IsOk());
            NOVA_CHECK(context, pipe.RegisterPass(&drawPass).IsOk());

            // Subcase A: Declares layer 0, binds viewMip0Layer1 -> REJECTED!
            drawPass.ClearUsages();
            drawPass.AddUsage(PassUsage::ColorAttachmentClear(targetTex.value));
            drawPass.AddUsage(PassUsage::SampledTextureRead(tex.value, rhi::PipelineStage::FragmentShader, 0, 1, 0, 1));
            drawPass.AddUsage(PassUsage::BufferRead(ubo.value, rhi::PipelineStage::FragmentShader,
                                                    rhi::AccessFlags::UniformRead, 0, 256));
            CommandEncoder enc = std::move(MakeEncoder(*device, allocator.Context()).Value());
            RenderContext ctx{};
            ctx.device = device.Get();
            ctx.encoder = &enc;
            NOVA_CHECK(context, pipe.Render(ctx).Code() == ErrorCode::InvalidState);
            NOVA_CHECK(context, pipe.LastFailedPassName() == StringView("DrawSubresourceCheck") &&
                                       pipe.LastFailure().resourceHandle == tex.value && enc.CommandCount() == 0u);

            // Subcase B: Fix layer to 1, but pass dynamicOffset=256 (effective [256, 512)) while declaring [0, 256) -> REJECTED!
            drawPass.ClearUsages();
            drawPass.AddUsage(PassUsage::ColorAttachmentClear(targetTex.value));
            drawPass.AddUsage(PassUsage::SampledTextureRead(tex.value, rhi::PipelineStage::FragmentShader, 0, 1, 1, 1));
            drawPass.AddUsage(PassUsage::BufferRead(ubo.value, rhi::PipelineStage::FragmentShader,
                                                    rhi::AccessFlags::UniformRead, 0, 256));
            dd.dynOffset = 256u;
            NOVA_CHECK(context, pipe.Render(ctx).Code() == ErrorCode::InvalidState);
            NOVA_CHECK(context, pipe.LastFailure().resourceHandle == ubo.value && enc.CommandCount() == 0u);

            // Subcase C: Fix UBO declared range to [256, 256) -> SUCCEEDS!
            drawPass.ClearUsages();
            drawPass.AddUsage(PassUsage::ColorAttachmentClear(targetTex.value));
            drawPass.AddUsage(PassUsage::SampledTextureRead(tex.value, rhi::PipelineStage::FragmentShader, 0, 1, 1, 1));
            drawPass.AddUsage(PassUsage::BufferRead(ubo.value, rhi::PipelineStage::FragmentShader,
                                                    rhi::AccessFlags::UniformRead, 256, 256));
            NOVA_CHECK(context, pipe.Render(ctx).IsOk());
        }

        // 5. CopyBufferToBuffer wrong byte range & CopyBufferToTexture wrong mip -> REJECTED!
        {
            rhi::BufferDesc bdesc{};
            bdesc.size = 256;
            bdesc.usage = rhi::BufferUsage::CopySrc | rhi::BufferUsage::CopyDst;
            bdesc.memory = rhi::MemoryType::CPUToGPU;
            const rhi::BufferHandle srcBuf = device->CreateBuffer(bdesc).Value();
            const rhi::BufferHandle dstBuf = device->CreateBuffer(bdesc).Value();

            struct CopyData {
                rhi::BufferHandle src{};
                rhi::BufferHandle dst{};
                rhi::TextureHandle tex{};
                bool doTexCopy = false;
                u32 mip = 0u;
            };
            CopyData cd{srcBuf, dstBuf, tex, false, 1u};
            CountingUsagePass seedBuf("SeedBuf", PassSlot::PreWorld2D);
            seedBuf.AddUsage(PassUsage::BufferWrite(srcBuf.value, rhi::PipelineStage::Transfer,
                                                    rhi::AccessFlags::TransferWrite, 0, 256));
            CustomExecPass copyPass("CopyCheck", PassSlot::World2DOpaque);
            copyPass.userData = &cd;
            copyPass.execFn = [](RenderContext& c, void* ud) noexcept -> Result<void> {
                const CopyData* d = static_cast<const CopyData*>(ud);
                if (!d->doTexCopy) {
                    return c.encoder->CopyBufferToBuffer(d->src, 64, d->dst, 0, 64);
                }
                rhi::BufferTextureCopy copy{};
                copy.buffer = d->src;
                copy.bufferOffset = 0;
                copy.bytesPerRow = 16;
                copy.rowsPerImage = 4;
                copy.texture = d->tex;
                copy.mipLevel = d->mip;
                copy.arrayLayer = 0;
                copy.origin = rhi::Origin3D{0, 0, 0};
                copy.extent = rhi::Extent3D{4, 4, 1};
                return c.encoder->CopyBufferToTexture(copy);
            };
            RenderPipeline pipe;
            NOVA_CHECK(context, pipe.Initialize(allocator.Context()).IsOk());
            NOVA_CHECK(context, pipe.RegisterPass(&seedBuf).IsOk());
            NOVA_CHECK(context, pipe.RegisterPass(&copyPass).IsOk());

            // Declares src [0, 64) while CopyBufferToBuffer reads [64, 128) -> REJECTED!
            copyPass.AddUsage(PassUsage::BufferRead(srcBuf.value, rhi::PipelineStage::Transfer,
                                                    rhi::AccessFlags::TransferRead, 0, 64));
            copyPass.AddUsage(PassUsage::BufferWrite(dstBuf.value, rhi::PipelineStage::Transfer,
                                                     rhi::AccessFlags::TransferWrite, 0, 64));
            CommandEncoder enc = std::move(MakeEncoder(*device, allocator.Context()).Value());
            RenderContext ctx{};
            ctx.device = device.Get();
            ctx.encoder = &enc;
            NOVA_CHECK(context, pipe.Render(ctx).Code() == ErrorCode::InvalidState);
            NOVA_CHECK(context, pipe.LastFailure().resourceHandle == srcBuf.value && enc.CommandCount() == 0u);

            // Declares tex mip 0 write while CopyBufferToTexture writes mip 1 -> REJECTED!
            cd.doTexCopy = true;
            copyPass.ClearUsages();
            copyPass.AddUsage(PassUsage::BufferRead(srcBuf.value, rhi::PipelineStage::Transfer,
                                                    rhi::AccessFlags::TransferRead, 0, 64));
            copyPass.AddUsage(PassUsage::FromUse(rhi::MakeTextureUse(
                    tex.value, 0, 1, 0, 1, rhi::TextureAspect::Color, rhi::PipelineStage::Transfer,
                    rhi::AccessFlags::TransferWrite, rhi::ResourceLayout::CopyDst, true, false, false, false, false)));
            NOVA_CHECK(context, pipe.Render(ctx).Code() == ErrorCode::InvalidState);
            NOVA_CHECK(context, pipe.LastFailure().resourceHandle == tex.value && enc.CommandCount() == 0u);
        }
    }
    NOVA_CHECK(context, allocator.ActiveBlocks() == 0);
}

void C0903PlanCacheAndInvalidationBoundaries(TestContext& context) {
    TestAllocator allocator;
    {
        auto created = MakeDevice(allocator.Context());
        NOVA_CHECK(context, created.IsOk());
        if (created.IsErr()) return;
        Unique<rhi::NullDevice> device = std::move(created.Value());

        rhi::TextureHandle rtA;
        rhi::TextureViewHandle rtAView;
        NOVA_CHECK(context, MakeSimpleTarget(*device, 64, 64, rtA, rtAView));
        rhi::TextureHandle rtB;
        rhi::TextureViewHandle rtBView;
        NOVA_CHECK(context, MakeSimpleTarget(*device, 64, 64, rtB, rtBView));

        rhi::TextureDesc msaaDesc{};
        msaaDesc.dimension = rhi::TextureDimension::Dim2D;
        msaaDesc.format = rhi::Format::RGBA8Unorm;
        msaaDesc.extent = rhi::Extent3D{64, 64, 1};
        msaaDesc.mipLevels = 1;
        msaaDesc.arrayLayers = 1;
        msaaDesc.sampleCount = 4;
        msaaDesc.usage = rhi::TextureUsage::ColorAttachment;
        const rhi::TextureHandle rtMsaa = device->CreateTexture(msaaDesc).Value();

        rhi::BufferDesc bdesc{};
        bdesc.size = 256;
        bdesc.usage = rhi::BufferUsage::CopyDst | rhi::BufferUsage::Vertex;
        bdesc.memory = rhi::MemoryType::CPUToGPU;
        const rhi::BufferHandle buf = device->CreateBuffer(bdesc).Value();

        CountingUsagePass p0("P0", PassSlot::PreWorld2D);
        p0.AddUsage(PassUsage::ColorAttachmentClear(rtA.value));
        p0.AddUsage(PassUsage::BufferWrite(buf.value, rhi::PipelineStage::Transfer, rhi::AccessFlags::TransferWrite,
                                           0, 256));
        CountingUsagePass p1("P1", PassSlot::World2DOpaque);
        p1.AddUsage(PassUsage::SampledTextureRead(rtA.value));
        p1.AddUsage(PassUsage::BufferRead(buf.value, rhi::PipelineStage::VertexInput,
                                          rhi::AccessFlags::VertexBufferRead, 0, 64));
        CountingUsagePass pOpt("POpt", PassSlot::Overlay);
        pOpt.enabled = false;

        RenderPipeline pipeline;
        NOVA_CHECK(context, pipeline.Initialize(allocator.Context(), 16, 64).IsOk());
        NOVA_CHECK(context, pipeline.RegisterPass(&p0).IsOk());
        NOVA_CHECK(context, pipeline.RegisterPass(&p1).IsOk());
        NOVA_CHECK(context, pipeline.RegisterPass(&pOpt).IsOk());

        Viewport vp;
        NOVA_CHECK(context, vp.SetReferenceExtent(64, 64).IsOk());
        NOVA_CHECK(context, vp.SetRect(0, 0, 64, 64).IsOk());
        NOVA_CHECK(context, vp.SetTargetExtent(rhi::Extent2D{64, 64}).IsOk());

        CommandEncoder enc;
        rhi::CommandEncoderDescriptor encDesc{};
        encDesc.arenaCapacityBytes = 32768;
        NOVA_CHECK(context, enc.Initialize(*device, allocator.Context(), encDesc).IsOk());
        rhi::CommandBuffer cmdBuf;

        rhi::u64 clockTick = 0u;
        RenderContext ctx{};
        ctx.device = device.Get();
        ctx.encoder = &enc;
        ctx.activeViewport = &vp;
        ctx.sceneColorView = rtAView;
        ctx.swapchainView = rtBView;
        ctx.clockNowNs = &FakeMonotonicClockNs;
        ctx.clockUserData = &clockTick;

        // Frame 0: Initial compile (miss).
        ctx.frameIndex = 0u;
        NOVA_CHECK(context, pipeline.Render(ctx).IsOk());
        NOVA_CHECK(context, enc.FinishInto(cmdBuf).IsOk());
        NOVA_CHECK(context, !pipeline.LastPlanStats().cacheHit &&
                                   HasInvalidation(pipeline.LastPlanStats().invalidationReasons,
                                                   PlanInvalidationReason::InitialCompile));
        NOVA_CHECK(context, cmdBuf.Barriers().Size() > 0u &&
                                   cmdBuf.Barriers()[0].oldLayout == rhi::ResourceLayout::Undefined);

        // Frame 1: Warm cache hit -> verify cacheHit==true AND barriers recomputed from actual committed state!
        NOVA_CHECK(context, enc.Initialize(*device, allocator.Context(), encDesc).IsOk());
        ctx.frameIndex = 1u;
        NOVA_CHECK(context, pipeline.Render(ctx).IsOk());
        NOVA_CHECK(context, enc.FinishInto(cmdBuf).IsOk());
        NOVA_CHECK(context, pipeline.LastPlanStats().cacheHit &&
                                   pipeline.LastPlanStats().invalidationReasons == PlanInvalidationReason::None &&
                                   pipeline.LastPlanStats().cacheHitCount == 1u);
        // Committed state of rtA was ShaderReadOnly after Frame 0, so Frame 1 barrier transitions ShaderReadOnly->ColorAttachment!
        bool sawShaderReadToColor = false;
        for (size_t i = 0; i < cmdBuf.Barriers().Size(); ++i) {
            if (cmdBuf.Barriers()[i].handle == rtA.value &&
                cmdBuf.Barriers()[i].oldLayout == rhi::ResourceLayout::ShaderReadOnly &&
                cmdBuf.Barriers()[i].newLayout == rhi::ResourceLayout::ColorAttachment) {
                sawShaderReadToColor = true;
            }
        }
        NOVA_CHECK(context, sawShaderReadToColor);

        // Frame 2: Steady-state cache hit -> ZERO heap allocations!
        NOVA_CHECK(context, enc.Initialize(*device, allocator.Context(), encDesc).IsOk());
        const uint64_t allocsBefore = allocator.TotalAllocations();
        ctx.frameIndex = 2u;
        NOVA_CHECK(context, pipeline.Render(ctx).IsOk());
        NOVA_CHECK(context, enc.FinishInto(cmdBuf).IsOk());
        const uint64_t allocsAfter = allocator.TotalAllocations();
        NOVA_CHECK(context, pipeline.LastPlanStats().cacheHit && allocsAfter == allocsBefore);

        // Invalidation 1: ViewportChanged.
        NOVA_CHECK(context, vp.SetTargetExtent(rhi::Extent2D{128, 64}).IsOk());
        NOVA_CHECK(context, enc.Initialize(*device, allocator.Context(), encDesc).IsOk());
        NOVA_CHECK(context, pipeline.Render(ctx).IsOk());
        NOVA_CHECK(context, !pipeline.LastPlanStats().cacheHit &&
                                   HasInvalidation(pipeline.LastPlanStats().invalidationReasons,
                                                   PlanInvalidationReason::ViewportChanged));

        // Invalidation 2: TargetsChanged.
        ctx.swapchainView = rtAView;
        NOVA_CHECK(context, enc.Initialize(*device, allocator.Context(), encDesc).IsOk());
        NOVA_CHECK(context, pipeline.Render(ctx).IsOk());
        NOVA_CHECK(context, !pipeline.LastPlanStats().cacheHit &&
                                   HasInvalidation(pipeline.LastPlanStats().invalidationReasons,
                                                   PlanInvalidationReason::TargetsChanged));

        // Invalidation 3: ResourceVersionChanged (version hint).
        ctx.resourceVersionHint = 2u;
        NOVA_CHECK(context, enc.Initialize(*device, allocator.Context(), encDesc).IsOk());
        NOVA_CHECK(context, pipeline.Render(ctx).IsOk());
        NOVA_CHECK(context, !pipeline.LastPlanStats().cacheHit &&
                                   HasInvalidation(pipeline.LastPlanStats().invalidationReasons,
                                                   PlanInvalidationReason::ResourceVersionChanged));

        // Invalidation 4: AccessRangeChanged (buffer [0,64) -> [0,128)).
        p1.ClearUsages();
        p1.AddUsage(PassUsage::SampledTextureRead(rtA.value));
        p1.AddUsage(PassUsage::BufferRead(buf.value, rhi::PipelineStage::VertexInput,
                                          rhi::AccessFlags::VertexBufferRead, 0, 128));
        NOVA_CHECK(context, enc.Initialize(*device, allocator.Context(), encDesc).IsOk());
        NOVA_CHECK(context, pipeline.Render(ctx).IsOk());
        NOVA_CHECK(context, !pipeline.LastPlanStats().cacheHit &&
                                   HasInvalidation(pipeline.LastPlanStats().invalidationReasons,
                                                   PlanInvalidationReason::AccessRangeChanged));

        // Invalidation 5: AttachmentPolicyChanged (Clear -> Load).
        p0.ClearUsages();
        p0.AddUsage(PassUsage::ColorAttachmentLoad(rtA.value));
        p0.AddUsage(PassUsage::BufferWrite(buf.value, rhi::PipelineStage::Transfer, rhi::AccessFlags::TransferWrite,
                                           0, 256));
        NOVA_CHECK(context, enc.Initialize(*device, allocator.Context(), encDesc).IsOk());
        NOVA_CHECK(context, pipeline.Render(ctx).IsOk());
        NOVA_CHECK(context, !pipeline.LastPlanStats().cacheHit &&
                                   HasInvalidation(pipeline.LastPlanStats().invalidationReasons,
                                                   PlanInvalidationReason::AttachmentPolicyChanged));

        // Invalidation 6: EnabledPassesChanged.
        pOpt.enabled = true;
        NOVA_CHECK(context, enc.Initialize(*device, allocator.Context(), encDesc).IsOk());
        NOVA_CHECK(context, pipeline.Render(ctx).IsOk());
        NOVA_CHECK(context, !pipeline.LastPlanStats().cacheHit &&
                                   HasInvalidation(pipeline.LastPlanStats().invalidationReasons,
                                                   PlanInvalidationReason::EnabledPassesChanged));

        // Invalidation 7: PassRegistrationChanged.
        NOVA_CHECK(context, pipeline.UnregisterPass(&pOpt).IsOk());
        NOVA_CHECK(context, enc.Initialize(*device, allocator.Context(), encDesc).IsOk());
        NOVA_CHECK(context, pipeline.Render(ctx).IsOk());
        NOVA_CHECK(context, !pipeline.LastPlanStats().cacheHit &&
                                   HasInvalidation(pipeline.LastPlanStats().invalidationReasons,
                                                   PlanInvalidationReason::PassRegistrationChanged));

        // Invalidation 8: SampleCountChanged (1x -> 4x MSAA).
        p0.ClearUsages();
        p0.AddUsage(PassUsage::ColorAttachmentClear(rtMsaa.value));
        p0.AddUsage(PassUsage::BufferWrite(buf.value, rhi::PipelineStage::Transfer, rhi::AccessFlags::TransferWrite,
                                           0, 256));
        p1.enabled = false;
        NOVA_CHECK(context, enc.Initialize(*device, allocator.Context(), encDesc).IsOk());
        NOVA_CHECK(context, pipeline.Render(ctx).IsOk());
        NOVA_CHECK(context, !pipeline.LastPlanStats().cacheHit &&
                                   HasInvalidation(pipeline.LastPlanStats().invalidationReasons,
                                                   PlanInvalidationReason::SampleCountChanged));

        // Restore rtA & confirm cache hit, then DESTROY cached texture rtA -> rejected BEFORE Execute!
        p0.ClearUsages();
        p0.AddUsage(PassUsage::ColorAttachmentClear(rtA.value));
        p1.enabled = true;
        p1.ClearUsages();
        p1.AddUsage(PassUsage::SampledTextureRead(rtA.value));
        NOVA_CHECK(context, enc.Initialize(*device, allocator.Context(), encDesc).IsOk());
        NOVA_CHECK(context, pipeline.Render(ctx).IsOk());
        NOVA_CHECK(context, enc.Initialize(*device, allocator.Context(), encDesc).IsOk());
        NOVA_CHECK(context, pipeline.Render(ctx).IsOk());
        NOVA_CHECK(context, pipeline.LastPlanStats().cacheHit);

        const u32 p0ExecBefore = p0.executeCount;
        const u64 commitsBefore = pipeline.StateTracker().CommitCount();
        NOVA_CHECK(context, device->DestroyTextureView(rtAView).IsOk());
        NOVA_CHECK(context, device->DestroyTexture(rtA).IsOk());
        NOVA_CHECK(context, enc.Initialize(*device, allocator.Context(), encDesc).IsOk());
        const Result<void> staleRes = pipeline.Render(ctx);
        NOVA_CHECK(context, staleRes.IsErr() && staleRes.Code() == ErrorCode::InvalidHandle);
        NOVA_CHECK(context, p0.executeCount == p0ExecBefore && enc.CommandCount() == 0u &&
                                   pipeline.StateTracker().CommitCount() == commitsBefore &&
                                   pipeline.LastFailure().resourceHandle == rtA.value);

        // Recreate texture & retry on the same pipeline -> succeeds!
        rhi::TextureHandle rtA2;
        rhi::TextureViewHandle rtA2View;
        NOVA_CHECK(context, MakeSimpleTarget(*device, 64, 64, rtA2, rtA2View));
        p0.ClearUsages();
        p0.AddUsage(PassUsage::ColorAttachmentClear(rtA2.value));
        p1.ClearUsages();
        p1.AddUsage(PassUsage::SampledTextureRead(rtA2.value));
        ctx.sceneColorView = rtA2View;
        NOVA_CHECK(context, enc.Initialize(*device, allocator.Context(), encDesc).IsOk());
        NOVA_CHECK(context, pipeline.Render(ctx).IsOk());
        NOVA_CHECK(context, !pipeline.LastPlanStats().cacheHit &&
                                   HasInvalidation(pipeline.LastPlanStats().invalidationReasons,
                                                   PlanInvalidationReason::PreviousCompileFailed));

        // Invalidation 9: DeviceEpochChanged & CrossContext rejection.
        auto createdB = MakeDevice(allocator.Context());
        NOVA_CHECK(context, createdB.IsOk());
        if (createdB.IsErr()) return;
        Unique<rhi::NullDevice> deviceB = std::move(createdB.Value());
        CommandEncoder encB = std::move(MakeEncoder(*deviceB, allocator.Context()).Value());
        ctx.device = deviceB.Get();
        ctx.encoder = &encB;
        // Using deviceA's handle on deviceB must be rejected with CrossContext.
        NOVA_CHECK(context, pipeline.Render(ctx).Code() == ErrorCode::CrossContext);
        // Switching to deviceB's handle triggers DeviceEpochChanged (or PreviousCompileFailed) and succeeds!
        rhi::TextureHandle rtDevB;
        rhi::TextureViewHandle rtDevBView;
        NOVA_CHECK(context, MakeSimpleTarget(*deviceB, 64, 64, rtDevB, rtDevBView));
        p0.ClearUsages();
        p0.AddUsage(PassUsage::ColorAttachmentClear(rtDevB.value));
        p1.ClearUsages();
        p1.AddUsage(PassUsage::SampledTextureRead(rtDevB.value));
        ctx.sceneColorView = rtDevBView;
        ctx.swapchainView = rtDevBView;
        NOVA_CHECK(context, encB.Initialize(*deviceB, allocator.Context(), encDesc).IsOk());
        NOVA_CHECK(context, pipeline.Render(ctx).IsOk());
        NOVA_CHECK(context, pipeline.LastPlanStats().deviceEpoch == deviceB->GetEpoch());
    }
    NOVA_CHECK(context, allocator.ActiveBlocks() == 0);
}

void C0904DeferredAndSegmentedPartialSubmitFailure(TestContext& context) {
    TestAllocator allocator;
    {
        auto created = MakeDevice(allocator.Context());
        NOVA_CHECK(context, created.IsOk());
        if (created.IsErr()) return;
        Unique<rhi::NullDevice> device = std::move(created.Value());

        rhi::TextureHandle sceneRt;
        rhi::TextureViewHandle sceneRtView;
        NOVA_CHECK(context, MakeSimpleTarget(*device, 64, 64, sceneRt, sceneRtView));
        rhi::TextureHandle finalRt;
        rhi::TextureViewHandle finalRtView;
        NOVA_CHECK(context, MakeSimpleTarget(*device, 64, 64, finalRt, finalRtView));

        // Part A: deferStateCommit=true separates Render() from Submit() commit/abort.
        {
            ClearColorPass clearScene("ClearScene", PassSlot::World2DTransparent, sceneRt.value, sceneRtView);
            RenderPipeline pipe;
            NOVA_CHECK(context, pipe.Initialize(allocator.Context()).IsOk());
            NOVA_CHECK(context, pipe.RegisterPass(&clearScene).IsOk());

            CommandEncoder enc = std::move(MakeEncoder(*device, allocator.Context()).Value());
            RenderContext ctx{};
            ctx.device = device.Get();
            ctx.encoder = &enc;
            ctx.deferStateCommit = true;
            NOVA_CHECK(context, pipe.Render(ctx).IsOk());
            NOVA_CHECK(context, pipe.HasPendingSubmission() && pipe.StateTracker().CommitCount() == 0u);
            // Re-entering Render while submission pending is rejected.
            NOVA_CHECK(context, pipe.Render(ctx).Code() == ErrorCode::InvalidState);

            rhi::CommandBuffer cmd;
            NOVA_CHECK(context, enc.FinishInto(cmd).IsOk());
            device->SimulateNextSubmitFailure(ErrorCode::OutOfCapacity);
            NOVA_CHECK(context, device->Submit(cmd).Code() == ErrorCode::OutOfCapacity);
            pipe.AbortFrameSubmission();
            NOVA_CHECK(context, !pipe.HasPendingSubmission() && pipe.StateTracker().CommitCount() == 0u &&
                                       pipe.AbortedCount() == 1u);

            // Retry same frame -> Submit succeeds -> CommitFrameSubmission publishes state & token.
            NOVA_CHECK(context, enc.Initialize(*device, allocator.Context(), {}).IsOk());
            NOVA_CHECK(context, pipe.Render(ctx).IsOk());
            NOVA_CHECK(context, enc.FinishInto(cmd).IsOk());
            const Result<rhi::SubmissionToken> tok = device->Submit(cmd);
            NOVA_CHECK(context, tok.IsOk() && tok.Value().IsValid());
            NOVA_CHECK(context, pipe.CommitFrameSubmission(tok.Value()).IsOk());
            NOVA_CHECK(context, !pipe.HasPendingSubmission() && pipe.StateTracker().CommitCount() == 1u &&
                                       pipe.LastPlanStats().lastSubmittedToken == tok.Value());
        }

        // Part B: 2-segment frame where Segment 0 succeeds and Segment 1 fails via C07-01 SimulateNextSubmitPartialFailure!
        {
            ClearColorPass p0("SceneOffscreen", PassSlot::World2DTransparent, sceneRt.value, sceneRtView);

            struct CompositeData {
                rhi::TextureViewHandle finalView;
            };
            CompositeData compData{finalRtView};
            CustomExecPass p1("Composite", PassSlot::PostProcess);
            p1.AddUsage(PassUsage::SampledTextureRead(sceneRt.value));
            p1.AddUsage(PassUsage::ColorAttachmentClear(finalRt.value));
            p1.userData = &compData;
            p1.execFn = [](RenderContext& c, void* ud) noexcept -> Result<void> {
                const CompositeData* d = static_cast<const CompositeData*>(ud);
                RenderPassColorAttachment att{};
                att.view = d->finalView;
                att.loadOp = rhi::LoadOp::Clear;
                att.storeOp = rhi::StoreOp::Store;
                RenderPassDesc rpd{};
                rpd.colorAttachments = Span<const RenderPassColorAttachment>(&att, 1);
                const Result<void> b = c.encoder->BeginRenderPass(rpd);
                return b.IsErr() ? b : c.encoder->EndRenderPass();
            };

            LoadColorPass p2("UiOverlay", PassSlot::ScreenCanvasUI, finalRt.value, finalRtView);

            RenderPipeline pipe;
            NOVA_CHECK(context, pipe.Initialize(allocator.Context()).IsOk());
            NOVA_CHECK(context, pipe.RegisterPass(&p2).IsOk());
            NOVA_CHECK(context, pipe.RegisterPass(&p0).IsOk());
            NOVA_CHECK(context, pipe.RegisterPass(&p1).IsOk());

            CommandEncoder enc0 = std::move(MakeEncoder(*device, allocator.Context()).Value());
            CommandEncoder enc1 = std::move(MakeEncoder(*device, allocator.Context()).Value());
            rhi::CommandBuffer cmd0;
            rhi::CommandBuffer cmd1;
            FrameSegmentSpec segs[2]{};
            segs[0] = FrameSegmentSpec{0u, 1u, &enc0, &cmd0};
            segs[1] = FrameSegmentSpec{1u, 2u, &enc1, &cmd1};

            struct InjectCtx {
                rhi::NullDevice* dev;
                bool injectSecond;
            };
            InjectCtx inject{device.Get(), true};
            auto preSubmit = [](u32 segIdx, void* ud) noexcept -> Result<void> {
                InjectCtx* ic = static_cast<InjectCtx*>(ud);
                if (ic->injectSecond && segIdx == 1u) {
                    // Command 0 in cmd1 is CommandOp::Barriers; command 1 is BeginRenderPass(finalRt).
                    ic->dev->SimulateNextSubmitPartialFailure(2u, ErrorCode::InternalError);
                }
                return Result<void>::Success();
            };

            RenderContext ctx{};
            ctx.device = device.Get();
            ctx.frameIndex = 10u;
            SegmentedSubmitResult segRes{};
            const Result<void> failed =
                    pipe.ExecuteSegmentedFrame(ctx, Span<const FrameSegmentSpec>(segs, 2), preSubmit, &inject, segRes);
            NOVA_CHECK(context, failed.IsErr() && failed.Code() == ErrorCode::InternalError);
            // ONLY Segment 0 token is valid; partial frame NOT presented!
            NOVA_CHECK(context, segRes.totalSegments == 2u && segRes.succeededSegments == 1u &&
                                       segRes.failedSegmentIndex == 1u && segRes.lastValidPrefixToken.IsValid() &&
                                       !segRes.allSucceeded && !segRes.presented && segRes.partialExecutionSuspected);
            // C07-01: failed CommandBuffer is permanently marked partially executed and refuses re-submission.
            NOVA_CHECK(context, device->IsCommandBufferPartiallyExecuted(cmd1.Id()));
            NOVA_CHECK(context, device->Submit(cmd1).Code() == ErrorCode::InvalidState);
            // Affected write target (finalRt) is invalidated in BOTH device AND pipeline tracker, while Segment 0's sceneRt is valid!
            NOVA_CHECK(context, device->IsResourceContentsInvalidated(rhi::ResourceKind::Texture, finalRt.value));
            const Result<rhi::ResourceSnapshot> sceneSnap =
                    pipe.StateTracker().Query(rhi::ResourceKind::Texture, sceneRt.value);
            const Result<rhi::ResourceSnapshot> finalSnap =
                    pipe.StateTracker().Query(rhi::ResourceKind::Texture, finalRt.value);
            NOVA_CHECK(context, sceneSnap.IsOk() && sceneSnap.Value().contentsValid);
            NOVA_CHECK(context, finalSnap.IsOk() && !finalSnap.Value().contentsValid);

            // Attempting to Load finalRt without re-clearing is rejected!
            p0.enabled = false;
            p1.enabled = false;
            CommandEncoder badLoadEnc = std::move(MakeEncoder(*device, allocator.Context()).Value());
            ctx.encoder = &badLoadEnc;
            NOVA_CHECK(context, pipe.Render(ctx).Code() == ErrorCode::InvalidState);
            NOVA_CHECK(context, pipe.LastFailedPassName() == StringView("UiOverlay"));

            // Next full frame: Clear + Composite + UI succeeds across both segments and clears invalidation!
            p0.enabled = true;
            p1.enabled = true;
            inject.injectSecond = false;
            NOVA_CHECK(context, enc0.Initialize(*device, allocator.Context(), {}).IsOk());
            NOVA_CHECK(context, enc1.Initialize(*device, allocator.Context(), {}).IsOk());
            ctx.frameIndex = 11u;
            SegmentedSubmitResult recoveryRes{};
            NOVA_CHECK(context, pipe.ExecuteSegmentedFrame(ctx, Span<const FrameSegmentSpec>(segs, 2), preSubmit,
                                                           &inject, recoveryRes)
                                        .IsOk());
            NOVA_CHECK(context, recoveryRes.allSucceeded && recoveryRes.succeededSegments == 2u &&
                                       recoveryRes.lastValidPrefixToken.IsValid() &&
                                       recoveryRes.lastValidPrefixToken.value > segRes.lastValidPrefixToken.value);
            NOVA_CHECK(context, !device->IsResourceContentsInvalidated(rhi::ResourceKind::Texture, finalRt.value));
            const Result<rhi::ResourceSnapshot> recoveredFinal =
                    pipe.StateTracker().Query(rhi::ResourceKind::Texture, finalRt.value);
            NOVA_CHECK(context, recoveredFinal.IsOk() && recoveredFinal.Value().contentsValid);
        }
    }
    NOVA_CHECK(context, allocator.ActiveBlocks() == 0);
}

struct FlexibleG08Pass final : IRenderPass {
    const char* name = "Flex";
    PassSlot slot = PassSlot::World2DOpaque;
    bool enabled = true;
    PassFlags passFlags = PassFlags::None;
    bool provideRenderPassDesc = false;
    RenderPassAttachmentDesc rpDesc{};
    PassUsage usages[8]{};
    u32 usageCount = 0u;
    Result<void> (*execFn)(RenderContext&, void*) noexcept = nullptr;
    void* userData = nullptr;
    mutable u32 executeCount = 0u;

    FlexibleG08Pass(const char* passName, PassSlot passSlot, PassFlags flags = PassFlags::None) noexcept
        : name(passName), slot(passSlot), passFlags(flags) {}

    void ClearUsages() noexcept { usageCount = 0u; }
    void AddUsage(const PassUsage& u) noexcept {
        if (usageCount < 8u) {
            usages[usageCount++] = u;
        }
    }

    [[nodiscard]] StringView Name() const override { return StringView(name); }
    [[nodiscard]] PassSlot Slot() const override { return slot; }
    [[nodiscard]] bool IsEnabled(const RenderContext&) const override { return enabled; }
    [[nodiscard]] PassFlags Flags(const RenderContext&) const override { return passFlags; }
    [[nodiscard]] bool DescribeRenderPass(const RenderContext&, RenderPassAttachmentDesc& outDesc) const override {
        if (!provideRenderPassDesc) {
            return false;
        }
        outDesc = rpDesc;
        return true;
    }
    [[nodiscard]] Result<void> DescribeUses(const RenderContext&, PassUsageList& out) const override {
        for (u32 i = 0; i < usageCount; ++i) {
            const Result<void> s = out.Add(usages[i]);
            if (s.IsErr()) {
                return s;
            }
        }
        return Result<void>::Success();
    }
    [[nodiscard]] Result<void> Execute(RenderContext& ctx) override {
        ++executeCount;
        if (execFn != nullptr) {
            return execFn(ctx, userData);
        }
        return Result<void>::Success();
    }
};

void G0801DeadBranchCullingAndSideEffects(TestContext& context) {
    TestAllocator allocator;
    {
        auto created = MakeDevice(allocator.Context());
        NOVA_CHECK(context, created.IsOk());
        if (created.IsErr()) return;
        Unique<rhi::NullDevice> device = std::move(created.Value());

        rhi::TextureHandle transientA{};
        rhi::TextureViewHandle transientAView{};
        rhi::TextureHandle blurXTex{};
        rhi::TextureViewHandle blurXView{};
        rhi::TextureHandle blurYTex{};
        rhi::TextureViewHandle blurYView{};
        rhi::TextureHandle finalRt{};
        rhi::TextureViewHandle finalRtView{};
        NOVA_CHECK(context, MakeSimpleTarget(*device, 64, 64, transientA, transientAView));
        NOVA_CHECK(context, MakeSimpleTarget(*device, 64, 64, blurXTex, blurXView));
        NOVA_CHECK(context, MakeSimpleTarget(*device, 64, 64, blurYTex, blurYView));
        NOVA_CHECK(context, MakeSimpleTarget(*device, 64, 64, finalRt, finalRtView));

        rhi::BufferDesc uploadBufDesc{};
        uploadBufDesc.size = 256u;
        uploadBufDesc.usage = rhi::BufferUsage::Uniform | rhi::BufferUsage::CopyDst;
        uploadBufDesc.memory = rhi::MemoryType::CPUToGPU;
        const rhi::BufferHandle deadOnlyBuf = device->CreateBuffer(uploadBufDesc).Value();

        // 1. Minimal counterexample (docs/renderer-2d.md sec.4):
        //    Pass 0 (cullable) clears transientA, Pass 1 (cullable) clears transientA (WAW overwrite, no load),
        //    Pass 2 (PresentBlit side-effect) samples transientA -> Pass 0 MUST be culled!
        {
            FlexibleG08Pass p0("DeadProducer", PassSlot::PreWorld2D, PassFlags::AllowCulling);
            p0.AddUsage(PassUsage::TransientColorAttachmentClear(transientA.value));
            p0.AddUsage(PassUsage::BufferRead(deadOnlyBuf.value, rhi::PipelineStage::FragmentShader,
                                              rhi::AccessFlags::UniformRead, 0u, 64u));

            FlexibleG08Pass p1("LiveOverwriter", PassSlot::World2DOpaque, PassFlags::AllowCulling);
            p1.AddUsage(PassUsage::TransientColorAttachmentClear(transientA.value));

            FlexibleG08Pass p2("PresentRoot", PassSlot::PresentBlit, PassFlags::HasSideEffect);
            p2.AddUsage(PassUsage::SampledTextureRead(transientA.value));
            p2.AddUsage(PassUsage::ColorAttachmentClear(finalRt.value));

            RenderPipeline pipe;
            NOVA_CHECK(context, pipe.Initialize(allocator.Context()).IsOk());
            NOVA_CHECK(context, pipe.RegisterPass(&p0).IsOk());
            NOVA_CHECK(context, pipe.RegisterPass(&p1).IsOk());
            NOVA_CHECK(context, pipe.RegisterPass(&p2).IsOk());

            uint8_t uploadBytes[64]{};
            for (size_t i = 0; i < 64u; ++i) uploadBytes[i] = static_cast<uint8_t>(i + 1u);
            PlannedBufferUpload deadUpload{};
            deadUpload.buffer = deadOnlyBuf;
            deadUpload.offset = 0u;
            deadUpload.bytes = Span<const rhi::u8>(uploadBytes, 64u);
            deadUpload.beforePassIndex = 0u;
            deadUpload.exclusiveToPass = true;

            CommandEncoder enc = std::move(MakeEncoder(*device, allocator.Context()).Value());
            rhi::CommandBuffer cmd{};
            FrameSegmentSpec seg{0u, 3u, &enc, &cmd};
            RenderContext ctx{};
            ctx.device = device.Get();
            ctx.plannedUploads = Span<const PlannedBufferUpload>(&deadUpload, 1u);
            ctx.enableDeadPassCulling = true;

            const rhi::u64 uploadsBefore = device->Stats().uploadBytes;
            SegmentedSubmitResult res{};
            NOVA_CHECK(context,
                       pipe.ExecuteSegmentedFrame(ctx, Span<const FrameSegmentSpec>(&seg, 1u), nullptr, nullptr, res)
                               .IsOk());
            NOVA_CHECK(context, res.allSucceeded && p0.executeCount == 0u && p1.executeCount == 1u &&
                                       p2.executeCount == 1u);
            NOVA_CHECK(context, pipe.LastPlanStats().culledPassCount == 1u &&
                                       pipe.LastPlanStats().livePassCount == 2u &&
                                       pipe.LastPlanStats().skippedPlannedUploadCount == 1u);
            // Exclusive planned upload for culled pass MUST be skipped (0 WriteBuffer bytes)!
            NOVA_CHECK(context, device->Stats().uploadBytes == uploadsBefore);

            // When Pass 1 switches from Clear -> Load on transientA, Pass 0 becomes live (RAW consumer)!
            p1.ClearUsages();
            p1.AddUsage(PassUsage::TransientColorAttachmentLoad(transientA.value));
            NOVA_CHECK(context, enc.Initialize(*device, allocator.Context(), {}).IsOk());
            ctx.frameIndex = 1u;
            SegmentedSubmitResult loadRes{};
            NOVA_CHECK(context, pipe.ExecuteSegmentedFrame(ctx, Span<const FrameSegmentSpec>(&seg, 1u), nullptr,
                                                           nullptr, loadRes)
                                        .IsOk());
            NOVA_CHECK(context, loadRes.allSucceeded && p0.executeCount == 1u && p1.executeCount == 2u &&
                                       p2.executeCount == 2u);
            NOVA_CHECK(context, pipe.LastPlanStats().culledPassCount == 0u &&
                                       pipe.LastPlanStats().livePassCount == 3u &&
                                       pipe.LastPlanStats().skippedPlannedUploadCount == 0u);
            NOVA_CHECK(context, device->Stats().uploadBytes == uploadsBefore + 64u);

            // Intra-pass conflict (feedback loop) inside a DEAD cullable pass MUST STILL be rejected BEFORE culling!
            p1.ClearUsages();
            p1.AddUsage(PassUsage::TransientColorAttachmentClear(transientA.value));
            p1.AddUsage(PassUsage::SampledTextureRead(transientA.value));
            p2.enabled = false; // Even with root disabled (p1 would be culled), feedback loop MUST fail!
            NOVA_CHECK(context, enc.Initialize(*device, allocator.Context(), {}).IsOk());
            ctx.frameIndex = 2u;
            ctx.plannedUploads = {};
            SegmentedSubmitResult deadFbRes{};
            NOVA_CHECK(context, pipe.ExecuteSegmentedFrame(ctx, Span<const FrameSegmentSpec>(&seg, 1u), nullptr,
                                                           nullptr, deadFbRes)
                                        .Code() == ErrorCode::InvalidState);
            NOVA_CHECK(context, pipe.LastFailedPassName() == StringView("LiveOverwriter"));
        }

        // 2. Popup Blur chain (Path B): BlurX -> BlurY -> UI.
        //    When UI samples BlurY, both kept; when UI stops sampling BlurY, both culled;
        //    side-effect / readback / non-cullable passes are NEVER culled.
        {
            FlexibleG08Pass blurX("PopupBlurX", PassSlot::PostProcess, PassFlags::AllowCulling);
            blurX.AddUsage(PassUsage::TransientColorAttachmentClear(blurXTex.value));

            FlexibleG08Pass blurY("PopupBlurY", PassSlot::PostProcess, PassFlags::AllowCulling);
            blurY.AddUsage(PassUsage::SampledTextureRead(blurXTex.value));
            blurY.AddUsage(PassUsage::TransientColorAttachmentClear(blurYTex.value));

            FlexibleG08Pass ui("ScreenUI", PassSlot::ScreenCanvasUI, PassFlags::HasSideEffect);
            ui.AddUsage(PassUsage::SampledTextureRead(blurYTex.value));
            ui.AddUsage(PassUsage::ColorAttachmentClear(finalRt.value));

            FlexibleG08Pass readbackPass("ReadbackRoot", PassSlot::Overlay,
                                         PassFlags::AllowCulling | PassFlags::Readback);
            readbackPass.AddUsage(PassUsage::ReadbackTextureRead(finalRt.value));

            RenderPipeline pipe;
            NOVA_CHECK(context, pipe.Initialize(allocator.Context()).IsOk());
            NOVA_CHECK(context, pipe.RegisterPass(&blurX).IsOk());
            NOVA_CHECK(context, pipe.RegisterPass(&blurY).IsOk());
            NOVA_CHECK(context, pipe.RegisterPass(&ui).IsOk());
            NOVA_CHECK(context, pipe.RegisterPass(&readbackPass).IsOk());

            CommandEncoder enc = std::move(MakeEncoder(*device, allocator.Context()).Value());
            RenderContext ctx{};
            ctx.device = device.Get();
            ctx.encoder = &enc;
            ctx.enableDeadPassCulling = true;

            NOVA_CHECK(context, pipe.Render(ctx).IsOk());
            NOVA_CHECK(context, blurX.executeCount == 1u && blurY.executeCount == 1u && ui.executeCount == 1u &&
                                       readbackPass.executeCount == 1u && pipe.LastPlanStats().culledPassCount == 0u);

            // UI stops sampling BlurY -> BlurY AND BlurX both culled, UI + ReadbackRoot NEVER culled!
            ui.ClearUsages();
            ui.AddUsage(PassUsage::ColorAttachmentClear(finalRt.value));
            NOVA_CHECK(context, enc.Initialize(*device, allocator.Context(), {}).IsOk());
            ctx.frameIndex = 1u;
            NOVA_CHECK(context, pipe.Render(ctx).IsOk());
            NOVA_CHECK(context, blurX.executeCount == 1u && blurY.executeCount == 1u && ui.executeCount == 2u &&
                                       readbackPass.executeCount == 2u && pipe.LastPlanStats().culledPassCount == 2u &&
                                       pipe.LastPlanStats().livePassCount == 2u);

            // Control: enableDeadPassCulling = false keeps BlurX and BlurY alive.
            NOVA_CHECK(context, enc.Initialize(*device, allocator.Context(), {}).IsOk());
            ctx.frameIndex = 2u;
            ctx.enableDeadPassCulling = false;
            NOVA_CHECK(context, pipe.Render(ctx).IsOk());
            NOVA_CHECK(context, blurX.executeCount == 2u && blurY.executeCount == 2u &&
                                       pipe.LastPlanStats().culledPassCount == 0u);
        }
    }
    NOVA_CHECK(context, allocator.ActiveBlocks() == 0);
}

void G0802PlannedUploadsPreflightAndVersions(TestContext& context) {
    TestAllocator allocator;
    {
        auto created = MakeDevice(allocator.Context());
        NOVA_CHECK(context, created.IsOk());
        if (created.IsErr()) return;
        Unique<rhi::NullDevice> device = std::move(created.Value());

        rhi::TextureHandle rt0{};
        rhi::TextureViewHandle rt0View{};
        rhi::TextureHandle rt1{};
        rhi::TextureViewHandle rt1View{};
        NOVA_CHECK(context, MakeSimpleTarget(*device, 32, 32, rt0, rt0View));
        NOVA_CHECK(context, MakeSimpleTarget(*device, 32, 32, rt1, rt1View));

        rhi::BufferDesc buf4kDesc{};
        buf4kDesc.size = 4096u;
        buf4kDesc.usage = rhi::BufferUsage::Uniform | rhi::BufferUsage::Vertex | rhi::BufferUsage::CopyDst;
        buf4kDesc.memory = rhi::MemoryType::CPUToGPU;
        const rhi::BufferHandle buf4k = device->CreateBuffer(buf4kDesc).Value();
        const rhi::BufferHandle seg1Buf = device->CreateBuffer(buf4kDesc).Value();

        uint8_t data48[48]{};
        for (size_t i = 0; i < 48u; ++i) data48[i] = static_cast<uint8_t>(0xA0u + (i & 0x3Fu));

        // 1. 4 KiB buffer + planned write [0, 48):
        //    - Pass reading [0, 96) MUST be rejected BEFORE any WriteBuffer or Submit (0 writes, 0 submits, version=0).
        //    - Pass reading [0, 48) succeeds and advances ContentVersion ONLY on successful commit!
        {
            FlexibleG08Pass readerPass("Read4k", PassSlot::World2DOpaque);
            readerPass.AddUsage(PassUsage::BufferRead(buf4k.value, rhi::PipelineStage::VertexShader,
                                                      rhi::AccessFlags::UniformRead, 0u, 96u));
            readerPass.AddUsage(PassUsage::ColorAttachmentClear(rt0.value));

            RenderPipeline pipe;
            NOVA_CHECK(context, pipe.Initialize(allocator.Context()).IsOk());
            NOVA_CHECK(context, pipe.RegisterPass(&readerPass).IsOk());
            NOVA_CHECK(context, pipe.ContentVersion(rhi::ResourceKind::Buffer, buf4k.value) == 0u);

            PlannedBufferUpload upload48{};
            upload48.buffer = buf4k;
            upload48.offset = 0u;
            upload48.bytes = Span<const rhi::u8>(data48, 48u);

            CommandEncoder enc = std::move(MakeEncoder(*device, allocator.Context()).Value());
            rhi::CommandBuffer cmd{};
            FrameSegmentSpec seg{0u, 1u, &enc, &cmd};

            RenderContext ctx{};
            ctx.device = device.Get();
            ctx.preflightHandle = device->GetPreflightHandle();
            ctx.plannedUploads = Span<const PlannedBufferUpload>(&upload48, 1u);

            const rhi::u64 writesBefore = device->Stats().uploadBytes;
            const rhi::u64 submitsBefore = device->Stats().submissionsSucceeded;
            SegmentedSubmitResult bad96{};
            NOVA_CHECK(context, pipe.ExecuteSegmentedFrame(ctx, Span<const FrameSegmentSpec>(&seg, 1u), nullptr,
                                                           nullptr, bad96)
                                        .Code() == ErrorCode::InvalidState);
            NOVA_CHECK(context, readerPass.executeCount == 0u && device->Stats().uploadBytes == writesBefore &&
                                       device->Stats().submissionsSucceeded == submitsBefore &&
                                       pipe.ContentVersion(rhi::ResourceKind::Buffer, buf4k.value) == 0u);

            // Empty placeholder / null data / OOB planned uploads -> rejected with 0 writes.
            PlannedBufferUpload emptyUp{};
            emptyUp.buffer = buf4k;
            emptyUp.offset = 0u;
            emptyUp.bytes = Span<const rhi::u8>();
            ctx.plannedUploads = Span<const PlannedBufferUpload>(&emptyUp, 1u);
            NOVA_CHECK(context, enc.Initialize(*device, allocator.Context(), {}).IsOk());
            SegmentedSubmitResult badEmpty{};
            NOVA_CHECK(context, pipe.ExecuteSegmentedFrame(ctx, Span<const FrameSegmentSpec>(&seg, 1u), nullptr,
                                                           nullptr, badEmpty)
                                        .Code() == ErrorCode::InvalidArgument);
            NOVA_CHECK(context, device->Stats().uploadBytes == writesBefore);

            PlannedBufferUpload oobUp{};
            oobUp.buffer = buf4k;
            oobUp.offset = 4080u;
            oobUp.bytes = Span<const rhi::u8>(data48, 48u);
            ctx.plannedUploads = Span<const PlannedBufferUpload>(&oobUp, 1u);
            NOVA_CHECK(context, enc.Initialize(*device, allocator.Context(), {}).IsOk());
            SegmentedSubmitResult badOob{};
            NOVA_CHECK(context, pipe.ExecuteSegmentedFrame(ctx, Span<const FrameSegmentSpec>(&seg, 1u), nullptr,
                                                           nullptr, badOob)
                                        .Code() == ErrorCode::InvalidArgument);
            NOVA_CHECK(context, device->Stats().uploadBytes == writesBefore);

            // Shrink read to [0, 48) -> succeeds! Deferred Render() must NOT advance version until CommitFrameSubmission.
            readerPass.ClearUsages();
            readerPass.AddUsage(PassUsage::BufferRead(buf4k.value, rhi::PipelineStage::VertexShader,
                                                      rhi::AccessFlags::UniformRead, 0u, 48u));
            readerPass.AddUsage(PassUsage::ColorAttachmentClear(rt0.value));

            NOVA_CHECK(context, enc.Initialize(*device, allocator.Context(), {}).IsOk());
            ctx.encoder = &enc;
            ctx.plannedUploads = Span<const PlannedBufferUpload>(&upload48, 1u);
            ctx.deferStateCommit = true;
            NOVA_CHECK(context, pipe.Render(ctx).IsOk());
            NOVA_CHECK(context, pipe.ContentVersion(rhi::ResourceKind::Buffer, buf4k.value) == 0u &&
                                       pipe.ContentVersion(rhi::ResourceKind::Texture, rt0.value) == 0u);
            pipe.AbortFrameSubmission();
            NOVA_CHECK(context, pipe.ContentVersion(rhi::ResourceKind::Buffer, buf4k.value) == 0u);

            // ExecuteSegmentedFrame with DevicePreflightHandle -> writes 48B, submits, advances ContentVersion!
            NOVA_CHECK(context, enc.Initialize(*device, allocator.Context(), {}).IsOk());
            ctx.deferStateCommit = false;
            ctx.frameIndex = 2u;
            SegmentedSubmitResult good48{};
            NOVA_CHECK(context, pipe.ExecuteSegmentedFrame(ctx, Span<const FrameSegmentSpec>(&seg, 1u), nullptr,
                                                           nullptr, good48)
                                        .IsOk());
            NOVA_CHECK(context, good48.allSucceeded && good48.succeededPlannedUploads == 1u &&
                                       device->Stats().uploadBytes == writesBefore + 48u &&
                                       pipe.ContentVersion(rhi::ResourceKind::Buffer, buf4k.value) == 1u &&
                                       pipe.ContentVersion(rhi::ResourceKind::Texture, rt0.value) == 1u);

            // A structural cache hit must expose this frame's initial versions.
            NOVA_CHECK(context, enc.Initialize(*device, allocator.Context(), {}).IsOk());
            NOVA_CHECK(context, pipe.ExecuteSegmentedFrame(ctx, Span<const FrameSegmentSpec>(&seg, 1u), nullptr,
                                                           nullptr, good48).IsOk());
            NOVA_CHECK(context, pipe.LastPlanStats().cacheHit && pipe.CompiledLifetimes().Size() == 2u);
            for (const ResourceLifetimeEntry& entry : pipe.CompiledLifetimes()) {
                NOVA_CHECK(context, entry.contentVersion == 1u && pipe.ContentVersion(entry.kind, entry.handle) == 2u);
            }
        }

        // 2. Two-segment frame where Segment 1 fails Submit:
        //    Segment 0's planned upload + rt0 advance ContentVersion and stay valid;
        //    Segment 1's rt1 does NOT advance ContentVersion and is invalidated!
        {
            const rhi::BufferHandle bufS0 = device->CreateBuffer(buf4kDesc).Value();
            const rhi::BufferHandle bufS1 = device->CreateBuffer(buf4kDesc).Value();

            ClearColorPass p0("Seg0Clear", PassSlot::PreWorld2D, rt0.value, rt0View);
            ClearColorPass p1("Seg1Clear", PassSlot::World2DOpaque, rt1.value, rt1View);

            RenderPipeline pipe;
            NOVA_CHECK(context, pipe.Initialize(allocator.Context()).IsOk());
            NOVA_CHECK(context, pipe.RegisterPass(&p0).IsOk());
            NOVA_CHECK(context, pipe.RegisterPass(&p1).IsOk());

            PlannedBufferUpload ups[2]{};
            ups[0].buffer = bufS0;
            ups[0].offset = 0u;
            ups[0].bytes = Span<const rhi::u8>(data48, 48u);
            ups[0].segmentIndex = 0u;
            ups[1].buffer = bufS1;
            ups[1].offset = 0u;
            ups[1].bytes = Span<const rhi::u8>(data48, 48u);
            ups[1].segmentIndex = 1u;

            CommandEncoder enc0 = std::move(MakeEncoder(*device, allocator.Context()).Value());
            CommandEncoder enc1 = std::move(MakeEncoder(*device, allocator.Context()).Value());
            rhi::CommandBuffer cmd0{};
            rhi::CommandBuffer cmd1{};
            FrameSegmentSpec segs[2]{
                    {0u, 1u, &enc0, &cmd0},
                    {1u, 1u, &enc1, &cmd1},
            };

            auto preSubmit = [](u32 segIdx, void* ud) noexcept -> Result<void> {
                auto* dev = static_cast<rhi::NullDevice*>(ud);
                if (segIdx == 1u) {
                    dev->SimulateNextSubmitPartialFailure(2u, ErrorCode::InternalError);
                }
                return Result<void>::Success();
            };

            RenderContext ctx{};
            ctx.device = device.Get();
            ctx.preflightHandle = device->GetPreflightHandle();
            ctx.plannedUploads = Span<const PlannedBufferUpload>(ups, 2u);
            SegmentedSubmitResult segRes{};
            NOVA_CHECK(context, pipe.ExecuteSegmentedFrame(ctx, Span<const FrameSegmentSpec>(segs, 2u), preSubmit,
                                                           device.Get(), segRes)
                                        .Code() == ErrorCode::InternalError);
            NOVA_CHECK(context, segRes.succeededSegments == 1u && segRes.failedSegmentIndex == 1u &&
                                       segRes.succeededPlannedUploads == 2u && segRes.lastValidPrefixToken.IsValid());
            // Segment 0 committed version == 1; Segment 1's rt1 remained at 0 and invalidated!
            NOVA_CHECK(context, pipe.ContentVersion(rhi::ResourceKind::Texture, rt0.value) == 1u &&
                                       pipe.ContentVersion(rhi::ResourceKind::Texture, rt1.value) == 0u &&
                                       pipe.ContentVersion(rhi::ResourceKind::Buffer, bufS0.value) == 1u);
            const Result<rhi::ResourceSnapshot> rt1Snap =
                    pipe.StateTracker().Query(rhi::ResourceKind::Texture, rt1.value);
            NOVA_CHECK(context, rt1Snap.IsOk() && !rt1Snap.Value().contentsValid);
            NOVA_CHECK(context, pipe.ContentVersion(rhi::ResourceKind::Buffer, bufS1.value) == 1u);
        }

        // 3. A future segment cannot initialize a read by an earlier segment. Even without
        // a device preflight hook the graph must reject bad schedules before recording.
        {
            FlexibleG08Pass reader("EarlyRead", PassSlot::PreWorld2D);
            reader.AddUsage(PassUsage::BufferRead(seg1Buf.value, rhi::PipelineStage::VertexShader,
                                                  rhi::AccessFlags::UniformRead, 0u, 48u));
            reader.AddUsage(PassUsage::ColorAttachmentClear(rt0.value));
            ClearColorPass second("LaterClear", PassSlot::World2DOpaque, rt1.value, rt1View);
            RenderPipeline pipe;
            NOVA_CHECK(context, pipe.Initialize(allocator.Context()).IsOk());
            NOVA_CHECK(context, pipe.RegisterPass(&reader).IsOk());
            NOVA_CHECK(context, pipe.RegisterPass(&second).IsOk());
            PlannedBufferUpload ups[2]{};
            ups[0].buffer = seg1Buf;
            ups[0].bytes = Span<const rhi::u8>(data48, 48u);
            ups[0].segmentIndex = 1u;
            ups[1] = ups[0];
            ups[1].segmentIndex = 0u;
            CommandEncoder encoders[2]{};
            rhi::CommandBuffer cmds[2]{};
            const FrameSegmentSpec segs[2]{{0u, 1u, &encoders[0], &cmds[0]}, {1u, 1u, &encoders[1], &cmds[1]}};
            RenderContext ctx{};
            ctx.device = device.Get();
            SegmentedSubmitResult result{};
            const rhi::u64 bytesBefore = device->Stats().uploadBytes;
            const rhi::u64 submitsBefore = device->Stats().submissionsSucceeded;
            auto run = [&](size_t count) {
                for (CommandEncoder& encoder : encoders) {
                    NOVA_CHECK(context, encoder.Initialize(*device, allocator.Context(), {}).IsOk());
                }
                ctx.plannedUploads = Span<const PlannedBufferUpload>(ups, count);
                return pipe.ExecuteSegmentedFrame(ctx, Span<const FrameSegmentSpec>(segs, 2u), nullptr, nullptr, result);
            };
            NOVA_CHECK(context, run(1u).Code() == ErrorCode::InvalidState);
            NOVA_CHECK(context, run(2u).Code() == ErrorCode::InvalidArgument);
            ups[0].segmentIndex = 2u;
            NOVA_CHECK(context, run(1u).Code() == ErrorCode::InvalidArgument);
            ups[0].segmentIndex = 0u;
            ups[0].exclusiveToPass = true;
            ups[0].beforePassIndex = 2u;
            NOVA_CHECK(context, run(1u).Code() == ErrorCode::InvalidArgument);
            ups[0].exclusiveToPass = false;
            ups[0].beforePassIndex = 0u;
            rhi::BufferDesc readOnlyDesc = buf4kDesc;
            readOnlyDesc.usage = rhi::BufferUsage::Uniform;
            readOnlyDesc.memory = rhi::MemoryType::GPUOnly;
            ups[1].buffer = device->CreateBuffer(readOnlyDesc).Value();
            ups[1].segmentIndex = 1u;
            NOVA_CHECK(context, run(2u).Code() == ErrorCode::InvalidArgument);
            ups[1] = ups[0];
            ctx.autoFlushPlannedUploads = false;
            NOVA_CHECK(context, run(1u).Code() == ErrorCode::InvalidArgument);
            NOVA_CHECK(context, reader.executeCount == 0u && device->Stats().uploadBytes == bytesBefore &&
                                device->Stats().submissionsSucceeded == submitsBefore &&
                                pipe.ContentVersion(rhi::ResourceKind::Buffer, seg1Buf.value) == 0u);
            ctx.autoFlushPlannedUploads = true;
            NOVA_CHECK(context, run(1u).IsOk());
            NOVA_CHECK(context, reader.executeCount == 1u && result.succeededSegments == 2u &&
                                result.succeededPlannedUploads == 1u && device->Stats().uploadBytes == bytesBefore + 48u &&
                                pipe.ContentVersion(rhi::ResourceKind::Buffer, seg1Buf.value) == 1u);

            // Segment 0 reads the buffer. Segment 1 overwrites it successfully, then
            // fails before Submit. The last committed access must remain a write.
            ups[1].segmentIndex = 1u;
            ctx.plannedUploads = Span<const PlannedBufferUpload>(ups, 2u);
            for (CommandEncoder& encoder : encoders) {
                NOVA_CHECK(context, encoder.Initialize(*device, allocator.Context(), {}).IsOk());
            }
            auto failSecond = [](u32 segment, void*) noexcept -> Result<void> {
                if (segment == 1u) {
                    return Result<void>::Failure(Error{ErrorCode::InternalError, StringView("G08"),
                                                       StringView("injected failure after upload"), 1u});
                }
                return Result<void>::Success();
            };
            NOVA_CHECK(context, pipe.ExecuteSegmentedFrame(ctx, Span<const FrameSegmentSpec>(segs, 2u), failSecond,
                                                           nullptr, result).Code() == ErrorCode::InternalError);
            const Result<rhi::ResourceSnapshot> snapshot =
                    pipe.StateTracker().Query(rhi::ResourceKind::Buffer, seg1Buf.value);
            NOVA_CHECK(context, result.succeededSegments == 1u && result.succeededPlannedUploads == 2u &&
                                pipe.ContentVersion(rhi::ResourceKind::Buffer, seg1Buf.value) == 3u);
            NOVA_CHECK(context, snapshot.IsOk() && snapshot.Value().lastWasWrite &&
                                snapshot.Value().frontierAccess == rhi::AccessFlags::TransferWrite);
        }
    }
    NOVA_CHECK(context, allocator.ActiveBlocks() == 0);
}

void G0803PassMergingCutsAndDrawOnlyContract(TestContext& context) {
    TestAllocator allocator;
    {
        auto created = MakeDevice(allocator.Context());
        NOVA_CHECK(context, created.IsOk());
        if (created.IsErr()) return;
        Unique<rhi::NullDevice> device = std::move(created.Value());

        rhi::TextureHandle rtA{};
        rhi::TextureViewHandle rtAView{};
        rhi::TextureHandle rtB{};
        rhi::TextureViewHandle rtBView{};
        rhi::TextureHandle texA{};
        rhi::TextureViewHandle texAView{};
        NOVA_CHECK(context, MakeSimpleTarget(*device, 64, 64, rtA, rtAView));
        NOVA_CHECK(context, MakeSimpleTarget(*device, 64, 64, rtB, rtBView));
        NOVA_CHECK(context, MakeSimpleTarget(*device, 32, 32, texA, texAView));

        // Pipeline + BindGroup referencing texA for per-logical-pass reverse-check test.
        const rhi::SamplerHandle samp = device->CreateSampler(rhi::SamplerDesc{}).Value();
        const rhi::ShaderModuleHandle vs =
                device->CreateShaderModule({StringView("vs"), rhi::ShaderStage::Vertex, StringView("main"),
                                            StringView("src")})
                        .Value();
        const rhi::ShaderModuleHandle fs =
                device->CreateShaderModule({StringView("fs"), rhi::ShaderStage::Fragment, StringView("main"),
                                            StringView("src")})
                        .Value();
        const rhi::BindingLayoutEntry bglEntries[2] = {
                {0, rhi::BindingType::SampledTexture, rhi::ShaderStage::Fragment, 1},
                {1, rhi::BindingType::Sampler, rhi::ShaderStage::Fragment, 1},
        };
        const rhi::BindGroupLayoutHandle bgl =
                device->CreateBindGroupLayout({StringView("bgl"), 0,
                                               Span<const rhi::BindingLayoutEntry>(bglEntries, 2)})
                        .Value();
        const rhi::PipelineLayoutHandle pl =
                device->CreatePipelineLayout({StringView("pl"), Span<const rhi::BindGroupLayoutHandle>(&bgl, 1)})
                        .Value();
        rhi::ColorTargetState cts{};
        cts.format = rhi::Format::RGBA8Unorm;
        rhi::RenderPipelineDesc rpd{};
        rpd.layout = pl;
        rpd.vertexShader = vs;
        rpd.fragmentShader = fs;
        rpd.colorTargets = Span<const rhi::ColorTargetState>(&cts, 1);
        const rhi::RenderPipelineHandle rpo = device->CreateRenderPipeline(rpd).Value();
        const rhi::BindGroupEntry bgEntries[2] = {
                {0, rhi::BindGroupResource::FromTextureView(texAView)},
                {1, rhi::BindGroupResource::FromSampler(samp)},
        };
        const rhi::BindGroupHandle bgTexA =
                device->CreateBindGroup({StringView("bgTexA"), bgl, Span<const rhi::BindGroupEntry>(bgEntries, 2)})
                        .Value();

        auto makeColorRpDesc = [](rhi::TextureViewHandle view, rhi::LoadOp loadOp, rhi::StoreOp storeOp,
                                  rhi::Extent2D ext = {64, 64}) noexcept -> RenderPassAttachmentDesc {
            RenderPassAttachmentDesc d{};
            d.colorAttachmentCount = 1u;
            d.colorAttachments[0].view = view;
            d.colorAttachments[0].loadOp = loadOp;
            d.colorAttachments[0].storeOp = storeOp;
            d.colorAttachments[0].clearValue = ColorF{0.1f, 0.2f, 0.3f, 1.0f};
            d.surfaceExtent = ext;
            d.renderArea = rhi::Rect2D{0, 0, ext.width, ext.height};
            return d;
        };

        auto countBeginRenderPasses = [](const rhi::CommandBuffer& cb) noexcept -> u32 {
            u32 count = 0u;
            rhi::CommandStreamReader reader = cb.Reader();
            rhi::CommandRecordView rec{};
            while (reader.Next(rec)) {
                if (rec.op == rhi::CommandOp::BeginRenderPass) {
                    ++count;
                }
            }
            return count;
        };

        // 1. ClearTargetPass + Batch2DPass merged vs merge-disabled control vs empty-frame clear!
        {
            struct DrawOnlyArgs {
                rhi::RenderPipelineHandle pipe{};
                rhi::BindGroupHandle bg{};
            };
            DrawOnlyArgs drawArgs{rpo, bgTexA};

            FlexibleG08Pass clearTexA("SeedTexA", PassSlot::PreWorld2D);
            clearTexA.AddUsage(PassUsage::ColorAttachmentClear(texA.value));

            FlexibleG08Pass clearTarget("ClearTargetPass", PassSlot::PreWorld2D, PassFlags::AllowPassMerge);
            clearTarget.provideRenderPassDesc = true;
            clearTarget.rpDesc = makeColorRpDesc(rtAView, rhi::LoadOp::Clear, rhi::StoreOp::Store);
            clearTarget.rpDesc.isEmptyClearOnly = true;
            clearTarget.AddUsage(PassUsage::ColorAttachmentClear(rtA.value));

            FlexibleG08Pass batch2d("Batch2DPass", PassSlot::World2DTransparent, PassFlags::AllowPassMerge);
            batch2d.provideRenderPassDesc = true;
            batch2d.rpDesc = makeColorRpDesc(rtAView, rhi::LoadOp::Load, rhi::StoreOp::Store);
            batch2d.AddUsage(PassUsage::ColorAttachmentLoad(rtA.value));
            batch2d.AddUsage(PassUsage::SampledTextureRead(texA.value));
            batch2d.userData = &drawArgs;
            batch2d.execFn = [](RenderContext& c, void* ud) noexcept -> Result<void> {
                const auto* a = static_cast<const DrawOnlyArgs*>(ud);
                if (!c.encoder->InRenderPass()) {
                    return Result<void>::Failure(Error{ErrorCode::InvalidState, StringView("Test"),
                                                       StringView("expected graph-owned render pass"), 0});
                }
                Result<void> s = c.encoder->SetPipeline(a->pipe);
                if (s.IsOk()) s = c.encoder->SetBindGroup(0u, a->bg, {});
                if (s.IsOk()) s = c.encoder->Draw(3u, 1u, 0u, 0u);
                return s;
            };

            RenderPipeline pipe;
            NOVA_CHECK(context, pipe.Initialize(allocator.Context()).IsOk());
            NOVA_CHECK(context, pipe.RegisterPass(&clearTexA).IsOk());
            NOVA_CHECK(context, pipe.RegisterPass(&clearTarget).IsOk());
            NOVA_CHECK(context, pipe.RegisterPass(&batch2d).IsOk());

            // A) Merge enabled -> ClearTargetPass + Batch2DPass collapse into 1 physical pass!
            CommandEncoder encMerged = std::move(MakeEncoder(*device, allocator.Context()).Value());
            RenderContext ctx{};
            ctx.device = device.Get();
            ctx.encoder = &encMerged;
            ctx.enablePassMerging = true;
            NOVA_CHECK(context, pipe.Render(ctx).IsOk());
            NOVA_CHECK(context, pipe.LastPlanStats().mergedPassCount == 1u &&
                                       pipe.LastPlanStats().physicalPassCount == 2u);
            NOVA_CHECK(context, pipe.CompiledPhysicalPasses().Size() == 2u &&
                                       pipe.CompiledPhysicalPasses()[1].logicalPassCount == 2u &&
                                       pipe.CompiledPhysicalPasses()[1].graphOwnedRenderPass &&
                                       pipe.CompiledPhysicalPasses()[1].colorAttachments[0].loadOp == rhi::LoadOp::Clear);
            Result<rhi::CommandBuffer> mergedCb = encMerged.Finish();
            NOVA_CHECK(context, mergedCb.IsOk() && countBeginRenderPasses(mergedCb.Value()) == 1u);
            NOVA_CHECK(context, device->Submit(mergedCb.Value()).IsOk());

            // B) Merge-disabled control -> 2 separate physical render passes for ClearTargetPass & Batch2DPass!
            CommandEncoder encUnmerged = std::move(MakeEncoder(*device, allocator.Context()).Value());
            ctx.encoder = &encUnmerged;
            ctx.enablePassMerging = false;
            ctx.frameIndex = 1u;
            NOVA_CHECK(context, pipe.Render(ctx).IsOk());
            NOVA_CHECK(context, pipe.LastPlanStats().mergedPassCount == 0u &&
                                       pipe.LastPlanStats().physicalPassCount == 3u &&
                                       pipe.CompiledPasses()[2].cutReasonFromPrevious ==
                                               PassMergeCutReason::MergingDisabled);
            Result<rhi::CommandBuffer> unmergedCb = encUnmerged.Finish();
            NOVA_CHECK(context, unmergedCb.IsOk() && countBeginRenderPasses(unmergedCb.Value()) == 2u);
            NOVA_CHECK(context, device->Submit(unmergedCb.Value()).IsOk());

            // C) Empty frame (Batch2DPass disabled, only ClearTargetPass active) -> Clear STILL preserved!
            batch2d.enabled = false;
            CommandEncoder encEmpty = std::move(MakeEncoder(*device, allocator.Context()).Value());
            ctx.encoder = &encEmpty;
            ctx.enablePassMerging = true;
            ctx.frameIndex = 2u;
            NOVA_CHECK(context, pipe.Render(ctx).IsOk());
            Result<rhi::CommandBuffer> emptyCb = encEmpty.Finish();
            NOVA_CHECK(context, emptyCb.IsOk() && countBeginRenderPasses(emptyCb.Value()) == 1u);
            NOVA_CHECK(context, pipe.CompiledPhysicalPasses().Size() == 2u &&
                                       pipe.CompiledPhysicalPasses()[1].colorAttachments[0].loadOp == rhi::LoadOp::Clear);
            batch2d.enabled = true;
        }

        // 2. Exact PassMergeCutReason checks: SampledDependency, ReadbackBoundary, StencilBoundary,
        //    SubsequentClear, AttachmentDiscarded, TargetMismatch, ForceSegmentBreak, PartialViewportClear.
        {
            auto checkCut = [&](PassFlags f0, const RenderPassAttachmentDesc& d0, const PassUsage& u0,
                                PassFlags f1, const RenderPassAttachmentDesc& d1, Span<const PassUsage> u1,
                                PassMergeCutReason expectedReason) {
                FlexibleG08Pass p0("P0", PassSlot::PreWorld2D, f0);
                p0.provideRenderPassDesc = true;
                p0.rpDesc = d0;
                p0.AddUsage(u0);

                FlexibleG08Pass p1("P1", PassSlot::World2DOpaque, f1);
                p1.provideRenderPassDesc = true;
                p1.rpDesc = d1;
                for (size_t i = 0; i < u1.Size(); ++i) p1.AddUsage(u1[i]);

                RenderPipeline pipe;
                NOVA_CHECK(context, pipe.Initialize(allocator.Context()).IsOk());
                NOVA_CHECK(context, pipe.RegisterPass(&p0).IsOk());
                NOVA_CHECK(context, pipe.RegisterPass(&p1).IsOk());

                CommandEncoder enc = std::move(MakeEncoder(*device, allocator.Context()).Value());
                RenderContext ctx{};
                ctx.device = device.Get();
                ctx.encoder = &enc;
                ctx.enablePassMerging = true;
                NOVA_CHECK(context, pipe.Render(ctx).IsOk());
                NOVA_CHECK(context, pipe.LastPlanStats().mergedPassCount == 0u &&
                                           pipe.CompiledPasses().Size() == 2u &&
                                           pipe.CompiledPasses()[1].cutReasonFromPrevious == expectedReason);
            };

            const RenderPassAttachmentDesc clearA = makeColorRpDesc(rtAView, rhi::LoadOp::Clear, rhi::StoreOp::Store);
            const RenderPassAttachmentDesc loadA = makeColorRpDesc(rtAView, rhi::LoadOp::Load, rhi::StoreOp::Store);
            const RenderPassAttachmentDesc clearB = makeColorRpDesc(rtBView, rhi::LoadOp::Clear, rhi::StoreOp::Store);

            // SampledDependency: P1 samples rtA written by P0 (while rendering to rtB -> cut is SampledDependency!).
            // Note: SampledDependency check runs before TargetMismatch in CheckPassMergeCut.
            {
                const PassUsage u1[2] = {PassUsage::SampledTextureRead(rtA.value),
                                         PassUsage::ColorAttachmentClear(rtB.value)};
                checkCut(PassFlags::AllowPassMerge, clearA, PassUsage::ColorAttachmentClear(rtA.value),
                         PassFlags::AllowPassMerge, clearB, Span<const PassUsage>(u1, 2u),
                         PassMergeCutReason::SampledDependency);
            }
            // ReadbackBoundary
            {
                const PassUsage u1[1] = {PassUsage::ColorAttachmentLoad(rtA.value)};
                checkCut(PassFlags::AllowPassMerge, clearA, PassUsage::ColorAttachmentClear(rtA.value),
                         PassFlags::AllowPassMerge | PassFlags::Readback, loadA, Span<const PassUsage>(u1, 1u),
                         PassMergeCutReason::ReadbackBoundary);
            }
            // StencilBoundary
            {
                RenderPassAttachmentDesc loadAStencil = loadA;
                loadAStencil.usesStencil = true;
                const PassUsage u1[1] = {PassUsage::ColorAttachmentLoad(rtA.value)};
                checkCut(PassFlags::AllowPassMerge, clearA, PassUsage::ColorAttachmentClear(rtA.value),
                         PassFlags::AllowPassMerge, loadAStencil, Span<const PassUsage>(u1, 1u),
                         PassMergeCutReason::StencilBoundary);
            }
            // SubsequentClear
            {
                const PassUsage u1[1] = {PassUsage::ColorAttachmentClear(rtA.value)};
                checkCut(PassFlags::AllowPassMerge, clearA, PassUsage::ColorAttachmentClear(rtA.value),
                         PassFlags::AllowPassMerge, clearA, Span<const PassUsage>(u1, 1u),
                         PassMergeCutReason::SubsequentClear);
            }
            // AttachmentDiscarded
            {
                RenderPassAttachmentDesc discardA = makeColorRpDesc(rtAView, rhi::LoadOp::Clear, rhi::StoreOp::Discard);
                const PassUsage u1[1] = {PassUsage::ColorAttachmentClear(rtA.value)};
                checkCut(PassFlags::AllowPassMerge, discardA,
                         PassUsage::ColorAttachmentClear(rtA.value, rhi::StoreOp::Discard), PassFlags::AllowPassMerge,
                         clearA, Span<const PassUsage>(u1, 1u), PassMergeCutReason::AttachmentDiscarded);
            }
            // TargetMismatch
            {
                const PassUsage u1[1] = {PassUsage::ColorAttachmentClear(rtB.value)};
                checkCut(PassFlags::AllowPassMerge, clearA, PassUsage::ColorAttachmentClear(rtA.value),
                         PassFlags::AllowPassMerge, clearB, Span<const PassUsage>(u1, 1u),
                         PassMergeCutReason::TargetMismatch);
            }
            // ForceSegmentBreak
            {
                const PassUsage u1[1] = {PassUsage::ColorAttachmentLoad(rtA.value)};
                checkCut(PassFlags::AllowPassMerge, clearA, PassUsage::ColorAttachmentClear(rtA.value),
                         PassFlags::AllowPassMerge | PassFlags::ForceSegmentBreak, loadA,
                         Span<const PassUsage>(u1, 1u), PassMergeCutReason::ForceSegmentBreak);
            }
            // PartialViewportClear
            {
                RenderPassAttachmentDesc partialClear = clearA;
                partialClear.renderArea = rhi::Rect2D{0, 0, 32, 32};
                const PassUsage u1[1] = {PassUsage::ColorAttachmentLoad(rtA.value)};
                checkCut(PassFlags::AllowPassMerge, partialClear, PassUsage::ColorAttachmentClear(rtA.value),
                         PassFlags::AllowPassMerge, loadA, Span<const PassUsage>(u1, 1u),
                         PassMergeCutReason::PartialViewportClear);
            }
        }

        // 3. Draw-only callback violation (premature EndRenderPass or nested BeginRenderPass) -> REJECTED!
        {
            FlexibleG08Pass badDrawOnly("BadDrawOnly", PassSlot::PreWorld2D, PassFlags::AllowPassMerge);
            badDrawOnly.provideRenderPassDesc = true;
            badDrawOnly.rpDesc = makeColorRpDesc(rtAView, rhi::LoadOp::Clear, rhi::StoreOp::Store);
            badDrawOnly.AddUsage(PassUsage::ColorAttachmentClear(rtA.value));
            badDrawOnly.execFn = [](RenderContext& c, void*) noexcept -> Result<void> {
                return c.encoder->EndRenderPass(); // Illegal inside graph-owned AllowPassMerge!
            };

            RenderPipeline pipe;
            NOVA_CHECK(context, pipe.Initialize(allocator.Context()).IsOk());
            NOVA_CHECK(context, pipe.RegisterPass(&badDrawOnly).IsOk());
            CommandEncoder enc = std::move(MakeEncoder(*device, allocator.Context()).Value());
            RenderContext ctx{};
            ctx.device = device.Get();
            ctx.encoder = &enc;
            NOVA_CHECK(context, pipe.Render(ctx).Code() == ErrorCode::InvalidState);
            NOVA_CHECK(context, pipe.LastFailedPassName() == StringView("BadDrawOnly") && enc.CommandCount() == 0u);
        }

        // 4. Per-logical-pass reverse-check inside a merged physical pass:
        //    Pass 0 declares & samples texA; Pass 1 (merged into same physical pass!) binds texA WITHOUT declaring it
        //    -> MUST be rejected identifying Pass 1 (never leaks Pass 0's declaration)!
        {
            struct BindArgs {
                rhi::RenderPipelineHandle pipe{};
                rhi::BindGroupHandle bg{};
            };
            BindArgs ba{rpo, bgTexA};

            FlexibleG08Pass seed("SeedTexA", PassSlot::PreWorld2D);
            seed.AddUsage(PassUsage::ColorAttachmentClear(texA.value));

            FlexibleG08Pass p0("MergedP0", PassSlot::PreWorld2D, PassFlags::AllowPassMerge);
            p0.provideRenderPassDesc = true;
            p0.rpDesc = makeColorRpDesc(rtAView, rhi::LoadOp::Clear, rhi::StoreOp::Store);
            p0.AddUsage(PassUsage::ColorAttachmentClear(rtA.value));
            p0.AddUsage(PassUsage::SampledTextureRead(texA.value));
            p0.userData = &ba;
            p0.execFn = [](RenderContext& c, void* ud) noexcept -> Result<void> {
                const auto* a = static_cast<const BindArgs*>(ud);
                Result<void> s = c.encoder->SetPipeline(a->pipe);
                if (s.IsOk()) s = c.encoder->SetBindGroup(0u, a->bg, {});
                if (s.IsOk()) s = c.encoder->Draw(3u, 1u, 0u, 0u);
                return s;
            };

            FlexibleG08Pass p1("MergedP1Sneaky", PassSlot::World2DOpaque, PassFlags::AllowPassMerge);
            p1.provideRenderPassDesc = true;
            p1.rpDesc = makeColorRpDesc(rtAView, rhi::LoadOp::Load, rhi::StoreOp::Store);
            p1.AddUsage(PassUsage::ColorAttachmentLoad(rtA.value)); // Intentionally omits texA!
            p1.userData = &ba;
            p1.execFn = p0.execFn;

            RenderPipeline pipe;
            NOVA_CHECK(context, pipe.Initialize(allocator.Context()).IsOk());
            NOVA_CHECK(context, pipe.RegisterPass(&seed).IsOk());
            NOVA_CHECK(context, pipe.RegisterPass(&p0).IsOk());
            NOVA_CHECK(context, pipe.RegisterPass(&p1).IsOk());

            CommandEncoder enc = std::move(MakeEncoder(*device, allocator.Context()).Value());
            RenderContext ctx{};
            ctx.device = device.Get();
            ctx.encoder = &enc;
            ctx.enablePassMerging = true;
            NOVA_CHECK(context, pipe.Render(ctx).Code() == ErrorCode::InvalidState);
            NOVA_CHECK(context, pipe.LastFailedPassName() == StringView("MergedP1Sneaky") &&
                                       pipe.LastFailure().resourceHandle == texA.value && enc.CommandCount() == 0u);

            // 4b. Inherited BindGroup bleed: MergedP1 draws WITHOUT calling SetBindGroup (inherits P0's bgTexA)
            //     while omitting texA from DescribeUses -> MUST still be rejected identifying MergedP1!
            p1.execFn = [](RenderContext& c, void*) noexcept -> Result<void> {
                return c.encoder->Draw(3u, 1u, 0u, 0u);
            };
            NOVA_CHECK(context, enc.Initialize(*device, allocator.Context(), {}).IsOk());
            NOVA_CHECK(context, pipe.Render(ctx).Code() == ErrorCode::InvalidState);
            NOVA_CHECK(context, pipe.LastFailedPassName() == StringView("MergedP1Sneaky") &&
                                       pipe.LastFailure().resourceHandle == texA.value && enc.CommandCount() == 0u);
        }

        // 5. DescribeRenderPass attachment vs DescribeUses cross-check + D32Float depth-only merge + WAR cut (#397).
        {
            // A) DescribeRenderPass binds rtBView while DescribeUses only declares rtA -> rejected before Execute!
            FlexibleG08Pass badAtt("BadRpDesc", PassSlot::PreWorld2D, PassFlags::AllowPassMerge);
            badAtt.provideRenderPassDesc = true;
            badAtt.rpDesc = makeColorRpDesc(rtBView, rhi::LoadOp::Clear, rhi::StoreOp::Store);
            badAtt.AddUsage(PassUsage::ColorAttachmentClear(rtA.value));
            RenderPipeline badPipe;
            NOVA_CHECK(context, badPipe.Initialize(allocator.Context()).IsOk());
            NOVA_CHECK(context, badPipe.RegisterPass(&badAtt).IsOk());
            CommandEncoder badEnc = std::move(MakeEncoder(*device, allocator.Context()).Value());
            RenderContext badCtx{};
            badCtx.device = device.Get();
            badCtx.encoder = &badEnc;
            NOVA_CHECK(context, badPipe.Render(badCtx).Code() == ErrorCode::InvalidState);
            NOVA_CHECK(context, badAtt.executeCount == 0u && badPipe.LastFailedPassName() == StringView("BadRpDesc"));

            // B) Depth-only (D32Float) pass merge MUST succeed despite default stencilLoadOp == LoadOp::Clear!
            RenderTarget depthTarget;
            RenderTargetDesc dtDesc{};
            dtDesc.extent = rhi::Extent2D{64u, 64u};
            dtDesc.colorFormat = rhi::Format::RGBA8Unorm;
            dtDesc.hasDepth = true;
            dtDesc.depthFormat = rhi::Format::D32Float;
            NOVA_CHECK(context, depthTarget.Create(*device, dtDesc).IsOk());

            auto makeDepthRp = [&](rhi::LoadOp loadOp) noexcept -> RenderPassAttachmentDesc {
                RenderPassAttachmentDesc d = makeColorRpDesc(depthTarget.ColorView(), loadOp, rhi::StoreOp::Store);
                d.hasDepthStencil = true;
                d.depthStencil.view = depthTarget.DepthView();
                d.depthStencil.depthLoadOp = loadOp;
                d.depthStencil.depthStoreOp = rhi::StoreOp::Store;
                // Intentionally leave stencilLoadOp at default LoadOp::Clear!
                return d;
            };
            FlexibleG08Pass d0("DepthClear", PassSlot::PreWorld2D, PassFlags::AllowPassMerge);
            d0.provideRenderPassDesc = true;
            d0.rpDesc = makeDepthRp(rhi::LoadOp::Clear);
            d0.AddUsage(PassUsage::ColorAttachmentClear(depthTarget.ColorTexture().value));
            d0.AddUsage(PassUsage::DepthAttachmentClear(depthTarget.DepthTexture().value));

            FlexibleG08Pass d1("DepthLoad", PassSlot::World2DOpaque, PassFlags::AllowPassMerge);
            d1.provideRenderPassDesc = true;
            d1.rpDesc = makeDepthRp(rhi::LoadOp::Load);
            d1.AddUsage(PassUsage::ColorAttachmentLoad(depthTarget.ColorTexture().value));
            d1.AddUsage(PassUsage::DepthAttachmentLoad(depthTarget.DepthTexture().value));

            RenderPipeline depthPipe;
            NOVA_CHECK(context, depthPipe.Initialize(allocator.Context()).IsOk());
            NOVA_CHECK(context, depthPipe.RegisterPass(&d0).IsOk());
            NOVA_CHECK(context, depthPipe.RegisterPass(&d1).IsOk());
            CommandEncoder depthEnc = std::move(MakeEncoder(*device, allocator.Context()).Value());
            RenderContext depthCtx{};
            depthCtx.device = device.Get();
            depthCtx.encoder = &depthEnc;
            depthCtx.enablePassMerging = true;
            NOVA_CHECK(context, depthPipe.Render(depthCtx).IsOk());
            NOVA_CHECK(context, depthPipe.LastPlanStats().mergedPassCount == 1u &&
                                       depthPipe.LastPlanStats().physicalPassCount == 1u);
            NOVA_CHECK(context, depthTarget.Destroy(*device).IsOk());

            // C) WAR hazard across merged physical pass: P0 reads bufW, P1 writes bufW -> MUST cut merge!
            rhi::BufferDesc wbd{};
            wbd.size = 256u;
            wbd.usage = rhi::BufferUsage::Uniform | rhi::BufferUsage::CopyDst;
            wbd.memory = rhi::MemoryType::CPUToGPU;
            const rhi::BufferHandle warBuf = device->CreateBuffer(wbd).Value();

            FlexibleG08Pass initBuf("InitWarBuf", PassSlot::PreWorld2D);
            initBuf.AddUsage(PassUsage::BufferWrite(warBuf.value, rhi::PipelineStage::Transfer,
                                                    rhi::AccessFlags::TransferWrite, 0u, 256u));

            FlexibleG08Pass war0("WarRead", PassSlot::World2DOpaque, PassFlags::AllowPassMerge);
            war0.provideRenderPassDesc = true;
            war0.rpDesc = makeColorRpDesc(rtAView, rhi::LoadOp::Clear, rhi::StoreOp::Store);
            war0.AddUsage(PassUsage::ColorAttachmentClear(rtA.value));
            war0.AddUsage(PassUsage::BufferRead(warBuf.value, rhi::PipelineStage::FragmentShader,
                                                rhi::AccessFlags::UniformRead, 0u, 256u));

            FlexibleG08Pass war1("WarWrite", PassSlot::World2DTransparent, PassFlags::AllowPassMerge);
            war1.provideRenderPassDesc = true;
            war1.rpDesc = makeColorRpDesc(rtAView, rhi::LoadOp::Load, rhi::StoreOp::Store);
            war1.AddUsage(PassUsage::ColorAttachmentLoad(rtA.value));
            war1.AddUsage(PassUsage::BufferWrite(warBuf.value, rhi::PipelineStage::Transfer,
                                                 rhi::AccessFlags::TransferWrite, 0u, 256u));

            RenderPipeline warPipe;
            NOVA_CHECK(context, warPipe.Initialize(allocator.Context()).IsOk());
            NOVA_CHECK(context, warPipe.RegisterPass(&initBuf).IsOk());
            NOVA_CHECK(context, warPipe.RegisterPass(&war0).IsOk());
            NOVA_CHECK(context, warPipe.RegisterPass(&war1).IsOk());
            CommandEncoder warEnc = std::move(MakeEncoder(*device, allocator.Context()).Value());
            RenderContext warCtx{};
            warCtx.device = device.Get();
            warCtx.encoder = &warEnc;
            warCtx.enablePassMerging = true;
            NOVA_CHECK(context, warPipe.Render(warCtx).IsOk());
            NOVA_CHECK(context, warPipe.LastPlanStats().mergedPassCount == 0u &&
                                       warPipe.CompiledPasses()[2].cutReasonFromPrevious ==
                                               PassMergeCutReason::IncompatibleBarrier);
        }
    }
    NOVA_CHECK(context, allocator.ActiveBlocks() == 0);
}

void G0804DiagnosticEdgesCacheHitDirectFbo0AndPool(TestContext& context) {
    TestAllocator allocator;
    {
        auto created = MakeDevice(allocator.Context());
        NOVA_CHECK(context, created.IsOk());
        if (created.IsErr()) return;
        Unique<rhi::NullDevice> device = std::move(created.Value());

        rhi::TextureHandle rtA{};
        rhi::TextureViewHandle rtAView{};
        NOVA_CHECK(context, MakeSimpleTarget(*device, 64, 64, rtA, rtAView));

        // 1. On-demand diagnostic edges: generateDiagnosticEdges=false produces 0 edges during Render(),
        //    identical first-error on invalid graph, and BuildDiagnosticEdges() materializes exact edges on demand!
        {
            ClearColorPass p0("Clear", PassSlot::PreWorld2D, rtA.value, rtAView);
            LoadColorPass p1("Load", PassSlot::World2DOpaque, rtA.value, rtAView);

            RenderPipeline pipe;
            NOVA_CHECK(context, pipe.Initialize(allocator.Context()).IsOk());
            NOVA_CHECK(context, pipe.RegisterPass(&p0).IsOk());
            NOVA_CHECK(context, pipe.RegisterPass(&p1).IsOk());

            CommandEncoder enc = std::move(MakeEncoder(*device, allocator.Context()).Value());
            RenderContext ctx{};
            ctx.device = device.Get();
            ctx.encoder = &enc;
            ctx.generateDiagnosticEdges = false;

            NOVA_CHECK(context, pipe.Render(ctx).IsOk());
            NOVA_CHECK(context, pipe.CompiledEdges().IsEmpty() && pipe.LastPlanStats().edgeCount == 0u);

            NOVA_CHECK(context, pipe.BuildDiagnosticEdges().IsOk());
            NOVA_CHECK(context, !pipe.CompiledEdges().IsEmpty() &&
                                       pipe.LastPlanStats().edgeCount == static_cast<u32>(pipe.CompiledEdges().Size()));

            // Negative parity: feedback loop rejected identically with generateDiagnosticEdges=false vs true.
            FeedbackPass fb("FbParity", PassSlot::PostProcess, rtA.value, rtAView);
            NOVA_CHECK(context, pipe.RegisterPass(&fb).IsOk());

            NOVA_CHECK(context, enc.Initialize(*device, allocator.Context(), {}).IsOk());
            ctx.generateDiagnosticEdges = false;
            const Result<void> rOff = pipe.Render(ctx);
            const StringView passOff = pipe.LastFailedPassName();

            NOVA_CHECK(context, enc.Initialize(*device, allocator.Context(), {}).IsOk());
            ctx.generateDiagnosticEdges = true;
            const Result<void> rOn = pipe.Render(ctx);
            const StringView passOn = pipe.LastFailedPassName();
            NOVA_CHECK(context, rOff.IsErr() && rOn.IsErr() && rOff.Code() == rOn.Code() && passOff == passOn &&
                                       passOff == StringView("FbParity"));
        }

        // 2. Plan cache hit re-verifies actual bindings (undeclared binding inside Execute MUST fail on cache hit!).
        {
            struct SneakyData {
                rhi::TextureViewHandle validView{};
                rhi::TextureViewHandle undeclaredView{};
                bool sneaky = false;
            };
            rhi::TextureHandle rtExtra{};
            rhi::TextureViewHandle rtExtraView{};
            NOVA_CHECK(context, MakeSimpleTarget(*device, 64, 64, rtExtra, rtExtraView));
            SneakyData sd{rtAView, rtExtraView, false};

            FlexibleG08Pass pass("CacheHitCheck", PassSlot::PreWorld2D);
            pass.AddUsage(PassUsage::ColorAttachmentClear(rtA.value));
            pass.userData = &sd;
            pass.execFn = [](RenderContext& c, void* ud) noexcept -> Result<void> {
                const auto* d = static_cast<const SneakyData*>(ud);
                RenderPassColorAttachment att{};
                att.view = d->sneaky ? d->undeclaredView : d->validView;
                att.loadOp = rhi::LoadOp::Clear;
                att.storeOp = rhi::StoreOp::Store;
                RenderPassDesc rpd{};
                rpd.colorAttachments = Span<const RenderPassColorAttachment>(&att, 1u);
                const Result<void> b = c.encoder->BeginRenderPass(rpd);
                return b.IsErr() ? b : c.encoder->EndRenderPass();
            };

            RenderPipeline pipe;
            NOVA_CHECK(context, pipe.Initialize(allocator.Context()).IsOk());
            NOVA_CHECK(context, pipe.RegisterPass(&pass).IsOk());

            CommandEncoder enc = std::move(MakeEncoder(*device, allocator.Context()).Value());
            RenderContext ctx{};
            ctx.device = device.Get();
            ctx.encoder = &enc;
            NOVA_CHECK(context, pipe.Render(ctx).IsOk() && !pipe.LastPlanStats().cacheHit);

            // Warm cache hit succeeds with 0 heap allocations.
            NOVA_CHECK(context, enc.Initialize(*device, allocator.Context(), {}).IsOk());
            ctx.frameIndex = 1u;
            const uint64_t allocsBefore = allocator.TotalAllocations();
            NOVA_CHECK(context, pipe.Render(ctx).IsOk() && pipe.LastPlanStats().cacheHit);
            NOVA_CHECK(context, allocator.TotalAllocations() == allocsBefore);

            // Next warm cache hit swaps to undeclared target inside Execute -> STILL caught!
            sd.sneaky = true;
            NOVA_CHECK(context, enc.Initialize(*device, allocator.Context(), {}).IsOk());
            ctx.frameIndex = 2u;
            NOVA_CHECK(context, pipe.Render(ctx).Code() == ErrorCode::InvalidState);
            NOVA_CHECK(context, pipe.LastFailedPassName() == StringView("CacheHitCheck") &&
                                       pipe.LastFailure().resourceHandle == rtExtra.value);
        }

        // 3. Safe Direct FBO 0 output route selection & enforcement in RenderPipeline.
        {
            OutputTargetRequest req{};
            req.surfaceExtent = rhi::Extent2D{0u, 0u};
            OutputTargetDecision dec = SelectOutputTargetRoute(req);
            NOVA_CHECK(context, dec.route == OutputTargetRoute::SuspendedZeroArea &&
                                       HasDirectOutputBlocker(dec.blockers, DirectOutputBlocker::ZeroExtent));

            req.surfaceExtent = rhi::Extent2D{800u, 600u};
            req.renderExtent = rhi::Extent2D{800u, 600u};
            req.allowDirectDefaultFramebuffer = true;
            req.surfaceAvailable = true;
            dec = SelectOutputTargetRoute(req);
            NOVA_CHECK(context, dec.route == OutputTargetRoute::DirectDefaultFramebuffer &&
                                       dec.blockers == DirectOutputBlocker::None && dec.singlePresenterConfirmed);

            // Half-zero renderExtent must flag RequiresResolutionScaling (rev-spec-5 #223).
            OutputTargetRequest halfZero = req;
            halfZero.renderExtent = rhi::Extent2D{800u, 0u};
            dec = SelectOutputTargetRoute(halfZero);
            NOVA_CHECK(context, dec.route == OutputTargetRoute::ManagedOffscreenTarget &&
                                       HasDirectOutputBlocker(dec.blockers,
                                                              DirectOutputBlocker::RequiresResolutionScaling));

            // Blockers: HostBlitActive, Readback, PostProcess, RollbackIsolation, SampleCountMismatch.
            OutputTargetRequest blocked = req;
            blocked.hostBlitActive = true;
            blocked.hasReadback = true;
            blocked.hasPostProcess = true;
            blocked.requiresRollbackIsolation = true;
            blocked.targetSampleCount = 4u;
            blocked.surfaceSampleCount = 1u;
            dec = SelectOutputTargetRoute(blocked);
            NOVA_CHECK(context, dec.route == OutputTargetRoute::ManagedOffscreenTarget &&
                                       HasDirectOutputBlocker(dec.blockers, DirectOutputBlocker::HostBlitActive) &&
                                       HasDirectOutputBlocker(dec.blockers, DirectOutputBlocker::RequiresReadback) &&
                                       HasDirectOutputBlocker(dec.blockers, DirectOutputBlocker::RequiresPostProcess) &&
                                       HasDirectOutputBlocker(dec.blockers,
                                                              DirectOutputBlocker::RequiresRollbackIsolation) &&
                                       HasDirectOutputBlocker(dec.blockers, DirectOutputBlocker::SampleCountMismatch));

            // RenderPipeline rejects a pass claiming targetsDefaultFramebuffer=true when blocked by readback!
            FlexibleG08Pass fbo0Pass("DirectFbo0", PassSlot::PresentBlit, PassFlags::AllowPassMerge);
            fbo0Pass.provideRenderPassDesc = true;
            fbo0Pass.rpDesc.colorAttachmentCount = 1u;
            fbo0Pass.rpDesc.colorAttachments[0].view = rtAView;
            fbo0Pass.rpDesc.colorAttachments[0].loadOp = rhi::LoadOp::Clear;
            fbo0Pass.rpDesc.colorAttachments[0].storeOp = rhi::StoreOp::Store;
            fbo0Pass.rpDesc.targetsDefaultFramebuffer = true;
            fbo0Pass.rpDesc.surfaceExtent = rhi::Extent2D{64u, 64u};
            fbo0Pass.AddUsage(PassUsage::ColorAttachmentClear(rtA.value));

            RenderPipeline pipe;
            NOVA_CHECK(context, pipe.Initialize(allocator.Context()).IsOk());
            NOVA_CHECK(context, pipe.RegisterPass(&fbo0Pass).IsOk());
            CommandEncoder enc = std::move(MakeEncoder(*device, allocator.Context()).Value());
            RenderContext ctx{};
            ctx.device = device.Get();
            ctx.encoder = &enc;
            ctx.allowDirectDefaultFramebuffer = true;
            ctx.hasReadback = true;
            ctx.defaultFramebufferExtent = rhi::Extent2D{64u, 64u};
            NOVA_CHECK(context, pipe.Render(ctx).Code() == ErrorCode::InvalidState);

            ctx.hasReadback = false;
            NOVA_CHECK(context, enc.Initialize(*device, allocator.Context(), {}).IsOk());
            NOVA_CHECK(context, pipe.Render(ctx).IsOk() &&
                                       pipe.LastOutputDecision().route == OutputTargetRoute::DirectDefaultFramebuffer);
        }

        // 4. Fence-gated TransientRenderTargetPool (reuse only after fence completion, cap reclaim, lost device).
        {
            TransientRenderTargetPool pool;
            NOVA_CHECK(context, pool.Initialize(allocator.Context(), 2u, 1024u * 1024u).IsOk());

            RenderTargetDesc d64{};
            d64.extent = rhi::Extent2D{64u, 64u};
            d64.colorFormat = rhi::Format::RGBA8Unorm;
            RenderTargetDesc d32{};
            d32.extent = rhi::Extent2D{32u, 32u};
            d32.colorFormat = rhi::Format::RGBA8Unorm;
            RenderTargetDesc d16{};
            d16.extent = rhi::Extent2D{16u, 16u};
            d16.colorFormat = rhi::Format::RGBA8Unorm;

            const Result<rhi::u32> idx0 = pool.Acquire(*device, d64);
            NOVA_CHECK(context, idx0.IsOk() && pool.AcquireMisses() == 1u && pool.ActiveCount() == 1u);

            // Submit a dummy empty command buffer to obtain a real in-flight SubmissionToken.
            CommandEncoder dummyEnc = std::move(MakeEncoder(*device, allocator.Context()).Value());
            const Result<rhi::CommandBuffer> dummyCb = dummyEnc.Finish();
            NOVA_CHECK(context, dummyCb.IsOk());
            const Result<rhi::SubmissionToken> tok = device->Submit(dummyCb.Value());
            NOVA_CHECK(context, tok.IsOk());

            // Cross-epoch retire token MUST be rejected.
            rhi::SubmissionToken badEpochTok = tok.Value();
            badEpochTok.epoch += 1u;
            NOVA_CHECK(context, pool.Release(idx0.Value(), badEpochTok).Code() == ErrorCode::InvalidArgument);

            // Valid release with in-flight token: Acquire(d64) MUST NOT reuse while token is incomplete!
            NOVA_CHECK(context, pool.Release(idx0.Value(), tok.Value()).IsOk());
            const Result<rhi::u32> idx1 = pool.Acquire(*device, d64);
            NOVA_CHECK(context, idx1.IsOk() && idx1.Value() != idx0.Value() && pool.AcquireMisses() == 2u &&
                                       pool.AcquireHits() == 0u);

            // Complete GPU submission -> Acquire(d64) after releasing idx1 MUST hit!
            device->CompleteSubmissionsUpTo(tok.Value().value);
            NOVA_CHECK(context, pool.Release(idx1.Value(), tok.Value()).IsOk());
            const Result<rhi::u32> hitIdx = pool.Acquire(*device, d64);
            NOVA_CHECK(context, hitIdx.IsOk() && pool.AcquireHits() == 1u);

            // Entry cap (maxEntries=2) reclaim must free ONLY 1 idle slot (not wipe all idle slots!).
            NOVA_CHECK(context, pool.Release(hitIdx.Value(), tok.Value()).IsOk());
            const Result<rhi::u32> idx32 = pool.Acquire(*device, d32);
            NOVA_CHECK(context, idx32.IsOk());
            NOVA_CHECK(context, pool.Release(idx32.Value(), tok.Value()).IsOk());
            // Both d64 (one surviving idle slot) and d32 should be resident; acquiring d64 should HIT!
            const Result<rhi::u32> hitSurviving = pool.Acquire(*device, d64);
            NOVA_CHECK(context, hitSurviving.IsOk() && pool.AcquireHits() == 2u);
            NOVA_CHECK(context, pool.Release(hitSurviving.Value(), tok.Value()).IsOk());
            // Acquiring d16 when 2 valid idle entries exist reclaims 1 slot cleanly and succeeds.
            const Result<rhi::u32> idx16 = pool.Acquire(*device, d16);
            NOVA_CHECK(context, idx16.IsOk());
            NOVA_CHECK(context, pool.Release(idx16.Value(), tok.Value()).IsOk());
            NOVA_CHECK(context, pool.PeakConcurrentBytes() > 0u && pool.ResidentBytes() > 0u);

            // Lost device Reset must succeed cleanly without failing on Destroy calls!
            device->SimulateDeviceLost(ErrorCode::DeviceLost);
            NOVA_CHECK(context, pool.Reset(*device).IsOk() && pool.ResidentBytes() == 0u && pool.ActiveCount() == 0u);
        }
    }
    NOVA_CHECK(context, allocator.ActiveBlocks() == 0);
}

void C0905MultiViewportSafeAreaAndScissorClamping(TestContext& context) {
    auto floatFromBits = [](rhi::u32 bits) noexcept -> float {
        float value = 0.0f;
        memcpy(&value, &bits, sizeof(float));
        return value;
    };
    auto floatToBits = [](float value) noexcept -> rhi::u32 {
        rhi::u32 bits = 0u;
        memcpy(&bits, &value, sizeof(rhi::u32));
        return bits;
    };
    const float kNan = floatFromBits(0x7FC00000u);
    const float kSnan = floatFromBits(0x7FA00001u);
    const float kPosInf = floatFromBits(0x7F800000u);
    const float kNegInf = floatFromBits(0xFF800000u);
    const float kNegZero = floatFromBits(0x80000000u);

    // 1. Reject NaN / sNaN / +Inf / -Inf / negative extents / bad depth / negative safe-area / oversized surface.
    {
        const rhi::Extent2D surface{1080u, 2400u};
        const rhi::ViewportRect validVp{10.0f, 20.0f, 100.0f, 200.0f, 0.0f, 1.0f};

        rhi::ViewportRect bad = validVp;
        bad.x = kNan;
        NOVA_CHECK(context, Viewport::ClampViewportRect(bad, surface).Code() == ErrorCode::InvalidArgument);
        bad = validVp;
        bad.y = kPosInf;
        NOVA_CHECK(context, Viewport::ClampViewportRect(bad, surface).Code() == ErrorCode::InvalidArgument);
        bad = validVp;
        bad.width = kNegInf;
        NOVA_CHECK(context, Viewport::ClampViewportRect(bad, surface).Code() == ErrorCode::InvalidArgument);
        bad = validVp;
        bad.height = kSnan;
        NOVA_CHECK(context, Viewport::ClampViewportRect(bad, surface).Code() == ErrorCode::InvalidArgument);
        bad = validVp;
        bad.height = -1.0f;
        NOVA_CHECK(context, Viewport::ClampViewportRect(bad, surface).Code() == ErrorCode::InvalidArgument);
        bad = validVp;
        bad.width = -0.5f;
        NOVA_CHECK(context, Viewport::ClampViewportRect(bad, surface).Code() == ErrorCode::InvalidArgument);
        bad = validVp;
        bad.minDepth = 0.8f;
        bad.maxDepth = 0.2f;
        NOVA_CHECK(context, Viewport::ClampViewportRect(bad, surface).Code() == ErrorCode::InvalidArgument);
        bad = validVp;
        bad.minDepth = -0.1f;
        NOVA_CHECK(context, Viewport::ClampViewportRect(bad, surface).Code() == ErrorCode::InvalidArgument);
        bad = validVp;
        bad.maxDepth = 1.5f;
        NOVA_CHECK(context, Viewport::ClampViewportRect(bad, surface).Code() == ErrorCode::InvalidArgument);
        bad = validVp;
        bad.minDepth = kNan;
        NOVA_CHECK(context, Viewport::ClampViewportRect(bad, surface).Code() == ErrorCode::InvalidArgument);
        bad = validVp;
        bad.maxDepth = kPosInf;
        NOVA_CHECK(context, Viewport::ClampViewportRect(bad, surface).Code() == ErrorCode::InvalidArgument);
        NOVA_CHECK(context, Viewport::ClampViewportRect(validVp, rhi::Extent2D{0x80000001u, 100u}).Code() ==
                                   ErrorCode::InvalidArgument);
        NOVA_CHECK(context, Viewport::ClampViewportRect(validVp, rhi::Extent2D{100u, 0x80000001u}).Code() ==
                                   ErrorCode::InvalidArgument);

        const SafeAreaInsets negSafeL{-1.0f, 0.0f, 0.0f, 0.0f};
        const SafeAreaInsets negSafeT{0.0f, -0.25f, 0.0f, 0.0f};
        const SafeAreaInsets negSafeR{0.0f, 0.0f, -2.0f, 0.0f};
        const SafeAreaInsets negSafeB{0.0f, 0.0f, 0.0f, -0.5f};
        const SafeAreaInsets nanSafe{0.0f, kNan, 0.0f, 0.0f};
        const SafeAreaInsets infSafe{0.0f, 0.0f, kPosInf, 0.0f};
        const SafeAreaInsets negInfSafe{0.0f, 0.0f, 0.0f, kNegInf};
        NOVA_CHECK(context, Viewport::ClampViewportRect(validVp, surface, negSafeL).Code() == ErrorCode::InvalidArgument);
        NOVA_CHECK(context, Viewport::ClampViewportRect(validVp, surface, nanSafe).Code() == ErrorCode::InvalidArgument);
        NOVA_CHECK(context, Viewport::ClampViewportRect(validVp, surface, infSafe).Code() == ErrorCode::InvalidArgument);
        NOVA_CHECK(context, Viewport::ClampViewportRect(validVp, surface, negInfSafe).Code() == ErrorCode::InvalidArgument);
        NOVA_CHECK(context,
                   Viewport::ClampScissorRect(rhi::Rect2D{0, 0, 100, 100}, surface, negSafeL).Code() ==
                           ErrorCode::InvalidArgument);
        NOVA_CHECK(context,
                   Viewport::ClampScissorRect(rhi::Rect2D{0, 0, 100, 100}, surface, nanSafe).Code() ==
                           ErrorCode::InvalidArgument);
        NOVA_CHECK(context,
                   Viewport::ClampScissorRect(rhi::Rect2D{0, 0, 100, 100}, surface, infSafe).Code() ==
                           ErrorCode::InvalidArgument);
        NOVA_CHECK(context, Viewport::ClampScissorRect(rhi::Rect2D{0, 0, 100, 100},
                                                       rhi::Extent2D{0x80000001u, 100u})
                                    .Code() == ErrorCode::InvalidArgument);
        NOVA_CHECK(context, Viewport::ClampScissorRect(rhi::Rect2D{0, 0, 100, 100},
                                                       rhi::Extent2D{100u, 0x80000001u})
                                    .Code() == ErrorCode::InvalidArgument);

        Viewport vp;
        NOVA_CHECK(context, vp.SetSafeAreaInsets(negSafeL).Code() == ErrorCode::InvalidArgument);
        NOVA_CHECK(context, vp.SetSafeAreaInsets(negSafeT).Code() == ErrorCode::InvalidArgument);
        NOVA_CHECK(context, vp.SetSafeAreaInsets(negSafeR).Code() == ErrorCode::InvalidArgument);
        NOVA_CHECK(context, vp.SetSafeAreaInsets(negSafeB).Code() == ErrorCode::InvalidArgument);
        NOVA_CHECK(context, vp.SetSafeAreaInsets(nanSafe).Code() == ErrorCode::InvalidArgument);
        NOVA_CHECK(context, vp.SetSafeAreaInsets(infSafe).Code() == ErrorCode::InvalidArgument);
        NOVA_CHECK(context, vp.SetSafeAreaInsets(negInfSafe).Code() == ErrorCode::InvalidArgument);
        // -0.0f safe-area insets are accepted and normalized to +0.0f.
        NOVA_CHECK(context, vp.SetSafeAreaInsets(SafeAreaInsets{kNegZero, kNegZero, kNegZero, kNegZero}).IsOk());
        NOVA_CHECK(context, floatToBits(vp.SafeArea().left) == 0u && floatToBits(vp.SafeArea().top) == 0u &&
                                   floatToBits(vp.SafeArea().right) == 0u && floatToBits(vp.SafeArea().bottom) == 0u);
        NOVA_CHECK(context, vp.SetScale(kNan).Code() == ErrorCode::InvalidArgument);
        NOVA_CHECK(context, vp.SetScale(kPosInf).Code() == ErrorCode::InvalidArgument);
        NOVA_CHECK(context, vp.SetScale(kNegInf).Code() == ErrorCode::InvalidArgument);
        NOVA_CHECK(context, vp.SetTargetExtent(rhi::Extent2D{0x80000001u, 100u}).Code() == ErrorCode::InvalidArgument);
        NOVA_CHECK(context, vp.SetTargetExtent(rhi::Extent2D{100u, 0x80000001u}).Code() == ErrorCode::InvalidArgument);
        NOVA_CHECK(context, vp.ResolveClampedForTarget(surface, nanSafe).Code() == ErrorCode::InvalidArgument);
        NOVA_CHECK(context,
                   vp.ResolveClampedForTarget(rhi::Extent2D{0x80000001u, 100u}).Code() == ErrorCode::InvalidArgument);
        NOVA_CHECK(context,
                   vp.ClampSubScissorForTarget(rhi::Rect2D{0, 0, 10, 10}, surface, infSafe).Code() ==
                           ErrorCode::InvalidArgument);
        NOVA_CHECK(context,
                   vp.ClampSubScissorForTarget(rhi::Rect2D{0, 0, 10, 10}, rhi::Extent2D{100u, 0x80000001u}).Code() ==
                           ErrorCode::InvalidArgument);

        // Negative origin and OOB right/bottom clamp cleanly without UB.
        const Result<rhi::ViewportRect> negOriginClamped =
                Viewport::ClampViewportRect(rhi::ViewportRect{-25.0f, -10.0f, 100.0f, 50.0f, 0.0f, 1.0f},
                                            rhi::Extent2D{64u, 32u});
        NOVA_CHECK(context, negOriginClamped.IsOk() && negOriginClamped.Value().x == 0.0f &&
                                   negOriginClamped.Value().y == 0.0f && negOriginClamped.Value().width == 64.0f &&
                                   negOriginClamped.Value().height == 32.0f);

        const Result<rhi::Rect2D> oobScissor =
                Viewport::ClampScissorRect(rhi::Rect2D{-50, 2200, 2000, 500}, surface,
                                           SafeAreaInsets{0.0f, 120.0f, 0.0f, 80.0f});
        NOVA_CHECK(context, oobScissor.IsOk() && oobScissor.Value().x == 0 && oobScissor.Value().y == 2200 &&
                                   oobScissor.Value().width == 1080u && oobScissor.Value().height == 120u);

        // Extreme INT32_MIN/INT32_MAX/UINT32_MAX scissors never signed/unsigned overflow.
        const Result<rhi::Rect2D> hugeNegScissor =
                Viewport::ClampScissorRect(rhi::Rect2D{INT32_MIN, INT32_MIN, UINT32_MAX, UINT32_MAX}, surface,
                                           SafeAreaInsets{10.0f, 120.0f, 20.0f, 80.0f});
        NOVA_CHECK(context, hugeNegScissor.IsOk() && hugeNegScissor.Value().x == 10 &&
                                   hugeNegScissor.Value().y == 120 && hugeNegScissor.Value().width == 1050u &&
                                   hugeNegScissor.Value().height == 2200u);
        const Result<rhi::Rect2D> hugePosScissor =
                Viewport::ClampScissorRect(rhi::Rect2D{INT32_MAX, INT32_MAX, UINT32_MAX, UINT32_MAX}, surface,
                                           SafeAreaInsets{10.0f, 120.0f, 20.0f, 80.0f});
        NOVA_CHECK(context, hugePosScissor.IsOk() && hugePosScissor.Value().width == 0u &&
                                   hugePosScissor.Value().height == 0u);

        // Sub-rect completely inside top notch collapses safely to empty.
        const Result<rhi::Rect2D> notchOnly =
                Viewport::ClampScissorRect(rhi::Rect2D{0, 0, 1080, 100}, surface,
                                           SafeAreaInsets{0.0f, 120.0f, 0.0f, 80.0f});
        NOVA_CHECK(context, notchOnly.IsOk() && notchOnly.Value().width == 0u && notchOnly.Value().height == 0u);
    }

    // 2. Portrait mobile (1080x2400) split-screen top/bottom multi-viewport isolation.
    {
        const rhi::Extent2D portrait{1080u, 2400u};
        const SafeAreaInsets portraitSafe{0.0f, 120.0f, 0.0f, 80.0f};

        Viewport topVp;
        NOVA_CHECK(context, topVp.SetReferenceExtent(1080u, 2400u).IsOk());
        NOVA_CHECK(context, topVp.SetRect(0, 0, 1080u, 1200u).IsOk());
        NOVA_CHECK(context, topVp.SetTargetExtent(portrait).IsOk());
        NOVA_CHECK(context, topVp.SetSafeAreaInsets(portraitSafe).IsOk());

        Viewport botVp;
        NOVA_CHECK(context, botVp.SetReferenceExtent(1080u, 2400u).IsOk());
        NOVA_CHECK(context, botVp.SetRect(0, 1200, 1080u, 1200u).IsOk());
        NOVA_CHECK(context, botVp.SetTargetExtent(portrait).IsOk());
        NOVA_CHECK(context, botVp.SetSafeAreaInsets(portraitSafe).IsOk());

        const Result<ClampedViewportResult> topRes = topVp.ResolveClampedForTarget(portrait);
        const Result<ClampedViewportResult> botRes = botVp.ResolveClampedForTarget(portrait);
        NOVA_CHECK(context, topRes.IsOk() && topRes.Value().valid && topRes.Value().scissor.x == 0 &&
                                   topRes.Value().scissor.y == 120 && topRes.Value().scissor.width == 1080u &&
                                   topRes.Value().scissor.height == 1080u);
        NOVA_CHECK(context, botRes.IsOk() && botRes.Value().valid && botRes.Value().scissor.x == 0 &&
                                   botRes.Value().scissor.y == 1200 && botRes.Value().scissor.width == 1080u &&
                                   botRes.Value().scissor.height == 1120u);
        // Zero overlap between top and bottom viewports, both strictly inside safe area.
        NOVA_CHECK(context, topRes.Value().scissor.y + static_cast<i32>(topRes.Value().scissor.height) <=
                                   botRes.Value().scissor.y);
        NOVA_CHECK(context, botRes.Value().scissor.y + static_cast<i32>(botRes.Value().scissor.height) <=
                                   static_cast<i32>(portrait.height) - 80);
        // ContainsPixel respects safe-area cutout boundaries.
        NOVA_CHECK(context, !topVp.ContainsPixel(540u, 119u) && topVp.ContainsPixel(540u, 120u));
        NOVA_CHECK(context, botVp.ContainsPixel(540u, 2319u) && !botVp.ContainsPixel(540u, 2320u));

        // Oversized sub-scissor inside top viewport is clamped to top viewport's safe bounds (cannot bleed into bottom).
        const Result<rhi::Rect2D> topClip = topVp.ClampSubScissorForTarget(rhi::Rect2D{-20, 0, 1400, 2000}, portrait);
        NOVA_CHECK(context, topClip.IsOk() && topClip.Value().x == 0 && topClip.Value().y == 120 &&
                                   topClip.Value().width == 1080u && topClip.Value().height == 1080u);
        // Bottom sub-scissor spilling upward cannot bleed into top viewport or bottom home indicator.
        const Result<rhi::Rect2D> botClip = botVp.ClampSubScissorForTarget(rhi::Rect2D{0, 1000, 1080, 1500}, portrait);
        NOVA_CHECK(context, botClip.IsOk() && botClip.Value().x == 0 && botClip.Value().y == 1200 &&
                                   botClip.Value().width == 1080u && botClip.Value().height == 1120u);
    }

    // 3. Landscape mobile (2400x1080) split-screen left/right + fractional safe-area rounding (ceil/floor)
    //    + non-mutating offscreen override + sub-pixel collapse.
    {
        const rhi::Extent2D landscape{2400u, 1080u};
        const SafeAreaInsets landscapeSafe{120.25f, 0.0f, 60.25f, 48.5f};

        Viewport leftVp;
        NOVA_CHECK(context, leftVp.SetReferenceExtent(2400u, 1080u).IsOk());
        NOVA_CHECK(context, leftVp.SetRect(0, 0, 1200u, 1080u).IsOk());
        NOVA_CHECK(context, leftVp.SetTargetExtent(landscape).IsOk());
        NOVA_CHECK(context, leftVp.SetSafeAreaInsets(landscapeSafe).IsOk());

        Viewport rightVp;
        NOVA_CHECK(context, rightVp.SetReferenceExtent(2400u, 1080u).IsOk());
        NOVA_CHECK(context, rightVp.SetRect(1200, 0, 1200u, 1080u).IsOk());
        NOVA_CHECK(context, rightVp.SetTargetExtent(landscape).IsOk());
        NOVA_CHECK(context, rightVp.SetSafeAreaInsets(landscapeSafe).IsOk());

        const Result<ClampedViewportResult> leftRes = leftVp.ResolveClampedForTarget(landscape);
        const Result<ClampedViewportResult> rightRes = rightVp.ResolveClampedForTarget(landscape);
        // Left: ceil(120.25) = 121 .. 1200 => width 1079; height floor(1080 - 48.5) = 1031.
        NOVA_CHECK(context, leftRes.IsOk() && leftRes.Value().valid && leftRes.Value().scissor.x == 121 &&
                                   leftRes.Value().scissor.y == 0 && leftRes.Value().scissor.width == 1079u &&
                                   leftRes.Value().scissor.height == 1031u);
        // Right: 1200 .. floor(2400 - 60.25) = 2339 => width 1139; height 1031.
        NOVA_CHECK(context, rightRes.IsOk() && rightRes.Value().valid && rightRes.Value().scissor.x == 1200 &&
                                   rightRes.Value().scissor.y == 0 && rightRes.Value().scissor.width == 1139u &&
                                   rightRes.Value().scissor.height == 1031u);
        // Sub-scissor from left viewport spilling into right viewport stays isolated to [121, 1200).
        const Result<rhi::Rect2D> leftSub =
                leftVp.ClampSubScissorForTarget(rhi::Rect2D{1000, 500, 500, 700}, landscape);
        NOVA_CHECK(context, leftSub.IsOk() && leftSub.Value().x == 1000 && leftSub.Value().y == 500 &&
                                   leftSub.Value().width == 200u && leftSub.Value().height == 531u);

        // Explicit target + safe-area override does not mutate stored TargetExtent or SafeArea.
        const Result<ClampedViewportResult> offscreenOverride =
                leftVp.ResolveClampedForTarget(rhi::Extent2D{1200u, 540u}, SafeAreaInsets{10.0f, 10.0f, 10.0f, 10.0f});
        NOVA_CHECK(context, offscreenOverride.IsOk() && offscreenOverride.Value().valid &&
                                   offscreenOverride.Value().scissor.x == 10 &&
                                   offscreenOverride.Value().scissor.y == 10 &&
                                   offscreenOverride.Value().scissor.width == 590u &&
                                   offscreenOverride.Value().scissor.height == 520u);
        NOVA_CHECK(context, leftVp.TargetExtent().width == 2400u && leftVp.TargetExtent().height == 1080u &&
                                   leftVp.SafeArea().left == 120.25f && leftVp.SafeArea().bottom == 48.5f);

        // Sub-pixel safe-area window collapses cleanly to invalid/empty (0 whole pixels).
        Viewport narrowVp;
        NOVA_CHECK(context, narrowVp.SetReferenceExtent(64u, 64u).IsOk());
        NOVA_CHECK(context, narrowVp.SetRect(0, 0, 64u, 64u).IsOk());
        NOVA_CHECK(context, narrowVp.SetTargetExtent(rhi::Extent2D{64u, 64u}).IsOk());
        NOVA_CHECK(context, narrowVp.SetSafeAreaInsets(SafeAreaInsets{31.75f, 0.0f, 31.75f, 0.0f}).IsOk());
        const Result<ClampedViewportResult> narrowRes = narrowVp.ResolveClampedForTarget(rhi::Extent2D{64u, 64u});
        NOVA_CHECK(context, narrowRes.IsOk() && !narrowRes.Value().valid && narrowRes.Value().scissor.width == 0u &&
                                   narrowRes.Value().viewport.width == 0.0f && narrowVp.IsEmpty());
        const Result<rhi::Rect2D> narrowSub =
                narrowVp.ClampSubScissorForTarget(rhi::Rect2D{0, 0, 64, 64}, rhi::Extent2D{64u, 64u});
        NOVA_CHECK(context, narrowSub.IsOk() && narrowSub.Value().width == 0u && narrowSub.Value().height == 0u);
    }

    // 4. Portrait->Landscape rotation invalidates RenderPipeline plan cache with ViewportChanged,
    //    and excessive safe-area collapsing viewport triggers SuspendedZeroArea cleanly and recovers.
    {
        TestAllocator allocator;
        {
            auto created = MakeDevice(allocator.Context());
            NOVA_CHECK(context, created.IsOk());
            if (created.IsErr()) return;
            Unique<rhi::NullDevice> device = std::move(created.Value());

            rhi::TextureHandle rt{};
            rhi::TextureViewHandle rtView{};
            NOVA_CHECK(context, MakeSimpleTarget(*device, 64, 64, rt, rtView));

            ClearColorPass clearPass("ClearSafe", PassSlot::PreWorld2D, rt.value, rtView);
            RenderPipeline pipe;
            NOVA_CHECK(context, pipe.Initialize(allocator.Context()).IsOk());
            NOVA_CHECK(context, pipe.RegisterPass(&clearPass).IsOk());

            Viewport vp;
            NOVA_CHECK(context, vp.SetReferenceExtent(64u, 64u).IsOk());
            NOVA_CHECK(context, vp.SetRect(0, 0, 64u, 64u).IsOk());
            NOVA_CHECK(context, vp.SetTargetExtent(rhi::Extent2D{64u, 128u}).IsOk());
            NOVA_CHECK(context, vp.SetSafeAreaInsets(SafeAreaInsets{0.0f, 8.0f, 0.0f, 6.0f}).IsOk());

            CommandEncoder enc = std::move(MakeEncoder(*device, allocator.Context()).Value());
            RenderContext ctx{};
            ctx.device = device.Get();
            ctx.encoder = &enc;
            ctx.activeViewport = &vp;
            NOVA_CHECK(context, pipe.Render(ctx).IsOk() && !pipe.LastPlanStats().cacheHit &&
                                       clearPass.executeCount == 1u);

            // Safe-area-only change (same target extent) invalidates cached plan with ViewportChanged.
            NOVA_CHECK(context, vp.SetSafeAreaInsets(SafeAreaInsets{4.0f, 12.0f, 4.0f, 6.0f}).IsOk());
            NOVA_CHECK(context, enc.Initialize(*device, allocator.Context(), {}).IsOk());
            ctx.frameIndex = 1u;
            NOVA_CHECK(context, pipe.Render(ctx).IsOk() && !pipe.LastPlanStats().cacheHit &&
                                       HasInvalidation(pipe.LastPlanStats().invalidationReasons,
                                                       PlanInvalidationReason::ViewportChanged) &&
                                       clearPass.executeCount == 2u);

            // Rotating portrait -> landscape invalidates cached plan with ViewportChanged.
            NOVA_CHECK(context, vp.SetTargetExtent(rhi::Extent2D{128u, 64u}).IsOk());
            NOVA_CHECK(context, vp.SetSafeAreaInsets(SafeAreaInsets{8.0f, 0.0f, 6.0f, 4.0f}).IsOk());
            NOVA_CHECK(context, enc.Initialize(*device, allocator.Context(), {}).IsOk());
            ctx.frameIndex = 2u;
            NOVA_CHECK(context, pipe.Render(ctx).IsOk() && !pipe.LastPlanStats().cacheHit &&
                                       HasInvalidation(pipe.LastPlanStats().invalidationReasons,
                                                       PlanInvalidationReason::ViewportChanged) &&
                                       clearPass.executeCount == 3u);

            // Collapsing safe-area insets makes viewport empty -> SuspendedZeroArea skip.
            NOVA_CHECK(context, vp.SetSafeAreaInsets(SafeAreaInsets{70.0f, 0.0f, 70.0f, 0.0f}).IsOk());
            NOVA_CHECK(context, vp.IsEmpty());
            NOVA_CHECK(context, enc.Initialize(*device, allocator.Context(), {}).IsOk());
            ctx.frameIndex = 3u;
            NOVA_CHECK(context, pipe.Render(ctx).IsOk() && clearPass.executeCount == 3u &&
                                       pipe.LastOutputDecision().route == OutputTargetRoute::SuspendedZeroArea);
            const RenderGraphExecutionDiagnostics zeroDiag = pipe.QueryExecutionDiagnostics();
            NOVA_CHECK(context, zeroDiag.valid && zeroDiag.passTimings.IsEmpty() &&
                                       zeroDiag.transientPeak.livePassCount == 0u &&
                                       zeroDiag.transientPeak.peakTransientAttachments == 0u &&
                                       zeroDiag.transientPeak.peakTransientBytes == 0u);

            // Restoring safe-area recovers rendering cleanly on the next frame.
            NOVA_CHECK(context, vp.SetSafeAreaInsets(SafeAreaInsets{4.0f, 4.0f, 4.0f, 4.0f}).IsOk());
            NOVA_CHECK(context, !vp.IsEmpty());
            NOVA_CHECK(context, enc.Initialize(*device, allocator.Context(), {}).IsOk());
            ctx.frameIndex = 4u;
            NOVA_CHECK(context, pipe.Render(ctx).IsOk() && clearPass.executeCount == 4u);
        }
        NOVA_CHECK(context, allocator.ActiveBlocks() == 0);
    }
}

void C0906ExecutionDiagnosticsPassMergeCutAndTransientPeak(TestContext& context) {
    TestAllocator allocator;
    {
        auto created = MakeDevice(allocator.Context());
        NOVA_CHECK(context, created.IsOk());
        if (created.IsErr()) return;
        Unique<rhi::NullDevice> device = std::move(created.Value());

        rhi::TextureHandle blurXTex{};
        rhi::TextureViewHandle blurXView{};
        rhi::TextureHandle blurYTex{};
        rhi::TextureViewHandle blurYView{};
        rhi::TextureHandle finalRt{};
        rhi::TextureViewHandle finalView{};
        NOVA_CHECK(context, MakeSimpleTarget(*device, 64, 64, blurXTex, blurXView));   // 64*64*4 = 16384 B
        NOVA_CHECK(context, MakeSimpleTarget(*device, 32, 32, blurYTex, blurYView));   // 32*32*4 = 4096 B
        NOVA_CHECK(context, MakeSimpleTarget(*device, 128, 128, finalRt, finalView));  // 128*128*4 = 65536 B

        // Minimal pipeline for Draw & DrawIndexed counting.
        const rhi::ShaderModuleHandle vs =
                device->CreateShaderModule({StringView("vs"), rhi::ShaderStage::Vertex, StringView("main"),
                                            StringView("src")})
                        .Value();
        const rhi::ShaderModuleHandle fs =
                device->CreateShaderModule({StringView("fs"), rhi::ShaderStage::Fragment, StringView("main"),
                                            StringView("src")})
                        .Value();
        const rhi::PipelineLayoutHandle pl =
                device->CreatePipelineLayout({StringView("pl"), Span<const rhi::BindGroupLayoutHandle>()}).Value();
        rhi::ColorTargetState cts{};
        cts.format = rhi::Format::RGBA8Unorm;
        rhi::RenderPipelineDesc rpd{};
        rpd.layout = pl;
        rpd.vertexShader = vs;
        rpd.fragmentShader = fs;
        rpd.colorTargets = Span<const rhi::ColorTargetState>(&cts, 1u);
        const rhi::RenderPipelineHandle rpo = device->CreateRenderPipeline(rpd).Value();

        rhi::BufferDesc idxDesc{};
        idxDesc.size = 64u;
        idxDesc.usage = rhi::BufferUsage::Index | rhi::BufferUsage::CopyDst;
        idxDesc.memory = rhi::MemoryType::CPUToGPU;
        const rhi::BufferHandle idxBuf = device->CreateBuffer(idxDesc).Value();

        auto makeColorRpDesc = [](rhi::TextureViewHandle view, rhi::LoadOp loadOp, rhi::StoreOp storeOp,
                                  rhi::Extent2D renderExt, rhi::Extent2D surfaceExt = {128u, 128u}) noexcept
                -> RenderPassAttachmentDesc {
            RenderPassAttachmentDesc d{};
            d.colorAttachmentCount = 1u;
            d.colorAttachments[0].view = view;
            d.colorAttachments[0].loadOp = loadOp;
            d.colorAttachments[0].storeOp = storeOp;
            d.surfaceExtent = surfaceExt;
            d.renderArea = rhi::Rect2D{0, 0, renderExt.width, renderExt.height};
            return d;
        };

        struct StepClock {
            rhi::u64 nowNs = 0u;
            rhi::u64 stepNs = 25000u; // 25 us per query
        };
        auto stepClockFn = [](void* ud) noexcept -> rhi::u64 {
            auto* clk = static_cast<StepClock*>(ud);
            const rhi::u64 current = clk->nowNs;
            clk->nowNs += clk->stepNs;
            return current;
        };
        struct RewindClock {
            rhi::u64 nowNs = 100000u;
        };
        auto rewindClockFn = [](void* ud) noexcept -> rhi::u64 {
            auto* clk = static_cast<RewindClock*>(ud);
            const rhi::u64 current = clk->nowNs;
            clk->nowNs = current >= 10000u ? (current - 10000u) : 0u;
            return current;
        };

        struct DrawArgs {
            rhi::RenderPipelineHandle pipe{};
            rhi::BufferHandle idxBuf{};
            u32 drawCount = 0u;
            u32 indexedCount = 0u;
        };
        DrawArgs uiDrawArgs{rpo, idxBuf, 2u, 1u};
        DrawArgs overlayDrawArgs{rpo, idxBuf, 3u, 0u};

        // Pass 0: PopupBlurX (transient 16384 B, cullable, mergeable)
        FlexibleG08Pass blurX("BlurX", PassSlot::PostProcess, PassFlags::AllowCulling | PassFlags::AllowPassMerge);
        blurX.provideRenderPassDesc = true;
        blurX.rpDesc = makeColorRpDesc(blurXView, rhi::LoadOp::Clear, rhi::StoreOp::Store, {64u, 64u});
        blurX.AddUsage(PassUsage::TransientColorAttachmentClear(blurXTex.value));

        // Pass 1: PopupBlurY (samples blurX -> SampledDependency cut, transient 4096 B, cullable, mergeable)
        FlexibleG08Pass blurY("BlurY", PassSlot::PostProcess, PassFlags::AllowCulling | PassFlags::AllowPassMerge);
        blurY.provideRenderPassDesc = true;
        blurY.rpDesc = makeColorRpDesc(blurYView, rhi::LoadOp::Clear, rhi::StoreOp::Store, {32u, 32u});
        blurY.AddUsage(PassUsage::SampledTextureRead(blurXTex.value));
        blurY.AddUsage(PassUsage::TransientColorAttachmentClear(blurYTex.value));

        // Pass 2: ScreenUI (samples blurY -> SampledDependency cut, writes finalRt, 2 Draw + 1 DrawIndexed = 3 draws)
        FlexibleG08Pass screenUi("ScreenUI", PassSlot::ScreenCanvasUI,
                                 PassFlags::HasSideEffect | PassFlags::AllowPassMerge);
        screenUi.provideRenderPassDesc = true;
        screenUi.rpDesc = makeColorRpDesc(finalView, rhi::LoadOp::Clear, rhi::StoreOp::Store, {128u, 128u});
        screenUi.AddUsage(PassUsage::SampledTextureRead(blurYTex.value));
        screenUi.AddUsage(PassUsage::ColorAttachmentClear(finalRt.value));
        screenUi.AddUsage(PassUsage::BufferRead(idxBuf.value, rhi::PipelineStage::VertexInput,
                                                rhi::AccessFlags::IndexBufferRead, 0u, 64u));
        screenUi.userData = &uiDrawArgs;
        screenUi.execFn = [](RenderContext& c, void* ud) noexcept -> Result<void> {
            const auto* a = static_cast<const DrawArgs*>(ud);
            Result<void> s = c.encoder->SetPipeline(a->pipe);
            if (s.IsOk() && a->indexedCount > 0u) {
                s = c.encoder->SetIndexBuffer(a->idxBuf, rhi::IndexFormat::Uint16, 0u);
            }
            for (u32 i = 0; s.IsOk() && i < a->drawCount; ++i) {
                s = c.encoder->Draw(3u, 1u, 0u, 0u);
            }
            for (u32 i = 0; s.IsOk() && i < a->indexedCount; ++i) {
                s = c.encoder->DrawIndexed(3u, 1u, 0u, 0, 0u);
            }
            return s;
        };

        // Pass 3: Overlay (merges into ScreenUI physical pass! 3 Draws)
        FlexibleG08Pass overlay("Overlay", PassSlot::Overlay, PassFlags::HasSideEffect | PassFlags::AllowPassMerge);
        overlay.provideRenderPassDesc = true;
        overlay.rpDesc = makeColorRpDesc(finalView, rhi::LoadOp::Load, rhi::StoreOp::Store, {128u, 128u});
        overlay.AddUsage(PassUsage::ColorAttachmentLoad(finalRt.value));
        overlay.userData = &overlayDrawArgs;
        overlay.execFn = screenUi.execFn;

        RenderPipeline pipe;
        NOVA_CHECK(context, pipe.Initialize(allocator.Context(), 16u, 64u).IsOk());
        NOVA_CHECK(context, pipe.SeedExternalBufferRange(*device, idxBuf, 0u, 64u, true).IsOk());
        NOVA_CHECK(context, pipe.RegisterPass(&blurX).IsOk());
        NOVA_CHECK(context, pipe.RegisterPass(&blurY).IsOk());
        NOVA_CHECK(context, pipe.RegisterPass(&screenUi).IsOk());
        NOVA_CHECK(context, pipe.RegisterPass(&overlay).IsOk());

        // Before first render, diagnostics are cleanly empty and not yet valid.
        const RenderGraphExecutionDiagnostics preDiag = pipe.QueryExecutionDiagnostics();
        NOVA_CHECK(context, !preDiag.valid && preDiag.passTimings.IsEmpty() && preDiag.deviceEpochRecoveryCount == 0u);

        // Frame 0: BlurX + BlurY live concurrently at BlurY -> peakTransientAttachments=2, peakTransientBytes=20480.
        //          ScreenUI + Overlay merge into physical pass 2 -> mergedPassCount=1, physicalPassCount=3.
        StepClock clk{};
        CommandEncoder enc = std::move(MakeEncoder(*device, allocator.Context()).Value());
        RenderContext ctx{};
        ctx.device = device.Get();
        ctx.encoder = &enc;
        ctx.frameIndex = 0u;
        ctx.enableDeadPassCulling = true;
        ctx.enablePassMerging = true;
        ctx.clockNowNs = stepClockFn;
        ctx.clockUserData = &clk;

        NOVA_CHECK(context, pipe.Render(ctx).IsOk());
        const RenderGraphExecutionDiagnostics d0 = pipe.QueryExecutionDiagnostics();
        NOVA_CHECK(context, d0.valid && d0.activeDeviceEpoch == static_cast<rhi::u64>(device->GetEpoch()));
        NOVA_CHECK(context, d0.transientPeak.livePassCount == 4u && d0.transientPeak.culledPassCount == 0u &&
                                   d0.transientPeak.physicalPassCount == 3u && d0.transientPeak.mergedPassCount == 1u);
        NOVA_CHECK(context, d0.transientPeak.peakTransientAttachments == 2u &&
                                   d0.transientPeak.peakTransientBytes == (16384u + 4096u));
        NOVA_CHECK(context, d0.transientPeak.compiledPlanEpoch == static_cast<rhi::u64>(device->GetEpoch()) &&
                                   d0.transientPeak.recompileCount == 1u &&
                                   d0.transientPeak.lastInvalidationReason == PlanInvalidationReason::InitialCompile);
        // Cut reason histogram: FirstPass=1 (BlurX), SampledDependency=2 (BlurY, ScreenUI), None=1 (Overlay merged).
        NOVA_CHECK(context, d0.transientPeak.cutReasonCounts[static_cast<u32>(PassMergeCutReason::FirstPass)] == 1u &&
                                   d0.transientPeak.cutReasonCounts[static_cast<u32>(PassMergeCutReason::SampledDependency)] == 2u &&
                                   d0.transientPeak.cutReasonCounts[static_cast<u32>(PassMergeCutReason::None)] == 1u);
        u32 cutSum = 0u;
        for (u32 i = 0; i < kPassMergeCutReasonCount; ++i) {
            cutSum += d0.transientPeak.cutReasonCounts[i];
        }
        NOVA_CHECK(context, cutSum == d0.transientPeak.livePassCount);

        NOVA_CHECK(context, d0.passTimings.Size() == 4u);
        if (d0.passTimings.Size() == 4u) {
            NOVA_CHECK(context, d0.passTimings[0].passIndex == 0u && d0.passTimings[0].slot == PassSlot::PostProcess &&
                                       d0.passTimings[0].mergedPhysicalPassIndex == 0u && !d0.passTimings[0].culled &&
                                       d0.passTimings[0].mergeCutReason == PassMergeCutReason::FirstPass &&
                                       d0.passTimings[0].lastCpuDurationUs == 25u && d0.passTimings[0].drawItemCount == 0u);
            NOVA_CHECK(context, d0.passTimings[1].passIndex == 1u &&
                                       d0.passTimings[1].mergedPhysicalPassIndex == 1u && !d0.passTimings[1].culled &&
                                       d0.passTimings[1].mergeCutReason == PassMergeCutReason::SampledDependency &&
                                       d0.passTimings[1].lastCpuDurationUs == 25u && d0.passTimings[1].drawItemCount == 0u);
            NOVA_CHECK(context, d0.passTimings[2].passIndex == 2u &&
                                       d0.passTimings[2].slot == PassSlot::ScreenCanvasUI &&
                                       d0.passTimings[2].mergedPhysicalPassIndex == 2u && !d0.passTimings[2].culled &&
                                       d0.passTimings[2].mergeCutReason == PassMergeCutReason::SampledDependency &&
                                       d0.passTimings[2].lastCpuDurationUs == 25u && d0.passTimings[2].drawItemCount == 3u);
            NOVA_CHECK(context, d0.passTimings[3].passIndex == 3u && d0.passTimings[3].slot == PassSlot::Overlay &&
                                       d0.passTimings[3].mergedPhysicalPassIndex == 2u && !d0.passTimings[3].culled &&
                                       d0.passTimings[3].mergeCutReason == PassMergeCutReason::None &&
                                       d0.passTimings[3].lastCpuDurationUs == 25u && d0.passTimings[3].drawItemCount == 3u);
        }

        // Frame 1: Steady-state cache hit -> ZERO heap allocations during Render() + QueryExecutionDiagnostics()!
        NOVA_CHECK(context, enc.Initialize(*device, allocator.Context(), {}).IsOk());
        ctx.frameIndex = 1u;
        const uint64_t allocsBefore = allocator.TotalAllocations();
        NOVA_CHECK(context, pipe.Render(ctx).IsOk() && pipe.LastPlanStats().cacheHit);
        const RenderGraphExecutionDiagnostics d1 = pipe.QueryExecutionDiagnostics();
        NOVA_CHECK(context, allocator.TotalAllocations() == allocsBefore);
        NOVA_CHECK(context, d1.transientPeak.recompileCount == 1u &&
                                   d1.transientPeak.lastInvalidationReason == PlanInvalidationReason::None &&
                                   d1.transientPeak.peakTransientAttachments == 2u &&
                                   d1.transientPeak.peakTransientBytes == (16384u + 4096u) &&
                                   d1.passTimings.Size() == 4u && d1.passTimings[2].drawItemCount == 3u &&
                                   d1.passTimings[3].drawItemCount == 3u);

        // Frame 2: Disable pass merging -> cutReasonCounts[MergingDisabled] == 3, mergedPassCount == 0.
        NOVA_CHECK(context, enc.Initialize(*device, allocator.Context(), {}).IsOk());
        ctx.frameIndex = 2u;
        ctx.enablePassMerging = false;
        NOVA_CHECK(context, pipe.Render(ctx).IsOk());
        const RenderGraphExecutionDiagnostics d2 = pipe.QueryExecutionDiagnostics();
        NOVA_CHECK(context, d2.transientPeak.physicalPassCount == 4u && d2.transientPeak.mergedPassCount == 0u &&
                                   d2.transientPeak.cutReasonCounts[static_cast<u32>(PassMergeCutReason::FirstPass)] == 1u &&
                                   d2.transientPeak.cutReasonCounts[static_cast<u32>(PassMergeCutReason::MergingDisabled)] == 3u);

        // Frame 3: Non-monotonic clock (backward timestamp) clamps duration safely to 0 without underflow.
        RewindClock rewindClk{};
        NOVA_CHECK(context, enc.Initialize(*device, allocator.Context(), {}).IsOk());
        ctx.frameIndex = 3u;
        ctx.clockNowNs = rewindClockFn;
        ctx.clockUserData = &rewindClk;
        NOVA_CHECK(context, pipe.Render(ctx).IsOk());
        const RenderGraphExecutionDiagnostics dRewind = pipe.QueryExecutionDiagnostics();
        NOVA_CHECK(context, dRewind.passTimings.Size() == 4u);
        for (size_t i = 0; i < dRewind.passTimings.Size(); ++i) {
            NOVA_CHECK(context, dRewind.passTimings[i].lastCpuDurationUs == 0u);
        }
        ctx.clockNowNs = stepClockFn;
        ctx.clockUserData = &clk;

        // Frame 4: ScreenUI stops sampling BlurY -> BlurX & BlurY culled -> transient peaks drop to 0!
        screenUi.ClearUsages();
        screenUi.AddUsage(PassUsage::ColorAttachmentClear(finalRt.value));
        screenUi.AddUsage(PassUsage::BufferRead(idxBuf.value, rhi::PipelineStage::VertexInput,
                                                rhi::AccessFlags::IndexBufferRead, 0u, 64u));
        NOVA_CHECK(context, enc.Initialize(*device, allocator.Context(), {}).IsOk());
        ctx.frameIndex = 4u;
        ctx.enablePassMerging = true;
        NOVA_CHECK(context, pipe.Render(ctx).IsOk());
        const RenderGraphExecutionDiagnostics d3 = pipe.QueryExecutionDiagnostics();
        NOVA_CHECK(context, d3.transientPeak.livePassCount == 2u && d3.transientPeak.culledPassCount == 2u &&
                                   d3.transientPeak.physicalPassCount == 1u && d3.transientPeak.mergedPassCount == 1u &&
                                   d3.transientPeak.peakTransientAttachments == 0u &&
                                   d3.transientPeak.peakTransientBytes == 0u);
        if (d3.passTimings.Size() == 4u) {
            NOVA_CHECK(context, d3.passTimings[0].culled &&
                                       d3.passTimings[0].mergedPhysicalPassIndex == rhi::kInvalidIndex32 &&
                                       d3.passTimings[0].drawItemCount == 0u && d3.passTimings[0].lastCpuDurationUs == 0u);
            NOVA_CHECK(context, d3.passTimings[1].culled &&
                                       d3.passTimings[1].mergedPhysicalPassIndex == rhi::kInvalidIndex32 &&
                                       d3.passTimings[1].drawItemCount == 0u && d3.passTimings[1].lastCpuDurationUs == 0u);
            NOVA_CHECK(context, !d3.passTimings[2].culled && d3.passTimings[2].mergedPhysicalPassIndex == 0u &&
                                       d3.passTimings[2].mergeCutReason == PassMergeCutReason::FirstPass &&
                                       d3.passTimings[2].drawItemCount == 3u);
            NOVA_CHECK(context, !d3.passTimings[3].culled && d3.passTimings[3].mergedPhysicalPassIndex == 0u &&
                                       d3.passTimings[3].mergeCutReason == PassMergeCutReason::None &&
                                       d3.passTimings[3].drawItemCount == 3u);
        }
    }
    NOVA_CHECK(context, allocator.ActiveBlocks() == 0);
}

void C0907DeviceEpochResetRecoveryAndZeroLeakLoop(TestContext& context) {
    TestAllocator allocator;
    {
        // Uninitialized pipeline rejects RecoverFromDeviceEpochReset.
        RenderPipeline uninitPipe;
        NOVA_CHECK(context, uninitPipe.RecoverFromDeviceEpochReset(1u).Code() == ErrorCode::InvalidState);

        RenderPipeline pipe;
        NOVA_CHECK(context, pipe.Initialize(allocator.Context(), 16u, 64u).IsOk());
        NOVA_CHECK(context, pipe.RecoverFromDeviceEpochReset(0u).Code() == ErrorCode::InvalidArgument);
        NOVA_CHECK(context, pipe.DeviceEpochRecoveryCount() == 0u);

        FlexibleG08Pass transientPass("TransientPass", PassSlot::PreWorld2D,
                                      PassFlags::AllowCulling | PassFlags::AllowPassMerge);
        transientPass.provideRenderPassDesc = true;
        FlexibleG08Pass finalPass("FinalPass", PassSlot::ScreenCanvasUI,
                                  PassFlags::HasSideEffect | PassFlags::AllowPassMerge);
        finalPass.provideRenderPassDesc = true;
        NOVA_CHECK(context, pipe.RegisterPass(&transientPass).IsOk());
        NOVA_CHECK(context, pipe.RegisterPass(&finalPass).IsOk());

        auto configureForDevice = [&](rhi::IDevice& dev, rhi::TextureHandle& outTrans,
                                      rhi::TextureViewHandle& outTransView, rhi::TextureHandle& outFinal,
                                      rhi::TextureViewHandle& outFinalView) -> bool {
            if (!MakeSimpleTarget(dev, 64, 64, outTrans, outTransView) ||
                !MakeSimpleTarget(dev, 64, 64, outFinal, outFinalView)) {
                return false;
            }
            transientPass.ClearUsages();
            transientPass.AddUsage(PassUsage::TransientColorAttachmentClear(outTrans.value));
            transientPass.rpDesc = RenderPassAttachmentDesc{};
            transientPass.rpDesc.colorAttachmentCount = 1u;
            transientPass.rpDesc.colorAttachments[0].view = outTransView;
            transientPass.rpDesc.colorAttachments[0].loadOp = rhi::LoadOp::Clear;
            transientPass.rpDesc.colorAttachments[0].storeOp = rhi::StoreOp::Store;
            transientPass.rpDesc.surfaceExtent = rhi::Extent2D{64u, 64u};
            transientPass.rpDesc.renderArea = rhi::Rect2D{0, 0, 64u, 64u};

            finalPass.ClearUsages();
            finalPass.AddUsage(PassUsage::SampledTextureRead(outTrans.value));
            finalPass.AddUsage(PassUsage::ColorAttachmentClear(outFinal.value));
            finalPass.rpDesc = RenderPassAttachmentDesc{};
            finalPass.rpDesc.colorAttachmentCount = 1u;
            finalPass.rpDesc.colorAttachments[0].view = outFinalView;
            finalPass.rpDesc.colorAttachments[0].loadOp = rhi::LoadOp::Clear;
            finalPass.rpDesc.colorAttachments[0].storeOp = rhi::StoreOp::Store;
            finalPass.rpDesc.surfaceExtent = rhi::Extent2D{64u, 64u};
            finalPass.rpDesc.renderArea = rhi::Rect2D{0, 0, 64u, 64u};
            return true;
        };

        // Run 5 full device-epoch loss + reset + recompile + cache-hit cycles.
        constexpr u32 kCycles = 5u;
        rhi::u64 prevEpoch = 0u;
        for (u32 cycle = 0; cycle < kCycles; ++cycle) {
            auto created = MakeDevice(allocator.Context());
            NOVA_CHECK(context, created.IsOk());
            if (created.IsErr()) return;
            Unique<rhi::NullDevice> device = std::move(created.Value());
            const rhi::u64 epoch = static_cast<rhi::u64>(device->GetEpoch());
            NOVA_CHECK(context, epoch > prevEpoch);
            prevEpoch = epoch;

            if (cycle > 0u) {
                NOVA_CHECK(context, pipe.RecoverFromDeviceEpochReset(epoch).IsOk());
                NOVA_CHECK(context, pipe.DeviceEpochRecoveryCount() == static_cast<rhi::u64>(cycle));
                // Stale tracker resources, transient lifetimes, and pending submissions must be released cleanly.
                NOVA_CHECK(context, !pipe.HasPendingSubmission() && pipe.StateTracker().BufferCount() == 0u &&
                                           pipe.StateTracker().TextureCount() == 0u &&
                                           pipe.CompiledLifetimes().IsEmpty() &&
                                           pipe.CompiledPhysicalPasses().IsEmpty());
                const RenderGraphExecutionDiagnostics resetDiag = pipe.QueryExecutionDiagnostics();
                NOVA_CHECK(context, resetDiag.valid && resetDiag.passTimings.IsEmpty() &&
                                           resetDiag.activeDeviceEpoch == epoch &&
                                           resetDiag.deviceEpochRecoveryCount == static_cast<rhi::u64>(cycle) &&
                                           resetDiag.transientPeak.compiledPlanEpoch == epoch &&
                                           resetDiag.transientPeak.peakTransientAttachments == 0u &&
                                           resetDiag.transientPeak.peakTransientBytes == 0u &&
                                           resetDiag.transientPeak.lastInvalidationReason ==
                                                   PlanInvalidationReason::DeviceEpochChanged);
                // Rendering before updating stale old-epoch pass handles fails with CrossContext and leaves
                // passTimings empty while preserving DeviceEpochChanged pending recovery state.
                CommandEncoder staleEnc = std::move(MakeEncoder(*device, allocator.Context()).Value());
                RenderContext staleCtx{};
                staleCtx.device = device.Get();
                staleCtx.encoder = &staleEnc;
                NOVA_CHECK(context, pipe.Render(staleCtx).Code() == ErrorCode::CrossContext);
                NOVA_CHECK(context, pipe.QueryExecutionDiagnostics().passTimings.IsEmpty());
            }

            rhi::TextureHandle transTex{};
            rhi::TextureViewHandle transView{};
            rhi::TextureHandle finalTex{};
            rhi::TextureViewHandle finalView{};
            NOVA_CHECK(context, configureForDevice(*device, transTex, transView, finalTex, finalView));

            // Frame A on this epoch: deterministic recompile (InitialCompile on cycle 0, DeviceEpochChanged on cycles 1..4).
            CommandEncoder encA = std::move(MakeEncoder(*device, allocator.Context()).Value());
            RenderContext ctx{};
            ctx.device = device.Get();
            ctx.encoder = &encA;
            ctx.frameIndex = cycle * 10u;
            NOVA_CHECK(context, pipe.Render(ctx).IsOk());
            const PlanInvalidationReason expectedReason =
                    cycle == 0u ? PlanInvalidationReason::InitialCompile : PlanInvalidationReason::DeviceEpochChanged;
            NOVA_CHECK(context, !pipe.LastPlanStats().cacheHit &&
                                       pipe.LastPlanStats().invalidationReasons == expectedReason &&
                                       pipe.LastPlanStats().recompileCount == static_cast<rhi::u64>(cycle + 1u));
            const RenderGraphExecutionDiagnostics diagA = pipe.QueryExecutionDiagnostics();
            NOVA_CHECK(context, diagA.valid && diagA.activeDeviceEpoch == epoch &&
                                       diagA.transientPeak.compiledPlanEpoch == epoch &&
                                       diagA.transientPeak.recompileCount == static_cast<rhi::u64>(cycle + 1u) &&
                                       diagA.transientPeak.lastInvalidationReason == expectedReason &&
                                       diagA.transientPeak.peakTransientAttachments == 1u &&
                                       diagA.transientPeak.peakTransientBytes == 16384u);
            // Tracker only holds the 2 live textures of this epoch (never accumulates stale old-epoch handles!).
            NOVA_CHECK(context, pipe.StateTracker().TextureCount() == 2u);

            Result<rhi::CommandBuffer> cbA = encA.Finish();
            NOVA_CHECK(context, cbA.IsOk() && device->Submit(cbA.Value()).IsOk());

            // Frame B on same epoch: steady-state cache hit with 0 heap allocations.
            CommandEncoder encB = std::move(MakeEncoder(*device, allocator.Context()).Value());
            ctx.encoder = &encB;
            ctx.frameIndex = cycle * 10u + 1u;
            ctx.deferStateCommit = true; // Leave deferred submission pending before simulated device loss!
            const uint64_t allocsBefore = allocator.TotalAllocations();
            NOVA_CHECK(context, pipe.Render(ctx).IsOk() && pipe.LastPlanStats().cacheHit);
            NOVA_CHECK(context, allocator.TotalAllocations() == allocsBefore && pipe.HasPendingSubmission());

            // Simulate device loss mid-frame (pending deferred submission gets aborted cleanly by next recovery).
            device->SimulateDeviceLost(ErrorCode::DeviceLost);
            NOVA_CHECK(context, pipe.Render(ctx).Code() == ErrorCode::InvalidState); // pending submission still blocks
        }

        // Back-to-back double recovery cleanly aborts pending submission and increments recovery count twice.
        NOVA_CHECK(context, pipe.RecoverFromDeviceEpochReset(prevEpoch + 1u).IsOk());
        NOVA_CHECK(context, pipe.RecoverFromDeviceEpochReset(prevEpoch + 2u).IsOk());
        NOVA_CHECK(context, pipe.DeviceEpochRecoveryCount() == static_cast<rhi::u64>(kCycles + 1u) &&
                                   !pipe.HasPendingSubmission() && pipe.StateTracker().TextureCount() == 0u &&
                                   pipe.QueryExecutionDiagnostics().activeDeviceEpoch == prevEpoch + 2u);
    }
    NOVA_CHECK(context, allocator.ActiveBlocks() == 0);
}

} // namespace

} // namespace nova::render::test

int main() {
    using namespace nova::render::test;
    TestContext context;
    printf("NOVA_RENDER_CORE_TESTS start\n");
    RunCase(context, "PASS-01 ordered PassSlot registration and duplicate rejection", Pass01OrderedSlots);
    RunCase(context, "PASS-02 attachment read/write declarations and disabled first clear",
            Pass02AttachmentReadsAndDisabledClear);
    RunCase(context, "PASS-03 offscreen target, next-pass read and feedback loop rejection",
            Pass03OffscreenAndFeedback);
    RunCase(context, "PASS-04 viewport scaling, independent targets, zero-area skip and recovery",
            Pass04ViewportScalingAndZeroArea);
    RunCase(context, "PASS-05 window render target rebuild and resolved size change",
            Pass05WindowTargetRebuild);
    RunCase(context, "CORE-01 Material, RenderWorld and PipelineCache", Core01MaterialWorldAndPipelineCache);
    RunCase(context, "C09-01 frozen input, RAW/WAR/WAW edges, disjoint ranges and barrier merge",
            C0901FrozenInputEdgesAndBarrierMerge);
    RunCase(context, "C09-02 reverse-check views/subresources/offsets/load-store and negative rejections",
            C0902ReverseChecksAndNegativeRejections);
    RunCase(context, "C09-03 plan cache hit, zero steady-state allocs, destroyed texture and invalidations",
            C0903PlanCacheAndInvalidationBoundaries);
    RunCase(context, "C09-04 deferred submit and segmented second-segment partial failure recovery",
            C0904DeferredAndSegmentedPartialSubmitFailure);
    RunCase(context, "G08-01 dead-branch culling, popup blur, exclusive upload skip and side effects",
            G0801DeadBranchCullingAndSideEffects);
    RunCase(context, "G08-02 planned write-range 48B/96B preflight, DevicePreflightHandle and version prefix",
            G0802PlannedUploadsPreflightAndVersions);
    RunCase(context, "G08-03 physical pass merging, empty clear, merge-disabled control, cuts and draw-only",
            G0803PassMergingCutsAndDrawOnlyContract);
    RunCase(context, "G08-04 on-demand diagnostic edges, cache-hit recheck, direct FBO 0 and transient pool",
            G0804DiagnosticEdgesCacheHitDirectFbo0AndPool);
    RunCase(context, "C09-05 multi-viewport safe-area and scissor clamping without OOB UB",
            C0905MultiViewportSafeAreaAndScissorClamping);
    RunCase(context, "C09-06 execution diagnostics pass merge/cut, draw counts, timing and transient peak",
            C0906ExecutionDiagnosticsPassMergeCutAndTransientPeak);
    RunCase(context, "C09-07 repeated device-epoch reset recovery with zero leaks and clean recompile",
            C0907DeviceEpochResetRecoveryAndZeroLeakLoop);
    printf("NOVA_RENDER_CORE_TESTS summary cases=%llu checks=%llu failures=%llu failed_cases=%llu\n",
           static_cast<unsigned long long>(context.cases),
           static_cast<unsigned long long>(context.checks),
           static_cast<unsigned long long>(context.failures),
           static_cast<unsigned long long>(context.failedCases));
    if (context.failures == 0) {
        printf("NOVA_RENDER_CORE_TESTS PASS\n");
        return 0;
    }
    printf("NOVA_RENDER_CORE_TESTS FAIL\n");
    return 1;
}

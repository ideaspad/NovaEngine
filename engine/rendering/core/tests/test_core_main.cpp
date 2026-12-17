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
            NOVA_CHECK(context, reader.Next(record) && record.op == rhi::CommandOp::BeginRenderPass);
            const rhi::CommandBeginRenderPassPayload* begin = record.TryAs<rhi::CommandBeginRenderPassPayload>();
            NOVA_CHECK(context, begin != nullptr && begin->colorCount == 1 &&
                                       begin->colorAttachments[0].loadOp == rhi::LoadOp::Clear &&
                                       begin->colorAttachments[0].storeOp == rhi::StoreOp::Store);
            NOVA_CHECK(context, reader.Next(record) && record.op == rhi::CommandOp::EndRenderPass);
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
            NOVA_CHECK(context, buffer.Value().CommandCount() == 2 &&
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
                                   pipeline.RenderCount() == 1 && resumedEncoder.CommandCount() == 2);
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
                rhi::TextureViewHandle view;
                rhi::LoadOp loadOp;
                rhi::StoreOp storeOp;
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
                rhi::TextureViewHandle rtView;
                rhi::RenderPipelineHandle pipe;
                rhi::BindGroupHandle bg;
                rhi::u32 dynOffset;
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
                rhi::BufferHandle src;
                rhi::BufferHandle dst;
                rhi::TextureHandle tex;
                bool doTexCopy;
                u32 mip;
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
                    ic->dev->SimulateNextSubmitPartialFailure(1u, ErrorCode::InternalError);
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

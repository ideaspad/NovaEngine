void TestBatchGraph(TestContext& ctx) {
    TestAllocator alloc;
    {
        NullRendererFixture fx;
        NOVA_CHECK(ctx, fx.Create(alloc.Context(), 384u, 1024u, 1024u));
        if (!fx.device) return;
        auto& device = *fx.device.Get();
        const auto tex = fx.MakeSampledTexture();
        Graphics2D g;
        Batcher2D batcher;
        NOVA_CHECK(ctx, g.Initialize(alloc.Context(), 16u, 16u, 16u).IsOk());
        NOVA_CHECK(ctx, batcher.Initialize(alloc.Context(), 16u, 16u, 16u).IsOk());
        auto compile = [&](uint32_t count) {
            g.BeginFrame();
            g.SetDefaultPipelines(fx.instancedPipeline, fx.meshPipeline);
            g.SetDefaultSampler(fx.sampler);
            const Rect2 rect(Vec2(0, 0), Vec2(1, 1));
            for (uint32_t i = 0; i < count; ++i) {
                NOVA_CHECK(ctx, g.DrawImage(tex, rect, rect, 0, 0, 0xFFFFFF00u + i).IsOk());
            }
            NOVA_CHECK(ctx, batcher.Compile(g, {}).IsOk());
        };
        auto cfg = fx.MakeSubmitConfig(384u);
        auto& ring = device.GetUploadRing();
        rhi::CommandEncoder encoder;
        compile(0);
        NOVA_CHECK(ctx, batcher.Prepare(g, cfg).IsOk());
        NOVA_CHECK(ctx, encoder.Initialize(device, alloc.Context()).IsOk());
        NOVA_CHECK(ctx, batcher.Record(encoder).IsOk() && encoder.PassCount() == 1u);
        encoder.Abort();
        compile(3);
        NOVA_CHECK(ctx, batcher.Record(encoder).IsErr());
        const auto first = batcher.SubmitToDevice(g, cfg);
        NOVA_CHECK(ctx, first.IsOk());
        if (!first) return;
        NOVA_CHECK(ctx, batcher.SubmitToDevice(g, cfg).Code() == ErrorCode::OutOfCapacity);
        NOVA_CHECK(ctx, ring.UsedBytes() == 144u && device.Stats().drawCalls == 1u);
        cfg.instanceOffset = 256u;
        const auto second = batcher.SubmitToDevice(g, cfg);
        NOVA_CHECK(ctx, second.IsOk());
        if (!second) return;
        compile(4);
        cfg.instanceOffset = 512u;
        cfg.allowStallReclaim = true; // Legacy presenting caller must still never wait.
        NOVA_CHECK(ctx, batcher.SubmitToDevice(g, cfg).Code() == ErrorCode::OutOfCapacity);
        NOVA_CHECK(ctx, ring.UsedBytes() == 288u && device.Stats().drawCalls == 2u);
        NOVA_CHECK(ctx, !device.IsComplete(first.Value().lastSubmissionToken));
        device.CompleteSubmissionsUpTo(first.Value().lastSubmissionToken.value);
        NOVA_CHECK(ctx, batcher.Prepare(g, cfg).IsOk());
        const auto writes = batcher.Uploads();
        NOVA_CHECK(ctx, writes.Size() == 2u && writes[0].bytes.Size() == 96u && writes[0].offset == 512u &&
                         writes[1].bytes.Size() == 96u && writes[1].offset == 608u);
        NOVA_CHECK(ctx, encoder.Initialize(device, alloc.Context()).IsOk());
        const auto plan = batcher.Record(encoder);
        NOVA_CHECK(ctx, plan && plan.Value().drawCallsEncoded == 1u && plan.Value().chunksSubmitted == 0u);
        NOVA_CHECK(ctx, ring.UsedBytes() == 144u && device.LastSubmittedToken() == second.Value().lastSubmissionToken);
        auto commands = encoder.Finish();
        NOVA_CHECK(ctx, commands.IsOk());
        if (!commands) return;
        for (size_t i = 0; i < writes.Size(); ++i) {
            NOVA_CHECK(ctx, device.WriteBuffer(writes[i].buffer, writes[i].offset, writes[i].bytes).IsOk());
        }
        NOVA_CHECK(ctx, device.Submit(commands.Value()).IsOk());
        NOVA_CHECK(ctx, device.Stats().drawCalls == 3u && ring.UsedBytes() == 336u);
        const auto* expected = reinterpret_cast<const rhi::u8*>(batcher.UploadInstances().Data());
        NOVA_CHECK(ctx, std::memcmp(ring.Bytes().Data() + 288u, expected, 96u) == 0 &&
                         std::memcmp(ring.Bytes().Data(), expected + 96u, 96u) == 0 &&
                         std::memcmp(ring.Bytes().Data() + 144u, expected, 144u) == 0);
        device.CompleteAllSubmissions();
        cfg.instanceOffset = 1024u;
        NOVA_CHECK(ctx, batcher.Prepare(g, cfg).Code() == ErrorCode::OutOfCapacity && batcher.Uploads().IsEmpty());
        cfg.instanceOffset = 0;
        NOVA_CHECK(ctx, batcher.SubmitToDevice(g, cfg).IsOk() && device.Stats().drawCalls == 4u);
        device.CompleteAllSubmissions();

        // A failed segment publishes no token. The first segment already succeeded,
        // so retain its token, invalidate the affected target and record a fresh clear.
        const auto prefix = device.LastSubmittedToken();
        compile(1);
        cfg.instanceOffset = 256u;
        cfg.initialColorLoadOp = rhi::LoadOp::Load;
        device.SimulateNextSubmitPartialFailure(1u, ErrorCode::InternalError);
        NOVA_CHECK(ctx, batcher.SubmitToDevice(g, cfg).Code() == ErrorCode::InternalError);
        NOVA_CHECK(ctx, !batcher.SubmittedPrefix().lastSubmissionToken.IsValid() &&
                         device.LastSubmittedToken() == prefix && device.Stats().drawCalls == 4u);
        NOVA_CHECK(ctx, device.IsResourceContentsInvalidated(rhi::ResourceKind::Texture, fx.colorTexture.value));
        cfg.initialColorLoadOp = rhi::LoadOp::Clear;
        const auto retry = batcher.SubmitToDevice(g, cfg);
        NOVA_CHECK(ctx, retry && retry.Value().lastSubmissionToken.value == prefix.value + 1u &&
                         device.Stats().drawCalls == 5u);
        NOVA_CHECK(ctx, !device.IsResourceContentsInvalidated(rhi::ResourceKind::Texture, fx.colorTexture.value));
        device.CompleteAllSubmissions();

        rhi::BufferDesc desc{};
        desc.size = 512u;
        desc.usage = rhi::BufferUsage::Uniform | rhi::BufferUsage::CopyDst | rhi::BufferUsage::Vertex;
        const auto shared = device.CreateBuffer(desc);
        NOVA_CHECK(ctx, shared.IsOk());
        if (!shared) return;
        const rhi::u8 bytes[64]{};
        cfg.instanceGpuBuffer = shared.Value();
        cfg.instanceOffset = 0u;
        cfg.constants = {shared.Value(), 0u, {bytes, sizeof(bytes)}};
        NOVA_CHECK(ctx, batcher.Prepare(g, cfg).IsErr()); // overlaps instance bytes
        cfg.constants.offset = 255u;
        NOVA_CHECK(ctx, batcher.Prepare(g, cfg).IsErr()); // unaligned
        cfg.constants.offset = 512u;
        NOVA_CHECK(ctx, batcher.Prepare(g, cfg).Code() == ErrorCode::OutOfCapacity);
        cfg.constants.offset = 256u;
        cfg.instanceOffset = UINT64_MAX - 3u;
        NOVA_CHECK(ctx, batcher.Prepare(g, cfg).Code() == ErrorCode::OutOfCapacity);
        cfg.instanceOffset = 0u;
        NOVA_CHECK(ctx, batcher.Prepare(g, cfg).IsOk() && batcher.Uploads().Size() == 2u);
        const auto withUniform = batcher.SubmitToDevice(g, cfg);
        NOVA_CHECK(ctx, withUniform && withUniform.Value().uploadBytes == 112u && device.Stats().drawCalls == 6u);
        NOVA_CHECK(ctx, batcher.Uploads().IsEmpty());
        device.CompleteAllSubmissions();
        NOVA_CHECK(ctx, device.DestroyBuffer(shared.Value()).IsOk());
    }
    NOVA_CHECK(ctx, alloc.ActiveBlocks() == 0u);
}

// A first-use texture is initialized only by the candidate attachment clear.
// A rejected preflight or failed prefix must leave it uninitialized.
void TestOffscreenPrefix(TestContext& ctx) {
    TestAllocator alloc;
    {
        NullRendererFixture fx;
        NOVA_CHECK(ctx, fx.Create(alloc.Context(), 512u, 128u, 128u));
        if (!fx.device) return;
        auto& device = *fx.device.Get();
        struct LoadPass final : IRenderPass {
            rhi::TextureHandle color{};
            rhi::TextureViewHandle view{};
            StringView Name() const override { return StringView("PrefixReader"); }
            PassSlot Slot() const override { return PassSlot::ScreenCanvasUI; }
            Result<void> DescribeUses(const RenderContext&, PassUsageList& uses) const override {
                return uses.Add(PassUsage::ColorAttachmentLoad(color.value));
            }
            Result<void> Execute(RenderContext& frame) override {
                rhi::RenderPassColorAttachment attachment{};
                attachment.view = view;
                attachment.loadOp = rhi::LoadOp::Load;
                attachment.storeOp = rhi::StoreOp::Store;
                rhi::RenderPassDesc pass{};
                pass.colorAttachments = {&attachment, 1u};
                const auto begin = frame.encoder->BeginRenderPass(pass);
                return begin ? frame.encoder->EndRenderPass() : begin;
            }
        } reader;
        reader.color = fx.colorTexture;
        reader.view = fx.colorView;
        RenderPipeline pipe;
        NOVA_CHECK(ctx, pipe.Initialize(alloc.Context()).IsOk());
        NOVA_CHECK(ctx, pipe.RegisterPass(&reader).IsOk());
        rhi::CommandEncoder encoder;
        NOVA_CHECK(ctx, encoder.Initialize(device, alloc.Context()).IsOk());
        rhi::RenderPassColorAttachment clear{};
        clear.view = fx.colorView;
        clear.loadOp = rhi::LoadOp::Clear;
        clear.storeOp = rhi::StoreOp::Store;
        rhi::RenderPassDesc desc{};
        desc.colorAttachments = {&clear, 1u};
        NOVA_CHECK(ctx, encoder.BeginRenderPass(desc).IsOk() && encoder.EndRenderPass().IsOk());
        auto commands = encoder.Finish();
        NOVA_CHECK(ctx, commands.IsOk());
        if (!commands) return;
        const rhi::PlannedSegmentDesc segment{&commands.Value(), 1u};
        struct Prefix {
            rhi::IDevice* device;
            const rhi::CommandBuffer* commands;
            bool reject = true;
            uint32_t calls = 0u;
        } prefix{fx.device.Get(), &commands.Value()};
        RenderContext frame{};
        frame.device = fx.device.Get();
        frame.frameIndex = 1u;
        frame.prefixSegments = {&segment, 1u};
        frame.prefixColors = {&fx.colorTexture, 1u};
        frame.prefixContext = &prefix;
        frame.submitPrefix = [](void* raw) noexcept -> Result<void> {
            auto& pending = *static_cast<Prefix*>(raw);
            ++pending.calls;
            if (pending.reject) {
                return Error{ErrorCode::IOError, {}, {}, 0u};
            }
            const auto result = pending.device->Submit(*pending.commands);
            if (!result) return result.GetError();
            return Result<void>::Success();
        };
        auto run = [&]() noexcept -> Result<void> {
            rhi::CommandEncoder main;
            const auto initialized = main.Initialize(device, alloc.Context());
            if (!initialized) return initialized;
            rhi::CommandBuffer command;
            const FrameSegmentSpec plan{0u, 1u, &main, &command};
            SegmentedSubmitResult result{};
            ++frame.frameIndex;
            return pipe.ExecuteSegmentedFrame(frame, {&plan, 1u}, nullptr, nullptr, result);
        };
        const auto start = device.LastSubmittedToken();
        rhi::CommandEncoder legacy;
        NOVA_CHECK(ctx, legacy.Initialize(device, alloc.Context()).IsOk());
        frame.encoder = &legacy;
        NOVA_CHECK(ctx, pipe.Render(frame).Code() == ErrorCode::InvalidArgument);
        frame.encoder = nullptr;
        const rhi::TextureHandle duplicateTargets[2] = {fx.colorTexture, fx.colorTexture};
        const rhi::PlannedSegmentDesc duplicateSegments[2] = {segment, segment};
        frame.prefixColors = {duplicateTargets, 2u};
        frame.prefixSegments = {duplicateSegments, 2u};
        NOVA_CHECK(ctx, run().Code() == ErrorCode::InvalidArgument && prefix.calls == 0u);
        frame.prefixSegments = {&segment, 1u};
        frame.prefixColors = {&fx.colorTexture, 1u};
        rhi::PlannedUploadDesc bad{};
        bad.handleRaw = fx.instanceBuffer.value;
        bad.byteOffset = 128u;
        bad.byteSize = 64u;
        frame.prefixUploads = {&bad, 1u};
        NOVA_CHECK(ctx, run().IsErr() && prefix.calls == 0u);
        NOVA_CHECK(ctx, device.LastSubmittedToken() == start);
        frame.prefixUploads = {};
        NOVA_CHECK(ctx, run().Code() == ErrorCode::IOError && prefix.calls == 1u);
        NOVA_CHECK(ctx, device.LastSubmittedToken() == start);
        NOVA_CHECK(ctx, !device.IsTextureSubresourceWritten(fx.colorTexture, 0u, 0u, rhi::TextureAspect::Color));
        const auto submit = frame.submitPrefix;
        frame.prefixSegments = {};
        frame.prefixColors = {};
        frame.submitPrefix = nullptr;
        NOVA_CHECK(ctx, run().IsErr());
        frame.prefixSegments = {&segment, 1u};
        frame.prefixColors = {&fx.colorTexture, 1u};
        prefix.reject = false;
        frame.submitPrefix = submit;
        NOVA_CHECK(ctx, run().IsOk());
        NOVA_CHECK(ctx, device.LastSubmittedToken().value == start.value + 2u);
        NOVA_CHECK(ctx, device.IsTextureSubresourceWritten(fx.colorTexture, 0u, 0u, rhi::TextureAspect::Color));
        device.CompleteAllSubmissions();
    }
    NOVA_CHECK(ctx, alloc.ActiveBlocks() == 0u);
}

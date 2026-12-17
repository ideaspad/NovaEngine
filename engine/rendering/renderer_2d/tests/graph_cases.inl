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

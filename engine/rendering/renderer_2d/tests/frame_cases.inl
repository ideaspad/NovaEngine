// Included inside the renderer test namespace after NullRendererFixture.
void CheckBatchFrameDevice(TestContext& ctx, TestAllocator& alloc, BatchFrames2D& frames,
                           NullRendererFixture& fx, rhi::BindGroupHandle& oldGroup) {
    auto& device = *fx.device.Get();
    const auto layout = device.GetPipelineLayoutGroup(fx.pipeLayout, 0u);
    const auto a = fx.MakeSampledTexture();
    const auto b = fx.MakeSampledTexture();
    const auto va = device.CreateTextureView(a, {});
    const auto vb = device.CreateTextureView(b, {});
    const auto sampler = device.CreateSampler({});
    NOVA_CHECK(ctx, layout && va && vb && sampler);
    if (!layout || !va || !vb || !sampler) {
        return;
    }
    NOVA_CHECK(ctx, frames.Initialize(alloc.Context(), device, 3u).IsOk());
    Graphics2D g;
    Batcher2D batcher;
    NOVA_CHECK(ctx, g.Initialize(alloc.Context(), 16u, 16u, 16u).IsOk());
    NOVA_CHECK(ctx, batcher.Initialize(alloc.Context(), 16u, 16u, 16u).IsOk());
    g.SetDefaultPipelines(fx.instancedPipeline, fx.meshPipeline);
    g.SetDefaultSampler(fx.sampler);
    const Rect2 rect(Vec2(0, 0), Vec2(1, 1));
    NOVA_CHECK(ctx, g.DrawImage(a, rect, rect, 0, 0, 0xFFFFFFFFu).IsOk());
    NOVA_CHECK(ctx, g.DrawImage(b, rect, rect, 0, 0, 0xFFFFFFFFu).IsOk());
    NOVA_CHECK(ctx, batcher.Compile(g, {}).IsOk());
    using Resource = rhi::BindGroupResource;
    auto resolve = [&frames, &layout](rhi::TextureViewHandle first, rhi::TextureViewHandle second,
                                      rhi::SamplerHandle s) {
        const rhi::BindGroupEntry entries[] = {
            {0, Resource::FromTextureView(first)}, {1, Resource::FromTextureView(second)},
            {2, Resource::FromSampler(s)},
        };
        return frames.ResolveGroup({{}, layout.Value(), {entries, 3}});
    };
    rhi::BindGroupHandle original{};
    rhi::SubmissionToken tokens[3]{};
    alloc.FailNext();
    NOVA_CHECK(ctx, frames.BeginFrame(1u, 2u).Code() == ErrorCode::OutOfMemory);
    alloc.AllowAll();
    for (uint32_t i = 0; i < 4u; ++i) {
        if (i == 3u) {
            const size_t used = device.GetUploadRing().UsedBytes();
            NOVA_CHECK(ctx, frames.BeginFrame(1u, 2u).Code() == ErrorCode::OutOfCapacity);
            NOVA_CHECK(ctx, device.GetUploadRing().UsedBytes() == used && !device.IsComplete(tokens[0]));
            NOVA_CHECK(ctx, device.LastSubmittedToken() == tokens[2]);
            device.CompleteSubmissionsUpTo(tokens[0].value);
        }
        const uint64_t attempts = alloc.Attempts();
        const auto index = frames.BeginFrame(1u, 2u);
        NOVA_CHECK(ctx, index && index.Value() == i % 3u);
        if (!index) {
            return;
        }
        NOVA_CHECK(ctx, frames.RegisterView(a, vb.Value(), 1u).IsErr());
        NOVA_CHECK(ctx, frames.RegisterView(a, va.Value(), 1u).IsOk());
        NOVA_CHECK(ctx, frames.RegisterView(a, va.Value(), 2u).Code() == ErrorCode::VersionMismatch);
        const auto found = frames.FindView(a);
        NOVA_CHECK(ctx, found && found.Value() == va.Value());
        if (i > 0u) {
            NOVA_CHECK(ctx, frames.AddBatch({&original, 1u}).IsErr());
            NOVA_CHECK(ctx, frames.EndFrame(tokens[i - 1u]).IsErr());
        }
        NOVA_CHECK(ctx, resolve(va.Value(), vb.Value(), fx.sampler).IsErr());
        NOVA_CHECK(ctx, frames.RegisterView(b, vb.Value(), 1u).IsOk());
        const auto group = resolve(va.Value(), vb.Value(), fx.sampler);
        NOVA_CHECK(ctx, group.IsOk());
        if (!group) {
            return;
        }
        if (i == 0u) {
            original = group.Value();
            if (oldGroup.IsValid()) {
                NOVA_CHECK(ctx, original.DeviceEpoch() != oldGroup.DeviceEpoch());
                NOVA_CHECK(ctx, device.GetBindGroupEntries(oldGroup).IsErr());
            }
        }
        NOVA_CHECK(ctx, original == group.Value());
        NOVA_CHECK(ctx, frames.AddBatch({&original, 1u}).IsOk());
        NOVA_CHECK(ctx, frames.AddBatch({&original, 1u}).Code() == ErrorCode::OutOfCapacity);
        NOVA_CHECK(ctx, frames.InvalidateAll().IsErr());
        if (i == 3u) {
            NOVA_CHECK(ctx, alloc.Attempts() == attempts);
        }
        auto submit = fx.MakeSubmitConfig(4096u);
        submit.bindings = frames.Bindings();
        submit.instanceOffset = index.Value() * 256u;
        submit.completeFinalSubmission = false;
        const auto submitted = batcher.SubmitToDevice(g, submit);
        NOVA_CHECK(ctx, submitted && submitted.Value().drawCallsEncoded == 1u && submitted.Value().uploadBytes == 96u);
        if (!submitted) {
            return;
        }
        const auto token = submitted.Value().lastSubmissionToken;
        NOVA_CHECK(ctx, token.value == i + 1u);
        tokens[index.Value()] = token;
        NOVA_CHECK(ctx, frames.EndFrame({token.value, token.epoch + 1u}).IsErr());
        NOVA_CHECK(ctx, frames.EndFrame(token).IsOk() && frames.Bindings().IsEmpty());
        if (oldGroup.IsValid()) {
            device.CompleteAllSubmissions();
            return; // First real draw on a new device.
        }
    }
    device.CompleteAllSubmissions();
    NOVA_CHECK(ctx, frames.Stats().hits == 3u && frames.Stats().creates == 1u && frames.Stats().busyFrames == 1u);
    NOVA_CHECK(ctx, frames.BeginFrame(1u, 2u).IsOk());
    NOVA_CHECK(ctx, frames.RegisterView(a, va.Value(), 1u).IsOk());
    NOVA_CHECK(ctx, frames.RegisterView(b, vb.Value(), 1u).IsOk());
    const auto ab = resolve(va.Value(), vb.Value(), fx.sampler);
    const auto ba = resolve(vb.Value(), va.Value(), fx.sampler);
    const auto other = resolve(va.Value(), vb.Value(), sampler.Value());
    NOVA_CHECK(ctx, ab && ba && other && ab.Value() == original && ba.Value() != original &&
                    other.Value() != original && other.Value() != ba.Value());
    NOVA_CHECK(ctx, resolve(vb.Value(), vb.Value(), fx.sampler).Code() == ErrorCode::OutOfCapacity);
    NOVA_CHECK(ctx, frames.EndFrame({}).IsOk());
    NOVA_CHECK(ctx, frames.BeginFrame(1u, 2u).IsOk());
    NOVA_CHECK(ctx, frames.RegisterView(a, va.Value(), 2u).IsOk());
    NOVA_CHECK(ctx, frames.RegisterView(b, vb.Value(), 1u).IsOk());
    NOVA_CHECK(ctx, frames.Stats().evictions == 3u && device.GetBindGroupEntries(original).IsErr());
    const auto updated = resolve(va.Value(), vb.Value(), fx.sampler);
    const auto retained = resolve(vb.Value(), vb.Value(), fx.sampler);
    NOVA_CHECK(ctx, updated && retained && updated.Value() != original);
    NOVA_CHECK(ctx, frames.EndFrame({}).IsOk());
    NOVA_CHECK(ctx, frames.InvalidateView(va.Value()).IsOk() && frames.Stats().cachedGroups == 1u);
    NOVA_CHECK(ctx, retained && device.GetBindGroupEntries(retained.Value()).IsOk());
    NOVA_CHECK(ctx, device.DestroyTextureView(va.Value()).IsOk());
    NOVA_CHECK(ctx, device.DestroyTexture(a).IsOk());

    rhi::BufferDesc bufferDesc{};
    bufferDesc.size = 1024;
    bufferDesc.usage = rhi::BufferUsage::Uniform | rhi::BufferUsage::CopyDst;
    const auto buffer = device.CreateBuffer(bufferDesc);
    const rhi::BindingLayoutEntry uniform{0, rhi::BindingType::UniformBuffer, rhi::ShaderStage::Vertex};
    const auto uboLayout = device.CreateBindGroupLayout({{}, 0, {&uniform, 1u}});
    NOVA_CHECK(ctx, buffer && uboLayout);
    if (!buffer || !uboLayout) {
        return;
    }
    NOVA_CHECK(ctx, frames.BeginFrame(1u, 2u).IsOk());
    auto ubo = [&frames, &buffer, &uboLayout](uint64_t offset, uint64_t size) {
        const rhi::BindGroupEntry entry{0, Resource::FromBuffer(buffer.Value(), offset, size)};
        return frames.ResolveGroup({{}, uboLayout.Value(), {&entry, 1}});
    };
    const auto x = ubo(0u, 64u);
    const auto y = ubo(256u, 64u);
    const auto z = ubo(256u, 32u);
    NOVA_CHECK(ctx, x && y && z && x.Value() != y.Value() && y.Value() != z.Value() && x.Value() != z.Value());
    NOVA_CHECK(ctx, retained && device.GetBindGroupEntries(retained.Value()).IsErr());
    NOVA_CHECK(ctx, frames.EndFrame({}).IsOk());
    NOVA_CHECK(ctx, frames.InvalidateAll().IsOk() && device.LiveBindGroupCount() == 0u);
    NOVA_CHECK(ctx, device.DestroyBuffer(buffer.Value()).IsOk());
    NOVA_CHECK(ctx, frames.BeginFrame(1u, 1u).IsOk());
    NOVA_CHECK(ctx, frames.RegisterView(b, vb.Value(), 2u).IsOk());
    const auto last = resolve(vb.Value(), vb.Value(), fx.sampler);
    NOVA_CHECK(ctx, last.IsOk());
    if (last) {
        oldGroup = last.Value();
    }
    NOVA_CHECK(ctx, frames.EndFrame({}).IsOk());
    const auto stats = frames.Stats();
    NOVA_CHECK(ctx, stats.cacheLimit == 3u && stats.cachedGroups == 1u && stats.hits == 4u &&
                    stats.creates == 9u && stats.evictions == 8u);
    printf("BATCH_FRAMES limit=%u live=%u hits=%llu creates=%llu evictions=%llu resident_bytes=%llu busy=%llu\n",
           static_cast<unsigned>(stats.cacheLimit), static_cast<unsigned>(stats.cachedGroups),
           static_cast<unsigned long long>(stats.hits), static_cast<unsigned long long>(stats.creates),
           static_cast<unsigned long long>(stats.evictions), static_cast<unsigned long long>(stats.residentBytes),
           static_cast<unsigned long long>(stats.busyFrames));
    device.SimulateDeviceLost();
    NOVA_CHECK(ctx, frames.BeginFrame(1u, 1u).Code() == ErrorCode::DeviceLost);
}

void TestBatchFrames(TestContext& ctx) {
    TestAllocator alloc;
    {
        NullRendererFixture first;
        NullRendererFixture second;
        BatchFrames2D frames;
        rhi::BindGroupHandle oldGroup{};
        NOVA_CHECK(ctx, first.Create(alloc.Context(), 4096u, 4096u, 4096u, true));
        NOVA_CHECK(ctx, second.Create(alloc.Context(), 4096u, 4096u, 4096u, true));
        if (first.device && second.device) {
            CheckBatchFrameDevice(ctx, alloc, frames, first, oldGroup);
            NOVA_CHECK(ctx, frames.Shutdown().IsOk() && oldGroup.IsValid());
            CheckBatchFrameDevice(ctx, alloc, frames, second, oldGroup);
            NOVA_CHECK(ctx, frames.Shutdown().IsOk() && second.device->LiveBindGroupCount() == 0u);
        }
    }
    NOVA_CHECK(ctx, alloc.ActiveBlocks() == 0u);
}

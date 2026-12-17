// BATCH-01. Expected sequences are the paint/creation IDs carried by the
// actual upload stream, independent of the sort implementation.
void CheckOrderCases(TestContext& ctx, Graphics2D& g, Batcher2D& batcher, TestAllocator& alloc) {
    const auto emit = [&ctx, &g](DrawItem2D item, uint32_t id, uint32_t color = 0xffffffffu) {
        Instance2D payload{};
        payload.x = static_cast<float>(id);
        payload.zDepth = item.zDepth;
        payload.colorRGBA = color;
        item.stableOrder = id;
        NOVA_CHECK(ctx, g.AppendRawItem(item, payload).IsOk());
    };
    const auto expect = [&ctx, &g, &batcher](const BatcherConfig& cfg, const auto& ids) {
        NOVA_CHECK(ctx, batcher.Compile(g, cfg).IsOk());
        constexpr size_t count = sizeof(ids) / sizeof(ids[0]);
        NOVA_CHECK(ctx, batcher.UploadInstances().Size() == count && batcher.SortedIndices().Size() == count);
        if (batcher.UploadInstances().Size() != count || batcher.SortedIndices().Size() != count) {
            return;
        }
        for (size_t i = 0u; i < count; ++i) {
            NOVA_CHECK(ctx, g.Items()[batcher.SortedIndices()[i]].stableOrder == ids[i]);
            NOVA_CHECK(ctx, batcher.UploadInstances()[i].x == static_cast<float>(ids[i]));
        }
    };
    DrawItem2D item{};
    item.batchKey.viewportId = 1u;
    item.batchKey.canvasId = 1u;
    item.sourceTexture = rhi::MakeHandle<rhi::TextureTag>(1u, 1u, 1u);
    const uint32_t pair[] = {1u, 2u};
    const uint32_t triple[] = {1u, 2u, 3u};
    const BatcherConfig world{};

    // Same viewport, discontiguous declarations of one group, interspersed
    // with another viewport. Incompatible declarations invalidate the group.
    g.BeginFrame();
    emit(item, 1u);
    item.batchKey.viewportId = 2u;
    emit(item, 2u);
    item.batchKey.viewportId = 1u;
    item.groupMode = DrawGroupMode::TransparentDepthBackToFront;
    emit(item, 3u);
    NOVA_CHECK(ctx, batcher.Compile(g, world).Code() == ErrorCode::InvalidArgument);
    g.BeginFrame();
    item.zDepth = 0.5f;
    emit(item, 2u);
    emit(item, 1u);
    expect(world, pair);

    BatcherConfig depth{};
    depth.hasDepthAttachment = true;
    item.groupMode = DrawGroupMode::ExplicitDepthOpaqueFrontToBack;
    item.isOpaque = true;
    g.BeginFrame();
    emit(item, 1u);
    NOVA_CHECK(ctx, batcher.Compile(g, depth).Code() == ErrorCode::InvalidArgument); // Alpha blend
    item.batchKey.blendMode = static_cast<uint8_t>(BlendMode2D::Opaque);
    g.BeginFrame();
    emit(item, 1u, 0x7fffffffu);
    NOVA_CHECK(ctx, batcher.Compile(g, depth).Code() == ErrorCode::InvalidArgument);
    g.BeginFrame();
    emit(item, 1u);
    item.zDepth = 0.125f;
    emit(item, 3u);
    emit(item, 2u);
    NOVA_CHECK(ctx, batcher.Compile(g, world).Code() == ErrorCode::InvalidArgument);
    const uint32_t nearFirst[] = {2u, 3u, 1u};
    expect(depth, nearFirst);

    // This pass uses UI paint order even with opposing world keys and depth.
    BatcherConfig ui{};
    ui.screenCanvasUI = true;
    g.BeginFrame();
    item.sortingLayer = -2;
    emit(item, 2u);
    item.sortingLayer = 2;
    item.zIndex = 1;
    item.zDepth = 0.875f;
    emit(item, 1u);
    expect(ui, pair);
    NOVA_CHECK(ctx, batcher.Batches().Size() == 1u);

    g.BeginFrame();
    item = DrawItem2D{};
    item.groupMode = DrawGroupMode::LocalYSort;
    item.groupOrder = 2u;
    item.sortY = -100.0f;
    emit(item, 1u);
    item.groupOrder = 1u;
    item.sortY = 10.0f;
    emit(item, 2u);
    item.sortY = 5.0f;
    emit(item, 4u);
    emit(item, 3u);
    const uint32_t localY[] = {3u, 4u, 2u, 1u};
    expect(world, localY);
    NOVA_CHECK(ctx, batcher.Batches().Size() == 2u);

    g.BeginFrame();
    item = DrawItem2D{};
    item.batchKey.viewportId = 2u;
    emit(item, 1u);
    item.batchKey.viewportId = 1u;
    item.canvasCreateOrder = 2u;
    emit(item, 2u);
    item.canvasCreateOrder = 1u;
    emit(item, 3u);
    const uint32_t byCanvas[] = {3u, 2u, 1u};
    expect(world, byCanvas);
    NOVA_CHECK(ctx, batcher.Batches().Size() == 3u);

    // Identical outer states on either side of an incompatible draw may
    // never coalesce. Count both transitions, including restoration.
    for (uint32_t pass = 0; pass < 2u; ++pass) {
        g.BeginFrame();
        emit(item, 1u);
        DrawItem2D middle = item;
        if (pass == 0u) {
            NOVA_CHECK(ctx, g.PushClipRect({5, 5, 32u, 32u}).IsOk());
            middle.batchKey.clipStateId = g.CurrentClipStateId();
            NOVA_CHECK(ctx, g.PopClipRect().IsOk());
        } else {
            middle.batchKey.blendMode = static_cast<uint8_t>(BlendMode2D::Additive);
        }
        emit(middle, 2u);
        emit(item, 3u);
        expect(world, triple);
        NOVA_CHECK(ctx, batcher.Batches().Size() == 3u);
        NOVA_CHECK(ctx, batcher.Stats().BreakCount(pass == 0u ? BatchBreakReason::Clip : BatchBreakReason::Blend) == 2u);
    }

    // Fail only the second allocation of the merge pair, then retry the
    // same input without reinitializing the batcher.
    g.BeginFrame();
    for (uint32_t id = 33u; id > 0u; --id) {
        emit(item, id);
    }
    alloc.FailOnAttempt(alloc.Attempts() + 2u);
    NOVA_CHECK(ctx, batcher.Compile(g, world).Code() == ErrorCode::OutOfMemory);
    alloc.AllowAll();
    NOVA_CHECK(ctx, batcher.Compile(g, world).IsOk());
    NOVA_CHECK(ctx, batcher.UploadInstances().Size() == 33u && batcher.UploadInstances()[0].x == 1.0f &&
                        batcher.UploadInstances()[32].x == 33.0f);
}

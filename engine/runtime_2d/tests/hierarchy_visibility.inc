// Test 20 and the WebGL2 readback probe use the same real SceneWorld hierarchy.
struct HierarchyVisibilitySim final : IGameSimulation {
    Result<void> OnReset(WorldSnapshotData& state, uint32_t levelId, StringView) noexcept override {
        state.levelId = levelId;
        memcpy(state.sceneName, "hierarchy", sizeof("hierarchy"));
        state.cameraX = 320.0f;
        state.cameraY = 192.0f;
        state.cameraZoom = 1.0f;
        state.actorCount = 3u;
        for (uint32_t i = 0u; i < state.actorCount; ++i) {
            ActorState2D& actor = state.actors[i];
            actor = ActorState2D{};
            actor.active = true;
            actor.uuidHigh = 10u;
            actor.uuidLow = i + 1u;
            if (i != 0u) {
                actor.parentUuidHigh = 10u;
                actor.parentUuidLow = 1u;
                actor.y = 32.0f;
            }
        }
        state.actors[0].x = 960.0f;
        state.actors[0].y = 160.0f;
        state.actors[1].x = -700.0f;
        state.actors[2].x = 100.0f;
        return Result<void>::Success();
    }

    Result<void> OnFixedTick(WorldSnapshotData& state, const SimulationInput&, const ScriptTickOutput*) noexcept override {
        // Require a refreshed matrix even when both children kept their local transforms.
        state.actors[0].x = 1000.0f;
        return Result<void>::Success();
    }
};

ProjectConfig HierarchyVisibilityConfig(AllocatorContext alloc, IDevice& device, HierarchyVisibilitySim& sim) {
    ProjectConfig cfg{};
    cfg.allocator = alloc;
    cfg.device = &device;
    cfg.gameId = StringView("hierarchy_visibility");
    cfg.simulationMode = SimulationMode::CustomSimulation;
    cfg.simulationModeExplicit = true;
    cfg.simulation = &sim;
    cfg.enableUi = false;
    return cfg;
}

#if defined(R2D_HIERARCHY_WEBGL)
Result<void> CheckHierarchyPixels(AllocatorContext alloc, IDevice& device, IReadbackProvider& reader,
                                  Span<uint8_t> pixels) {
    HierarchyVisibilitySim sim;
    ProjectConfig cfg = HierarchyVisibilityConfig(alloc, device, sim);
    cfg.readbackProvider = &reader;
    Runtime2DApp app;
    constexpr uint8_t magenta[] = {255u, 0u, 255u, 255u, 255u, 0u, 255u, 255u,
                                  255u, 0u, 255u, 255u, 255u, 0u, 255u, 255u};
    auto step = app.Initialize(cfg);
    if (step.IsOk()) {
        step = app.LoadExternalSpriteTextureRGBA8(2u, 2u, Span<const uint8_t>(magenta, sizeof(magenta)));
    }
    if (step.IsOk()) {
        step = app.StepFixedTicks(1u);
    }
    if (step.IsOk()) {
        step = app.ReadbackRGBA8(pixels);
    }
    if (step.IsErr()) {
        return step;
    }
    // A 24px sprite centered at x=300 covers exactly [288, 312) on the center scanline.
    for (uint32_t x = 0u; x < cfg.width; ++x) {
        const uint8_t* p = pixels.Data() + (192u * cfg.width + x) * 4u;
        if ((memcmp(p, magenta, 4u) == 0) != (x >= 288u && x < 312u)) {
            return Error{ErrorCode::InvalidState, "hierarchy_pixels", "scanline mismatch", x};
        }
    }
    return Result<void>::Success();
}
#else
void TestHierarchyWorldVisibility() {
    const int before = gFailures;
    HeapAllocator heap;
    {
        auto device = MakeNullDevice(heap.Context());
        R2D_CHECK(device.IsOk());
        if (device.IsErr()) {
            return;
        }
        HierarchyVisibilitySim sim;
        Runtime2DApp app;
        R2D_CHECK(app.Initialize(HierarchyVisibilityConfig(heap.Context(), *device.Value(), sim)).IsOk());
        R2D_CHECK(app.StepFixedTicks(1u).IsOk());
        const Span<const ActorVisibilityResult> vis = app.LastVisualActorVisibility();
        R2D_CHECK(vis.Size() == 3u);
        if (vis.Size() == 3u) {
            R2D_CHECK(vis[0].active && !vis[0].visible);
            R2D_CHECK(vis[1].active && vis[1].visible);
            R2D_CHECK(vis[2].active && !vis[2].visible);
            const Rect2 inside = vis[1].worldBounds;
            const Rect2 outside = vis[2].worldBounds;
            R2D_CHECK(inside.position.x + inside.size.x * 0.5f == 300.0f);
            R2D_CHECK(inside.position.y + inside.size.y * 0.5f == 192.0f);
            R2D_CHECK(outside.position.x + outside.size.x * 0.5f == 1100.0f);
        }
        const ExtractedFrameSnapshotInfo frame = app.LastExtractedSnapshot();
        R2D_CHECK(frame.valid && frame.extractedSpriteCount == 1u);
        const RenderFrameStats stats = app.Snapshot().lastRenderStats;
        R2D_CHECK(stats.jobVisibleSprites == 1u && stats.jobCulledSprites == 2u);
        device.Value()->CompleteSubmissionsUpTo(device.Value()->LastSubmittedToken().value);
        app.Shutdown();
    }
    R2D_CHECK(heap.ActiveCount() == 0u && heap.InvalidDeallocationCount() == 0u);
    if (before == gFailures) {
        printf("  PASS hierarchy_world_visibility parent=1000 childLocal=-700 childWorld=300 culledChildWorld=1100\n");
    }
}
#endif

// Keep the sprite stationary so only the camera can change the projected scanline.
struct ProjectionSimulation final : IGameSimulation {
    uint32_t ticks = 0u;

    Result<void> OnReset(WorldSnapshotData& state, uint32_t level, StringView) noexcept override {
        ticks = 0u;
        state.levelId = level;
        memcpy(state.sceneName, "projection", sizeof("projection"));
        state.cameraX = 320.0f;
        state.cameraY = 192.0f;
        state.cameraZoom = 1.0f;
        state.actorCount = 1u;
        ActorState2D& actor = state.actors[0];
        actor = ActorState2D{};
        actor.active = true;
        actor.uuidHigh = 10u;
        actor.uuidLow = 1u;
        actor.x = 380.0f;
        actor.y = 192.0f;
        return Result<void>::Success();
    }

    Result<void> OnFixedTick(WorldSnapshotData& state, const SimulationInput&, const ScriptTickOutput*) noexcept override {
        state.cameraZoom = 2.0f;
        if (++ticks >= 2u) {
            state.cameraX = 380.0f;
            state.cameraY = 172.0f;
            state.cameraRotation = 1.57079632679f;
        }
        if (ticks >= 3u) {
            // Pan past the sprite for every frame slot. Then move just the sprite
            // back into view. The clear-only passes must not consume the update.
            state.cameraX += 2048.0f;
            if (ticks >= 3u + Renderer2D::kFrameSlots) {
                state.actors[0].x = state.cameraX;
            }
        }
        return Result<void>::Success();
    }
};

Result<void> CheckCameraProjection(AllocatorContext alloc, IDevice& device,
                                   IReadbackProvider* reader, Span<uint8_t> pixels) {
    ProjectionSimulation sim;
    ProjectConfig cfg{};
    cfg.allocator = alloc;
    cfg.device = &device;
    cfg.gameId = StringView("camera_projection");
    cfg.simulationMode = SimulationMode::CustomSimulation;
    cfg.simulationModeExplicit = true;
    cfg.simulation = &sim;
    cfg.enableUi = false;
    cfg.readbackProvider = reader;
    cfg.width = 640u;
    cfg.height = 384u;
    cfg.dpr = 2.0f;
    Runtime2DApp app;
    constexpr uint8_t magenta[] = {255u, 0u, 255u, 255u, 255u, 0u, 255u, 255u,
                                  255u, 0u, 255u, 255u, 255u, 0u, 255u, 255u};
    auto step = app.Initialize(cfg);
    if (step.IsOk()) {
        step = app.LoadExternalSpriteTextureRGBA8(2u, 2u, {magenta, sizeof(magenta)});
    }
    constexpr uint32_t reentry = 2u + Renderer2D::kFrameSlots;
    for (uint32_t i = 0u; i <= reentry && step.IsOk(); ++i) {
        // Halfway from zoom 1 to 2, then a committed quarter turn around (380,172).
        step = i == 0u ? app.AdvanceFrame(1.5 / 60.0) : app.StepFixedTicks(1u);
        if (step.IsErr()) {
            return step;
        }
        const uint32_t center = i == 0u ? 410u : 360u;
        const uint32_t radius = i == 0u ? 18u : 24u;
        const auto world = app.ScreenToWorld({static_cast<float>(center), 192.0f},
                                              camera::CameraSample::InterpolatedVisual);
        const float worldX = i < 2u ? 380.0f : 2428.0f;
        if (world.IsErr() || fabsf(world.Value().x - worldX) > 0.01f || fabsf(world.Value().y - 192.0f) > 0.01f) {
            return Error{ErrorCode::InvalidState, "camera_projection", "inverse projection mismatch", i};
        }
        if (reader == nullptr) {
            // The NullDevice used by the CPU test has no asynchronous completion
            // source. The WebGL2 test instead completes by reading the actual frame.
            step = device.WaitIdle();
        } else {
            step = app.ReadbackRGBA8(pixels);
            if (step.IsErr()) {
                return step;
            }
            for (uint32_t x = 0u; x < cfg.width; ++x) {
                const uint8_t* p = pixels.Data() + (192u * cfg.width + x) * 4u;
                const bool visible = i < 2u || i == reentry;
                if ((memcmp(p, magenta, 4u) == 0) != (visible && x >= center - radius && x < center + radius)) {
                    return Error{ErrorCode::InvalidState, "camera_projection", "scanline mismatch", x};
                }
            }
        }
    }
    return step;
}

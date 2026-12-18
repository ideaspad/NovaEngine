void TestPausedScriptUi() noexcept {
#if defined(NOVA_RUNTIME2D_HAS_UI) && NOVA_RUNTIME2D_HAS_UI && defined(NOVA_RUNTIME2D_HAS_DASCRIPT) && NOVA_RUNTIME2D_HAS_DASCRIPT
    printf("[G16] Explicit paused UI dispatch does not advance simulation.\n");
    HeapAllocator heap;
    {
        const AllocatorContext alloc = heap.Context();
        auto device = MakeNullDevice(alloc);
        R2D_CHECK(device.IsOk());
        NullDevice& dev = *device.Value();
        DasScriptHost2D host;
        R2D_CHECK(host.Initialize(alloc).IsOk());
        Runtime2DApp app;
        ProjectConfig cfg{};
        cfg.allocator = alloc;
        cfg.device = &dev;
        cfg.gameId = StringView("paused_menu_test");
        cfg.driverPolicy = DriverSelectionPolicy::ExplicitRequired;
        cfg.simulationMode = SimulationMode::ScriptDriven;
        cfg.simulationModeExplicit = true;
        cfg.scriptHost = &host;
        cfg.dasScriptName = StringView("paused_menu.das");
        cfg.dasScriptSource = StringView(R"das(options gen2
require nova_runtime2d
[export]
def on_step(var world : Runtime2DWorldCtx) {
    if (!world_is_paused(world) && ui_action_event_count(world) > 0u) {
        // Any stale event after explicit resume would immediately pause the app again.
        request_set_paused(world, true)
    } elif (world_is_paused(world) && ui_action_event_count(world) > 0u) {
        let act = ui_action_event_name(world, 0u)
        if (act == "paused_ui_fault") {
            let value = next_random_u32(world)
            request_set_paused(world, value > 0u)
        } elif (act == "paused_ui_atomic") {
            stage_ui_close_window(world, "actions")
            stage_ui_close_window(world, "not_present")
        } elif (act == "paused_ui_reset") {
            request_restart(world)
        } else {
            request_set_paused(world, false)
        }
    }
}
)das");
        cfg.rmlOverrideUtf8 = StringView(R"rml(<rml><head><title>Pause</title><style>
body { width:640px; height:360px; margin:0px; }
button { position:absolute; top:10px; width:80px; height:50px; }
</style></head><body data-model="menu">
<button id="a" style="left:10px" data-event-click="normal(1)">A</button>
<button id="b" style="left:110px" data-event-click="paused_ui_fault(1)">B</button>
<button id="c" style="left:210px" data-event-click="paused_ui_continue(1)">C</button>
<button id="d" style="left:310px" data-event-click="paused_ui_reset(1)">D</button>
<button id="e" style="left:410px" data-event-click="paused_ui_atomic(1)">E</button>
</body></rml>)rml");
        const Result<void> initialized = app.Initialize(cfg);
        R2D_CHECK(initialized.IsOk());
        if (!initialized) {
            printf("Pause fixture init failed: %s\n", host.LastDiagnostic().Data());
            return;
        }
        auto frame = [&]() {
            dev.CompleteSubmissionsUpTo(dev.LastSubmittedToken().value);
            return app.AdvanceFrame(1.0 / 60.0);
        };
        uint64_t timeUs = 10000u;
        auto click = [&](float x, float y = 32.0f) {
            R2D_CHECK(app.FeedPointerMove(x, y, 1u, ++timeUs).IsOk());
            R2D_CHECK(app.FeedPointerButton(MouseLeft, true, x, y, 1u, ++timeUs).IsOk());
            R2D_CHECK(app.FeedPointerButton(MouseLeft, false, x, y, 1u, ++timeUs).IsOk());
        };
        R2D_CHECK(frame().IsOk());
        app.SetPaused(true);
        const uint64_t tick = app.Snapshot().simTick;
        const uint64_t hash = app.Snapshot().worldStateHash;
        R2D_CHECK(frame().IsOk() && app.IsPaused());
        click(40.0f);
        R2D_CHECK(frame().IsOk() && app.IsPaused());
        click(140.0f);
        R2D_CHECK(frame().Code() == ErrorCode::InvalidState && app.IsPaused());
        R2D_CHECK(frame().IsOk() && app.Snapshot().simTick == tick);
        R2D_CHECK(app.Snapshot().worldStateHash == hash);
        click(240.0f);
        R2D_CHECK(app.OnFocusLost(++timeUs).IsOk());
        R2D_CHECK(frame().IsOk() && app.IsPaused());
        R2D_CHECK(app.OnFocusGained(++timeUs).IsOk());
        R2D_CHECK(frame().IsOk() && app.IsPaused());
        click(240.0f);
        R2D_CHECK(frame().IsOk() && !app.IsPaused() && app.Snapshot().simTick == tick);
        // Resume resets the wall clock baseline and never catches up elapsed paused time.
        R2D_CHECK(frame().IsOk() && app.Snapshot().simTick == tick);
        R2D_CHECK(frame().IsOk() && app.Snapshot().simTick > tick);
        app.SetPaused(true);
        click(340.0f);
        R2D_CHECK(frame().IsOk() && !app.IsPaused() && app.Snapshot().simTick == 0u);
        // Use distinct element ids so same-step deduplication cannot hide a full 64-event queue.
        String menu(alloc);
        R2D_CHECK(menu.TryAssign(StringView(
            R"rml(<rml><head><title>Actions</title><style>
button { position:absolute; width:48px; height:24px; }
</style></head><body data-model="menu">
<button id="atomic" style="left:410px;top:20px" data-event-click="paused_ui_atomic(1)">X</button>)rml")));
        for (uint32_t i = 0; i < 64u; ++i) {
            char button[160]{};
            snprintf(button, sizeof(button),
                     R"rml(<button id="p%u" style="left:%upx;top:%upx" data-event-click="paused_ui_continue(1)">X</button>)rml",
                     i, 10u + 70u * (i % 8u), 80u + 32u * (i / 8u));
            R2D_CHECK(menu.TryAppend(StringView(button)));
        }
        R2D_CHECK(menu.TryAppend(StringView("</body></rml>")));
        R2D_CHECK(app.PushUiWindow(StringView("actions"), menu.View(), UiLayerMode::Modal).IsOk());
        app.SetPaused(true);
        R2D_CHECK(frame().IsOk());
        const uint32_t depth = app.UiWindowStackDepth();
        click(430.0f);
        R2D_CHECK(frame().Code() == ErrorCode::InvalidState && app.IsPaused());
        R2D_CHECK(app.UiWindowStackDepth() == depth && app.TopUiWindowId() == StringView("actions"));
        auto fillQueue = [&](uint32_t count) {
            for (uint32_t i = 0; i < count; ++i) {
                click(24.0f + 70.0f * static_cast<float>(i % 8u), 90.0f + 32.0f * static_cast<float>(i / 8u));
            }
        };
        fillQueue(33u);
        app.SetPaused(false);
        R2D_CHECK(frame().IsOk() && !app.IsPaused());
        R2D_CHECK(frame().IsOk() && !app.IsPaused());
        app.SetPaused(true);
        fillQueue(64u);
        R2D_CHECK(frame().Code() == ErrorCode::OutOfCapacity && app.IsPaused());
        R2D_CHECK(frame().IsOk() && app.IsPaused());
        fillQueue(1u);
        R2D_CHECK(frame().IsOk() && !app.IsPaused());
        dev.CompleteSubmissionsUpTo(dev.LastSubmittedToken().value);
        app.Shutdown();
        host.Shutdown();
    }
    R2D_CHECK(heap.ActiveCount() == 0u && heap.InvalidDeallocationCount() == 0u);
#endif
}

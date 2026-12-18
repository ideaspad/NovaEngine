void TestInterpreterTransientHeaps() noexcept {
#if defined(NOVA_RUNTIME2D_HAS_DASCRIPT) && NOVA_RUNTIME2D_HAS_DASCRIPT
    HeapAllocator heap;
    {
        const AllocatorContext alloc = heap.Context();
        auto device = MakeNullDevice(alloc);
        R2D_CHECK(device.IsOk());
        if (device.IsErr()) return;
        DasScriptHost2D host;
        R2D_CHECK(host.Initialize(alloc).IsOk());
        Runtime2DApp app;
        ProjectConfig cfg{};
        cfg.allocator = alloc;
        cfg.device = device.Value().Get();
        cfg.gameId = "interpreter_transients";
        cfg.enableUi = false;
        cfg.initialLocale = "en-US";
        cfg.driverPolicy = DriverSelectionPolicy::ExplicitRequired;
        cfg.simulationMode = SimulationMode::ScriptDriven;
        cfg.simulationModeExplicit = true;
        cfg.scriptHost = &host;
        cfg.dasScriptName = "transients.das";
        // Each lookup returns a new script-owned string. The combined calls
        // exceed the 512 KiB limit, but no individual invocation approaches it.
        cfg.dasScriptSource = R"das(options gen2
require nova_runtime2d
def check_tag(var world : Runtime2DWorldCtx) {
    for (_i in range(128)) {
        if (active_locale_tag(world) != "en-US") {
            panic("bad transient string")
        }
    }
}
[export]
def on_reset(var world : Runtime2DWorldCtx) {
    check_tag(world)
}
[export]
def on_step(var world : Runtime2DWorldCtx) {
    check_tag(world)
}
)das";
        R2D_CHECK(app.Initialize(cfg).IsOk());
        uint32_t completed = 0u;
        for (; completed < 1200u && app.IsInitialized(); ++completed) {
            device.Value()->CompleteSubmissionsUpTo(device.Value()->LastSubmittedToken().value);
            if (app.Restart().IsErr() || app.StepFixedTicks(1u).IsErr()) break;
        }
        printf("  interpreter transient reset + step rounds=%u\n", completed);
        R2D_CHECK(completed == 1200u);
        app.Shutdown();
        host.Shutdown();
    }
    R2D_CHECK(heap.ActiveCount() == 0u && heap.ActiveBytes() == 0u);
#endif
}

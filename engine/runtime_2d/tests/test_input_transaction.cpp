#include <stdio.h>
#include <string.h>

#include "backends/null/null_device.hpp"
#include "memory/allocator.hpp"
#include "runtime_app.hpp"
#include "host.hpp"
#include "script_world_api.hpp"
#include "arena_simulation.hpp"

namespace {
using namespace nova;
using namespace nova::runtime2d;

#define CHECK(expr) \
    do { \
        if (!(expr)) { \
            printf("FAIL line %d: %s\n", __LINE__, #expr); \
            return false; \
        } \
    } while (0)


bool ChordIsolation(HeapAllocator& heap) noexcept {
    using namespace nova::input;
    rhi::DeviceDesc desc{};
    desc.backend = rhi::BackendType::Null;
    desc.uploadRingBytes = 4u * 1024u * 1024u;
    auto device = rhi::NullDevice::Create(heap.Context(), desc);
    CHECK(device);
    auto& dev = *device.Value();
    Runtime2DApp app;
    ProjectConfig cfg{};
    cfg.allocator = heap.Context();
    cfg.device = &dev;
    cfg.gameId = "input_chord";
    cfg.buildId = "c14-chord";
    cfg.sessionId = 2001u;
    test::UseArena(cfg);
    cfg.enableUi = true;
    const ActionDef actions[] = {{kActionJump}};
    InputBinding bindings[] = {{1u, kActionJump, DeviceKind::Keyboard, KeyS}};
    bindings[0].requiredModifiers = kModCtrl;
    cfg.customActions = {actions, 1u};
    cfg.customBindings = {bindings, 1u};
    cfg.inputMappingPolicy = RuntimeInputMappingPolicy::ExplicitRequired;
    const auto tick = [&]() {
        const auto result = app.StepFixedTicks(1u);
        dev.CompleteAllSubmissions();
        return result.IsOk();
    };
    uint32_t us = 0u;
    const auto key = [&](uint32_t code, bool down, bool ctrl) {
        return app.FeedKeyWithModifiersHiLo(code, down, false, ctrl ? kModCtrl : 0u, 1u, ++us).IsOk();
    };
    constexpr auto left = ControlCode(PhysicalKey::ControlLeft);
    constexpr auto right = ControlCode(PhysicalKey::ControlRight);
    enum class Barrier { Window, World, Pause };
    constexpr Barrier barriers[] = {Barrier::Window, Barrier::World, Barrier::Pause};
    for (const auto barrier : barriers) {
        for (int before = 0; before < 2; ++before) {
            ++cfg.sessionId;
            CHECK(app.Initialize(cfg) && tick());
            if (before) CHECK(key(left, true, true) && tick());
            if (barrier == Barrier::Pause) {
                app.SetPaused(true);
            } else {
                CHECK(app.PushUiWindow("dialog", "<rml><head><title>M</title></head><body>M</body></rml>",
                                       UiLayerMode::Modal) && tick());
            }
            if (!before) CHECK(key(left, true, true));
            if (barrier == Barrier::World) CHECK(app.LoadLevel(2u, "stage_02"));
            if (barrier == Barrier::Pause) app.SetPaused(false);
            else CHECK(app.PopUiWindow());
            CHECK(tick());
            const auto base = app.ExportWorldSnapshot();
            CHECK(key(KeyS, true, true) && tick());
            CHECK(!app.Input()->LastFrame()->Find(kActionJump)->justPressed);
            CHECK(app.ExportWorldSnapshot().jumpCount == base.jumpCount);
            CHECK(app.ExportWorldSnapshot().actors[0].y == base.actors[0].y);
            const auto frame = app.LastExtractedSnapshot();
            CHECK(frame.valid && frame.worldKey == app.ActiveWorldKey() && frame.simTick == app.Snapshot().simTick);
            CHECK(frame.fixedVisibility.worldKey == frame.worldKey && frame.visualVisibility.worldKey == frame.worldKey);
            // The opposite side is fresh. Releasing it must not restore the stale left side.
            CHECK(key(KeyS, false, true) && key(right, true, true) && key(KeyS, true, true) && tick());
            CHECK(app.ExportWorldSnapshot().jumpCount == base.jumpCount + 1u);
            CHECK(key(right, false, true) && key(KeyS, false, true) && key(KeyS, true, true) && tick());
            CHECK(app.ExportWorldSnapshot().jumpCount == base.jumpCount + 1u);
            CHECK(key(KeyS, false, true) && key(left, false, false) && tick());
            CHECK(key(left, true, true) && key(KeyS, true, true) && tick());
            CHECK(app.ExportWorldSnapshot().jumpCount == base.jumpCount + 2u);
            app.Shutdown();
            CHECK(dev.WaitIdle() && dev.Stats().liveResources == 0u);
        }
    }
    // No resident HUD. Removing the only window must not lose an intercepted
    // key's ownership, including the primary key rather than the modifier.
    test::ArenaSimulation simulation;
    cfg = {};
    cfg.allocator = heap.Context();
    cfg.device = &dev;
    cfg.gameId = "input_chord";
    cfg.buildId = "c14-no-hud";
    cfg.sessionId = 3001u;
    cfg.enableUi = true;
    cfg.driverPolicy = DriverSelectionPolicy::ExplicitRequired;
    cfg.simulationMode = SimulationMode::CustomSimulation;
    cfg.simulationModeExplicit = true;
    cfg.simulation = &simulation;
    cfg.customActions = {actions, 1u};
    cfg.customBindings = {bindings, 1u};
    cfg.inputMappingPolicy = RuntimeInputMappingPolicy::ExplicitRequired;
    enum class Exit { Close, Restart, Blur, Hidden, Device };
    constexpr Exit exits[] = {Exit::Close, Exit::Restart, Exit::Blur, Exit::Hidden, Exit::Device};
    for (const auto reason : exits) {
        auto replacement = rhi::NullDevice::Create(heap.Context(), desc);
        CHECK(replacement);
        const auto advance = [&]() {
            const auto result = tick();
            replacement.Value()->CompleteAllSubmissions();
            return result;
        };
        const uint32_t keys[] = {left, KeyS};
        for (const auto held : keys) {
            ++cfg.sessionId;
            CHECK(app.Initialize(cfg) && advance());
            CHECK(app.PushUiWindow("dialog", "<rml><head><title>M</title></head><body>M</body></rml>",
                                   UiLayerMode::Modal) && advance());
            CHECK(key(held, true, held == left) && advance());
            if (reason == Exit::Restart) CHECK(app.Restart());
            CHECK(app.PopUiWindow() && advance());
            if (reason == Exit::Hidden || reason == Exit::Blur) {
                CHECK(app.OnFocusLost());
                if (reason == Exit::Hidden) CHECK(app.SetSuspendReason(HostSuspendReason::Hidden, true));
                CHECK(app.OnFocusGained());
                if (reason == Exit::Hidden) {
                    CHECK(app.IsHostBlocked() && key(held, false, false));
                    CHECK(app.SetSuspendReason(HostSuspendReason::Hidden, false));
                }
            } else if (reason == Exit::Device) {
                app.OnDeviceLost();
                CHECK(app.FeedKey(held, false).Code() == ErrorCode::DeviceLost);
                CHECK(app.RebindDevice(replacement.Value().Get()));
                CHECK(app.IsHostBlocked() && app.RenderFrame() && !app.IsHostBlocked());
                replacement.Value()->CompleteAllSubmissions();
            }
            const bool stale = reason == Exit::Close || reason == Exit::Restart;
            if (!stale || held != left) CHECK(key(left, true, true));
            CHECK(key(KeyS, true, true) && advance());
            const auto jumps = app.ExportWorldSnapshot().jumpCount;
            CHECK(jumps == (stale ? 0u : 1u));
            CHECK(key(KeyS, false, true) && key(left, false, false) && advance());
            CHECK(key(left, true, true) && key(KeyS, true, true) && advance());
            CHECK(app.ExportWorldSnapshot().jumpCount == jumps + 1u);
            app.Shutdown();
            CHECK(dev.WaitIdle() && dev.Stats().liveResources == 0u);
            CHECK(replacement.Value()->WaitIdle() && replacement.Value()->Stats().liveResources == 0u);
        }
    }
    return true;
}


bool ModalActions(HeapAllocator& heap) noexcept {
    using namespace nova::input;
    rhi::DeviceDesc desc{};
    desc.backend = rhi::BackendType::Null;
    desc.uploadRingBytes = 4u * 1024u * 1024u;
    auto device = rhi::NullDevice::Create(heap.Context(), desc);
    CHECK(device.IsOk());
    auto& dev = *device.Value();
    Runtime2DApp app;
    ProjectConfig cfg{};
    cfg.allocator = heap.Context();
    cfg.device = &dev;
    cfg.gameId = "input_modal";
    cfg.buildId = "c14-modal";
    cfg.sessionId = 1001u;
    test::UseArena(cfg);
    cfg.enableUi = true;
    static constexpr ActionDef actions[] = {
        {2u, ActionValueType::Button, AggregateMode::MaxMagnitude, 4u, 4u},
        {5u, ActionValueType::Button, AggregateMode::MaxMagnitude, 0u, 4u},
        {101u, ActionValueType::Button, AggregateMode::MaxMagnitude, 0u, 9u},
        {102u, ActionValueType::Button, AggregateMode::MaxMagnitude, 0u, 9u}};
    static constexpr InputBinding bindings[] = {
        {1u, 2u, DeviceKind::Keyboard, KeySpace}, {2u, 5u, DeviceKind::Keyboard, KeyEscape},
        {3u, 101u, DeviceKind::Keyboard, KeySpace}, {4u, 101u, DeviceKind::Keyboard, KeyEnter},
        {5u, 102u, DeviceKind::Keyboard, KeyEscape}};
    cfg.customActions = {actions, 4u};
    cfg.customBindings = {bindings, 5u};
    cfg.inputMappingPolicy = RuntimeInputMappingPolicy::ExplicitRequired;
    cfg.modalInputGroup = 8u;
    CHECK(app.Initialize(cfg).IsErr() && !app.IsInitialized());
    cfg.modalInputGroup = 9u;
    CHECK(app.Initialize(cfg));
    const auto tick = [&]() {
        const auto step = app.StepFixedTicks(1u);
        dev.CompleteAllSubmissions();
        return step.IsOk();
    };
    const auto state = [&](uint64_t id) { return *app.Input()->LastFrame()->Find(id); };
    const auto plain = [&]() {
        return app.PushUiWindow("dialog", "<rml><head><title>Modal</title></head><body>Dialog</body></rml>",
                                UiLayerMode::Modal);
    };
    CHECK(tick());
    {
        const auto* inp = app.Input();
        const auto world = app.ActiveWorldKey();
        const auto keyboard = inp->KeyboardDevice();
        CHECK(inp->LastFrame()->Scope().session == cfg.sessionId && inp->LastFrame()->Scope().world == world);
        auto old = app.TryExportWorldSnapshot();
        CHECK(old);
        old.Value().cameraZoom = 0.0f;
        CHECK(app.FeedKey(KeySpace, true));
        CHECK(app.ApplyWorldSnapshot(old.Value()).IsErr() && app.ActiveWorldKey() == world);
        CHECK(tick() && state(2).justPressed && inp->IsKeyCurrentlyHeld(KeySpace));
        CHECK(app.Restart() && app.ActiveWorldKey() != world);
        CHECK(inp->LastFrame()->Scope().world == app.ActiveWorldKey() && inp->KeyboardDevice() == keyboard);
        CHECK(!state(2).held && !state(2).buffered && !inp->IsKeyCurrentlyHeld(KeySpace));
        CHECK(app.FeedKey(KeySpace, true, true) && app.FeedKey(KeySpace, true) && tick());
        CHECK(!state(2).held && !state(2).justPressed && !inp->IsKeyCurrentlyHeld(KeySpace));
        CHECK(app.FeedKey(KeySpace, false) && app.FeedKey(KeySpace, true) && tick() && state(2).justPressed);
        CHECK(app.FeedKey(KeySpace, true, true) && tick() && state(2).held && !state(2).justPressed);
        CHECK(app.FeedKey(KeySpace, false, true) && tick());
        CHECK(state(2).justReleased && !state(2).held && !inp->IsKeyCurrentlyHeld(KeySpace));
        CHECK(app.FeedKey(KeySpace, true) && tick() && state(2).justPressed);
        CHECK(app.FeedKey(KeySpace, false) && tick());
        CHECK(app.FeedTouch(EventKind::Down, 250.0f, 210.0f, 29u) && app.FeedKey(KeySpace, true));
        CHECK(app.LoadLevel(2u, "stage_02") && tick());
        CHECK(!inp->ActiveTouchCount() && !inp->Router().CaptureCount() && !state(2).held);
        CHECK(app.FeedKey(KeySpace, false) && tick());
        const auto good = app.TryExportWorldSnapshot();
        CHECK(good && app.FeedKey(KeySpace, true) && app.ApplyWorldSnapshot(good.Value()) && tick());
        CHECK(!state(2).held && !state(2).buffered && !inp->IsKeyCurrentlyHeld(KeySpace));
        CHECK(app.FeedKey(KeySpace, false) && tick());
        app.SetPaused(true);
        CHECK(app.Restart() && app.IsManualPaused() && !app.CanAcceptGameplayInput());
        app.SetPaused(false);
        CHECK(app.CanAcceptGameplayInput() && tick());
    }

    CHECK(app.FeedKey(KeySpace, true) && tick());
    CHECK(state(2u).held && state(2u).justPressed && !state(101u).held);
    CHECK(app.Input()->IsKeyCurrentlyHeld(KeySpace));
    CHECK(plain() && app.HasActiveModalUiWindow() && tick());
    CHECK(!state(2u).held && !state(2u).buffered && !state(101u).held);
    CHECK(!app.Input()->IsKeyCurrentlyHeld(KeySpace));
    CHECK(app.FeedKey(KeySpace, true, true) && tick());
    CHECK(!state(101u).justPressed && !state(2u).held);
    CHECK(app.FeedKey(KeySpace, false) && tick());
    CHECK(app.FeedKey(KeySpace, true) && tick());
    CHECK(state(101u).held && state(101u).justPressed && !state(2u).held);
    CHECK(!app.Input()->IsKeyCurrentlyHeld(KeySpace));
    CHECK(app.PopUiWindow() && tick());
    CHECK(!app.HasActiveModalUiWindow());
    CHECK(!state(101u).held && !state(2u).held && !app.Input()->IsKeyCurrentlyHeld(KeySpace));
    CHECK(app.FeedKey(KeySpace, true, true) && tick());
    CHECK(!state(2u).justPressed && !app.Input()->IsKeyCurrentlyHeld(KeySpace));
    CHECK(app.FeedKey(KeySpace, false) && tick());
    CHECK(app.FeedKey(KeySpace, true) && app.FeedKey(KeySpace, false) && tick());
    CHECK(state(2u).justPressed && state(2u).justReleased && !state(101u).justPressed);
    CHECK(plain() && tick());
    CHECK(app.FeedKey(KeyEscape, true) && app.FeedKey(KeyEscape, false) && tick());
    CHECK(state(102u).justPressed && state(102u).justReleased && !state(5u).justPressed);
    CHECK(app.FeedKey(KeyEnter, true) && tick() && state(101u).held);
    CHECK(app.OnFocusLost() && app.OnFocusGained() && tick());
    CHECK(!state(101u).held && !state(101u).justPressed);
    CHECK(app.PopUiWindow() && tick());
    UiWindowRequest editor{};
    editor.mode = UiLayerMode::Modal;
    editor.rmlContent = StringView(
        "<rml><head><title>Editor</title></head><body style=\"font-family:NovaCJK;font-size:20px;\">"
        "<input type=\"text\" id=\"name\" style=\"width:200px;height:36px;\"/></body></rml>");
    editor.defaultFocusElementId = "name";
    editor.windowId = "editor";
    CHECK(plain() && tick());
    CHECK(app.FeedKey(KeySpace, true) && tick() && state(101u).held);
    CHECK(app.PushUiWindow(editor) && tick() && app.WantsTextInput());
    CHECK(!state(101u).held && !state(2u).held);
    CHECK(app.FeedKey(KeySpace, true, true) && tick() && !state(101u).held);
    CHECK(app.FeedKey(KeySpace, false) && tick());
    CHECK(app.FeedKey(KeySpace, true) && app.FeedKey(KeySpace, false) && tick());
    CHECK(!state(101u).justPressed && !state(2u).justPressed && !app.Input()->IsKeyCurrentlyHeld(KeySpace));
    CHECK(app.FeedTextInput("a") && tick());
    CHECK(app.PopUiWindow() && tick());
    CHECK(app.PopUiWindow() && tick());
    UiWindowRequest shortcut{};
    shortcut.mode = UiLayerMode::Modal;
    shortcut.rmlContent =
        "<rml><head><title>Keys</title></head><body data-model='hud'>"
        "<button id='listener' style='display:block;width:100px;height:28px;' "
        "data-event-keydown='ui_action(1)'>Key</button></body></rml>";
    shortcut.defaultFocusElementId = "listener";
    shortcut.windowId = "key_dialog";
    CHECK(app.PushUiWindow(shortcut) && tick() && !app.WantsTextInput());
    const auto count = app.ExportWorldSnapshot().actionCount;
    CHECK(app.FeedKey(KeyEscape, true) && app.FeedKey(KeyEscape, false) && tick());
    CHECK(app.ExportWorldSnapshot().actionCount == count + 1u);
    CHECK(!state(102u).justPressed && !state(5u).justPressed);
    CHECK(app.PopUiWindow() && tick());
    const auto snapshot = app.TryExportWorldSnapshot();
    CHECK(snapshot && app.ApplyWorldSnapshot(snapshot.Value()) && tick());
    CHECK(app.FeedKey(KeyEscape, true) && app.FeedKey(KeyEscape, false) && tick());
    CHECK(state(5u).justPressed && state(5u).justReleased && !state(102u).justPressed);
    CHECK(plain() && tick());
    CHECK(app.FeedKey(KeyEnter, true) && app.FeedKey(KeyEnter, false) && tick());
    CHECK(state(101u).justPressed && state(101u).justReleased);
    app.Shutdown();
    // A project without a modal action group retains the full barrier.
    cfg.modalInputGroup = 0u;
    cfg.customActions = {};
    cfg.customBindings = {};
    cfg.inputMappingPolicy = RuntimeInputMappingPolicy::LegacyDefaultFallback;
    ++cfg.sessionId;
    CHECK(app.Initialize(cfg) && tick());
    CHECK(app.FeedKey(KeySpace, true) && tick() && state(2u).held);
    CHECK(plain() && tick() && !state(2u).held && !app.Input()->IsKeyCurrentlyHeld(KeySpace));
    CHECK(app.FeedKey(KeySpace, false) && app.FeedKey(KeySpace, true) && tick());
    CHECK(!state(2u).justPressed && !app.Input()->IsKeyCurrentlyHeld(KeySpace));
    CHECK(app.PopUiWindow() && app.FeedKey(KeySpace, false) && tick());
    CHECK(app.FeedKey(KeySpace, true) && tick() && state(2u).justPressed);
    app.Shutdown();
    CHECK(dev.WaitIdle() && dev.Stats().liveResources == 0u);
    return true;
}


struct ModalScript final : IScriptHost2D {
    bool open = false;
    Result<void> LoadSource(StringView, StringView) noexcept override { return {}; }
    Result<void> TryReload(StringView, StringView) noexcept override { return {}; }
    Result<void> Step(const ScriptTickInput&, ScriptTickOutput&) noexcept override { return {}; }
    Result<void> ExportState(Span<ScriptFieldKV>, uint32_t& count) const noexcept override { count = 0u; return {}; }
    Result<void> ImportState(Span<const ScriptFieldKV>) noexcept override { return {}; }
    Result<void> Reset() noexcept override { return {}; }
    uint32_t CurrentVersion() const noexcept override { return 1u; }
    uint32_t BindingFailureCount() const noexcept override { return 0u; }
    uint64_t BoundTypeGuid() const noexcept override { return 0xc1402u; }
    bool SupportsWorldContext() const noexcept override { return true; }
    Result<void> ResetWorld(IScriptWorldContext&) noexcept override { return {}; }
    Result<void> StepWorld(IScriptWorldContext& world) noexcept override {
        if (!open) return {};
        ScriptUiWindowCommand command{};
        command.windowId = "script_modal";
        command.isInlineRml = true;
        command.layerMode = UiLayerMode::Modal;
        command.rmlAssetOrContent = "<rml><head><title>Dialog</title></head><body>Dialog</body></rml>";
        return world.StageUiWindowCommand(command);
    }
};

bool DeferredModal(HeapAllocator& heap) noexcept {
    using namespace nova::input;
    static constexpr ActionDef actions[] = {
        {2u, ActionValueType::Button, AggregateMode::MaxMagnitude, 4u, 1u},
        {7u, ActionValueType::Axis1D, AggregateMode::SumClamp, 0u, 1u},
        {8u, ActionValueType::Axis1D, AggregateMode::SumClamp, 0u, 1u},
        {101u, ActionValueType::Button, AggregateMode::MaxMagnitude, 0u, 2u}};
    static constexpr InputBinding bindings[] = {
        {1u, 2u, DeviceKind::Keyboard, KeySpace}, {2u, 7u, DeviceKind::Mouse, kMouseWheelY},
        {3u, 8u, DeviceKind::Gamepad, 8u}, {4u, 101u, DeviceKind::Keyboard, KeySpace}};
    rhi::DeviceDesc desc{};
    desc.backend = rhi::BackendType::Null;
    desc.uploadRingBytes = 4u * 1024u * 1024u;
    auto device = rhi::NullDevice::Create(heap.Context(), desc);
    CHECK(device);
    ModalScript host;
    Runtime2DApp app;
    ProjectConfig cfg{};
    cfg.allocator = heap.Context();
    cfg.device = device.Value().Get();
    cfg.gameId = "script_modal";
    cfg.buildId = "c14-modal";
    cfg.sessionId = 1002u;
    cfg.enableUi = true;
    cfg.driverPolicy = DriverSelectionPolicy::ExplicitRequired;
    cfg.simulationMode = SimulationMode::ScriptDriven;
    cfg.simulationModeExplicit = true;
    cfg.scriptHost = &host;
    cfg.inputMappingPolicy = RuntimeInputMappingPolicy::ExplicitRequired;
    cfg.customActions = {actions, 4u};
    cfg.customBindings = {bindings, 4u};
    cfg.modalInputGroup = 2u;
    CHECK(app.Initialize(cfg));
    const auto tick = [&]() {
        const auto step = app.StepFixedTicks(1u);
        device.Value()->CompleteAllSubmissions();
        return step.IsOk();
    };
    const auto state = [&](uint64_t id) { return *app.Input()->LastFrame()->Find(id); };
    CHECK(app.FeedKey(KeySpace, true) && tick() && state(2u).held);
    host.open = true;
    CHECK(tick() && app.HasActiveModalUiWindow());
    host.open = false;
    CHECK(state(2u).held); // This step ran before its staged UI became visible.
    CHECK(app.FeedKey(KeySpace, true, true) && tick());
    CHECK(!state(2u).held && !state(2u).buffered && !state(101u).held);
    CHECK(app.FeedKey(KeySpace, false) && tick());
    CHECK(app.FeedKey(KeySpace, true) && tick());
    CHECK(state(101u).justPressed && !state(2u).held && !app.Input()->IsKeyCurrentlyHeld(KeySpace));
    CHECK(app.PopUiWindow() && tick() && !state(101u).held && !state(2u).held);
    app.Shutdown();

    // A full context table must not prevent a modal barrier. A rejected
    // step is retried unchanged. Cancellation is visible at the next tick.
    InputSystem2D io;
    InputSystemConfig setup{};
    setup.allocator = heap.Context();
    setup.customActions = cfg.customActions;
    setup.customBindings = cfg.customBindings;
    setup.mappingPolicy = InputMappingPolicy::ExplicitRequired;
    CHECK(io.Initialize(setup));
    ContextToken leases[kMaxContexts]{};
    for (auto& lease : leases) {
        auto token = io.PushContext({-1, ContextBlockMode::PassThrough, {}, 0u});
        CHECK(token);
        lease = std::move(token.Value());
    }
    CHECK(io.PushContext({}).Code() == ErrorCode::OutOfCapacity);
    auto pad = io.Router().Connect(DeviceKind::Gamepad, 1u);
    CHECK(pad);
    HostEvent axis{};
    axis.device = pad.Value();
    axis.kind = EventKind::Axis;
    axis.code = 8u;
    axis.value.x = 1.0f;
    CHECK(io.Router().Collect(axis, 2u) && io.FeedKey(KeySpace, true));
    auto candidate = io.BeginStep(1u);
    CHECK(candidate && candidate.Value()->Find(8u)->held);
    io.Router().SetModalBarrier(true);
    CHECK(io.RollbackStep(1u));
    auto retry = io.BeginStep(1u);
    CHECK(retry && retry.Value()->Find(8u)->held && retry.Value()->Find(2u)->held);
    CHECK(io.CommitStep(1u));
    axis.value.x = -1.0f;
    CHECK(io.Router().Collect(axis, 200u) && io.FeedKey(KeySpace, true, true));
    CHECK(io.PumpAndStep(2u));
    CHECK(!io.LastFrame()->Find(8u)->held && !io.LastFrame()->Find(2u)->held);
    CHECK(!io.LastFrame()->Find(2u)->buffered);
    CHECK(io.BeginStep(3u));
    io.Router().SetModalBarrier(false);
    CHECK(io.DiscardCandidate());
    CHECK(io.PumpAndStep(3u) && !io.LastFrame()->Find(8u)->held);
    axis.value.x = 0.0f;
    CHECK(io.Router().Collect(axis, 500u) && io.FeedKey(KeySpace, false) && io.PumpAndStep(4u));
    axis.value.x = 1.0f;
    CHECK(io.Router().Collect(axis, 800u) && io.FeedKey(KeySpace, true) && io.PumpAndStep(5u));
    CHECK(io.LastFrame()->Find(8u)->held && io.LastFrame()->Find(2u)->held);
    return true;
}

bool Exercise(HeapAllocator& heap) noexcept {
    rhi::DeviceDesc desc{};
    desc.backend = rhi::BackendType::Null;
    desc.uploadRingBytes = 4u * 1024u * 1024u;
    auto device = rhi::NullDevice::Create(heap.Context(), desc);
    CHECK(device.IsOk());
    auto& dev = *device.Value();
    bool failPostUpdate = false;
    Runtime2DApp app;
    ProjectConfig cfg{};
    cfg.allocator = heap.Context();
    cfg.device = &dev;
    cfg.gameId = StringView("input_transaction");
    cfg.buildId = StringView("c14-retry");
    cfg.sessionId = UINT64_C(0xC140000000000001);
    test::UseArena(cfg);
    cfg.enableUi = true;
    cfg.postUpdatePluginContext = &failPostUpdate;
    cfg.postUpdatePluginHook = [](void* raw, uint64_t) noexcept -> Result<void> {
        if (*static_cast<bool*>(raw)) {
            return Error{ErrorCode::InternalError, "C14", "injected postUpdate failure"};
        }
        return {};
    };
    CHECK(app.Initialize(cfg).IsOk());
    // StepFixedTicks also submits a frame. NullDevice requires explicit GPU
    // completion so the upload ring never stalls an unrelated input check.
    const auto advance = [&]() {
        const auto step = app.StepFixedTicks(1u);
        dev.CompleteAllSubmissions();
        if (!step) {
            printf("StepFixedTicks failed: %u\n", static_cast<unsigned>(step.Code()));
        }
        return step.IsOk();
    };
    CHECK(advance());
    CHECK(app.RenderFrame().IsOk());
    dev.CompleteAllSubmissions();
    const auto button = app.QueryHudLayout().actionBtn;
    CHECK(!button.IsEmpty());
    const float x = static_cast<float>(button.CenterX());
    const float y = static_cast<float>(button.CenterY());
    const uint64_t owner = UINT64_C(0x100000001);
    using Kind = input::EventKind;

    // PostUpdate fails after the input has been read. The retry must not
    // replay hit-testing, merge new UI actions, or lose a new key edge.
    CHECK(app.FeedKey(KeyJ, true, false, 1000u).IsOk());
    failPostUpdate = true;
    CHECK(app.StepFixedTicks(1u).IsErr());
    CHECK(app.Snapshot().simTick == 1u);
    CHECK(app.Input()->StepPhase() == input::StepPhase::RollbackPendingRetry);
    CHECK(app.FeedPointerCancel(owner + 99u, x, y, 1099u, true).IsOk());
    CHECK(app.Input()->StepPhase() == input::StepPhase::RollbackPendingRetry);
    CHECK(app.FeedKey(KeyJ, false, false, 1100u).IsOk());
    CHECK(app.FeedTouch(Kind::Down, x, y, owner, 1200u).IsOk());
    CHECK(app.FeedTouch(Kind::Up, x, y, owner, 1300u).IsOk());
    CHECK(app.Input()->StepPhase() == input::StepPhase::RollbackPendingRetry);
    failPostUpdate = false;
    app.ClearLastError();
    CHECK(advance());
    const auto retried = app.Input()->BuildSimulationInput(2u, 1.0f / 60.0f);
    CHECK(retried.primaryHeld && retried.primaryJustPressed);
    CHECK(app.ExportWorldSnapshot().actionCount == 1u);
    CHECK(advance());
    const auto late = app.Input()->BuildSimulationInput(3u, 1.0f / 60.0f);
    CHECK(!late.primaryHeld && !late.primaryJustPressed);
    CHECK(app.Input()->Router().CaptureCount() == 0u);
    CHECK(app.ExportWorldSnapshot().actionCount == 2u);
    CHECK(advance());
    CHECK(app.ExportWorldSnapshot().actionCount == 2u);

    // A new device with the same number or a pointer sharing the low word
    // cannot break the active touch. Its real cancel revokes the next Up.
    CHECK(app.FeedTouch(Kind::Down, x, y, owner, 2000u).IsOk());
    CHECK(app.FeedPointerCancel(owner, x, y, 2100u, false).IsOk());
    CHECK(app.FeedTouch(Kind::Cancel, x, y, 1u, 2200u).IsOk());
    CHECK(app.FeedTouch(Kind::Up, x, y, owner, 2300u).IsOk());
    CHECK(advance());
    CHECK(app.ExportWorldSnapshot().actionCount == 3u);
    CHECK(app.FeedTouch(Kind::Down, x, y, owner, 2400u).IsOk());
    CHECK(app.FeedTouch(Kind::Cancel, x, y, owner, 2500u).IsOk());
    CHECK(app.FeedTouch(Kind::Up, x, y, owner, 2600u).IsOk());
    CHECK(advance());
    CHECK(app.ExportWorldSnapshot().actionCount == 3u);
    CHECK(app.FeedTouch(Kind::Down, x, y, owner, 2700u).IsOk());
    CHECK(app.FeedTouch(Kind::Up, x, y, owner, 2800u).IsOk());
    CHECK(advance());
    CHECK(app.ExportWorldSnapshot().actionCount == 4u);

    // A second click on the same widget after a failed tick is a new
    // action. A retry cannot consume it or suppress it as a duplicate.
    CHECK(app.ClickPointer(button.CenterX(), button.CenterY(), 40u, 3000u).Value());
    failPostUpdate = true;
    CHECK(app.StepFixedTicks(1u).IsErr());
    CHECK(app.Input()->StepPhase() == input::StepPhase::RollbackPendingRetry);
    CHECK(app.ClickPointer(button.CenterX(), button.CenterY(), 41u, 3100u).Value());
    app.ClearLastError();
    CHECK(app.StepFixedTicks(1u).IsErr());
    CHECK(app.Snapshot().simTick == 7u);
    CHECK(app.Input()->StepPhase() == input::StepPhase::RollbackPendingRetry);
    CHECK(app.ExportWorldSnapshot().actionCount == 4u);
    failPostUpdate = false;
    app.ClearLastError();
    CHECK(advance());
    CHECK(app.ExportWorldSnapshot().actionCount == 5u);
    CHECK(advance());
    CHECK(app.ExportWorldSnapshot().actionCount == 6u);
    CHECK(advance());
    CHECK(app.ExportWorldSnapshot().actionCount == 6u);

    // Shutdown with a failed step, a queued action and an incomplete press.
    // A new session must not see the old action or complete the old press.
    CHECK(app.ClickPointer(button.CenterX(), button.CenterY(), 42u, 3200u).Value());
    failPostUpdate = true;
    CHECK(app.StepFixedTicks(1u).IsErr());
    CHECK(app.ClickPointer(button.CenterX(), button.CenterY(), 43u, 3300u).Value());
    CHECK(app.FeedTouch(Kind::Down, x, y, owner, 3400u).IsOk());
    app.Shutdown();
    dev.CompleteAllSubmissions();
    failPostUpdate = false;
    cfg.sessionId = UINT64_C(0xC140000000000002);
    CHECK(app.Initialize(cfg).IsOk());
    CHECK(advance());
    CHECK(app.FeedTouch(Kind::Up, x, y, owner, 3500u).IsOk());
    CHECK(advance());
    CHECK(app.ExportWorldSnapshot().actionCount == 0u);
    CHECK(app.FeedTouch(Kind::Down, x, y, owner, 3600u).IsOk());
    CHECK(app.FeedTouch(Kind::Up, x, y, owner, 3700u).IsOk());
    CHECK(advance());
    CHECK(app.ExportWorldSnapshot().actionCount == 1u);

    // Overfill the capture table during BeginStep, before a candidate
    // exists. No UI record may be drained into simulation on rejection.
    CHECK(app.ClickPointer(button.CenterX(), button.CenterY(), 44u, 3800u).Value());
    const auto limit = app.Input()->MemoryReport().captureLimit;
    CHECK(limit > 0u && limit < 1024u);
    for (uint32_t i = 0u; i <= limit; ++i) {
        CHECK(app.FeedTouch(Kind::Down, 320.0f, 180.0f, 100u + i, 3900u + i).IsOk());
    }
    const auto rejected = app.StepFixedTicks(1u);
    CHECK(rejected.Code() == ErrorCode::OutOfCapacity);
    CHECK(app.Input()->Metrics().captureOverflowResyncs == 1u);
    CHECK(app.Input()->StepPhase() == input::StepPhase::Idle);
    CHECK(app.Snapshot().simTick == 3u);
    CHECK(app.PendingUiActionCount() == 0u);
    CHECK(app.ExportWorldSnapshot().actionCount == 1u);
    app.ClearLastError();
    CHECK(advance());
    CHECK(app.ExportWorldSnapshot().actionCount == 2u);
    CHECK(advance());
    CHECK(app.ExportWorldSnapshot().actionCount == 2u);

    // The HiLo compatibility path cannot cancel a typed mouse. Inspect
    // capture after the queued cancel has been pumped, then finish the click.
    CHECK(app.FeedPointerButton(MouseLeft, true, x, y, owner, 5000u).IsOk());
    CHECK(app.FeedPointerCancelHiLo(owner, x, y, 0u, 5100u, true).IsOk());
    CHECK(advance());
    CHECK(app.Input()->Router().CaptureCount() == 1u);
    CHECK(app.ExportWorldSnapshot().actionCount == 2u);
    CHECK(app.FeedPointerButton(MouseLeft, false, x, y, owner, 5200u).IsOk());
    CHECK(advance());
    CHECK(app.Input()->Router().CaptureCount() == 0u);
    CHECK(app.ExportWorldSnapshot().actionCount == 3u);

    // A real touch Down with the generic press's number owns its own
    // cancellation. Only the original button Up may commit the action.
    CHECK(app.FeedPointerButtonHiLo(MouseLeft, true, x, y, owner, 0u, 5300u).IsOk());
    CHECK(app.FeedTouchHiLo(Kind::Down, x, y, owner, 0u, 5400u).IsOk());
    CHECK(app.FeedPointerCancelHiLo(owner, x, y, 0u, 5500u, true).IsOk());
    CHECK(advance());
    CHECK(app.Input()->Router().CaptureCount() == 1u);
    CHECK(app.ExportWorldSnapshot().actionCount == 3u);
    CHECK(app.FeedPointerButtonHiLo(MouseLeft, false, x, y, owner, 0u, 5600u).IsOk());
    CHECK(advance());
    CHECK(app.Input()->Router().CaptureCount() == 0u);
    CHECK(app.ExportWorldSnapshot().actionCount == 4u);
    CHECK(advance());
    CHECK(app.ExportWorldSnapshot().actionCount == 4u);

    // Same RML ID in different windows, including a close/reopen of the same
    // window name. A native IME connection belongs to one activation only.
    UiWindowRequest editor{};
    editor.mode = UiLayerMode::Modal;
    editor.rmlContent = StringView(
        "<rml><head><title>Editor</title></head><body style=\"font-family:NovaCJK;font-size:20px;\">"
        "<input type=\"text\" id=\"name\" style=\"width:200px;height:36px;\"/></body></rml>");
    editor.defaultFocusElementId = StringView("name");
    editor.windowId = StringView("editor_a");
    CHECK(app.TextInputGeneration() == 0u);
    CHECK(app.PushUiWindow(editor).IsOk());
    CHECK(advance());
    const uint64_t first = app.TextInputGeneration();
    CHECK(first != 0u && app.WantsTextInput());
    CHECK(app.ImeSetComposition(StringView("old")).IsOk());
    CHECK(app.TextInputGeneration() == first);
    editor.windowId = StringView("editor_b");
    CHECK(app.PushUiWindow(editor).IsOk());
    CHECK(advance());
    const uint64_t second = app.TextInputGeneration();
    CHECK(second != 0u && second != first);
    CHECK(app.ImeCommitComposition(StringView("X")).Code() == ErrorCode::StaleLease);
    CHECK(app.ImeSetComposition(StringView("xin")).IsOk());
    CHECK(app.ImeCommitComposition(StringView("\xE6\x96\xB0")).IsOk());
    CHECK(app.TextInputGeneration() == second);
    CHECK(app.PopUiWindow().IsOk());
    CHECK(advance());
    const uint64_t restored = app.TextInputGeneration();
    CHECK(restored != 0u && restored != first && restored != second);
    CHECK(app.PushUiWindow(editor).IsOk());
    CHECK(advance());
    CHECK(app.TextInputGeneration() != 0u && app.TextInputGeneration() != second);
    const uint64_t beforeBlur = app.TextInputGeneration();
    CHECK(app.ImeSetComposition(StringView("before")).IsOk());
    CHECK(app.OnFocusLost(6000u).IsOk());
    CHECK(app.TextInputGeneration() == 0u && !app.WantsTextInput());
    CHECK(app.OnFocusGained(7000u).IsOk());
    CHECK(advance());
    CHECK(app.TextInputGeneration() != 0u && app.TextInputGeneration() != beforeBlur);
    CHECK(app.ImeCommitComposition(StringView("late")).Code() == ErrorCode::StaleLease);
    CHECK(app.ImeSetComposition(StringView("after")).IsOk());
    CHECK(app.ImeCommitComposition(StringView("OK")).IsOk());
    app.Shutdown();
    CHECK(app.TextInputGeneration() == 0u);

    // A generic Web primary does not need a HUD hit. Both numbers share a
    // low word and both cancellations arrive after the fixed-step pump.
    cfg.enableUi = false;
    ++cfg.sessionId;
    CHECK(app.Initialize(cfg).IsOk());
    CHECK(advance());
    constexpr uint64_t other = UINT64_C(0x200000001);
    constexpr float px = 320.0f;
    constexpr float py = 180.0f;
    CHECK(app.FeedPointerButtonHiLo(MouseLeft, true, px, py, owner, 0u, 8000u).IsOk());
    CHECK(app.FeedPointerButtonHiLo(MouseLeft, true, px, py, other, 0u, 8100u).IsOk());
    CHECK(advance());
    CHECK(app.Input()->Router().CaptureCount() == 2u);
    CHECK(app.FeedPointerCancelHiLo(owner, px, py, 0u, 8200u, true).IsOk());
    CHECK(advance());
    CHECK(app.Input()->Router().CaptureCount() == 1u);
    CHECK(app.FeedPointerCancelHiLo(owner, px, py, 0u, 8300u, true).IsOk());
    CHECK(advance());
    CHECK(app.Input()->Router().CaptureCount() == 1u);
    CHECK(app.FeedPointerCancelHiLo(other, px, py, 0u, 8400u, true).IsOk());
    CHECK(advance());
    CHECK(app.Input()->Router().CaptureCount() == 0u && !app.Input()->AnyActionHeld());
    CHECK(!app.Input()->BuildSimulationInput(app.Snapshot().simTick, 1.0f / 60.0f).pointerDown);

    // A touch arriving first has not reached ActiveTouchCount yet. A second
    // stale touch cancel must not acquire the other device's capture.
    CHECK(app.FeedTouchHiLo(Kind::Down, px, py, owner, 0u, 8500u).IsOk());
    CHECK(app.FeedPointerButtonHiLo(MouseLeft, true, px, py, owner, 0u, 8600u).IsOk());
    CHECK(advance());
    CHECK(app.Input()->Router().CaptureCount() == 2u);
    CHECK(app.FeedPointerCancelHiLo(owner, px, py, 0u, 8700u, true).IsOk());
    CHECK(app.FeedPointerCancelHiLo(owner, px, py, 0u, 8800u, true).IsOk());
    CHECK(advance());
    CHECK(app.Input()->Router().CaptureCount() == 1u);
    CHECK(app.Input()->ActiveTouchCount() == 0u);
    CHECK(app.FeedPointerCancelHiLo(owner, px, py, 0u, 8900u, false).IsOk());
    CHECK(advance());
    CHECK(app.Input()->Router().CaptureCount() == 0u && !app.Input()->AnyActionHeld());
    CHECK(app.FeedTouchHiLo(Kind::Down, px, py, owner, 0u, 9000u).IsOk());
    CHECK(advance());
    CHECK(app.OnFocusLost(9100u).IsOk());
    CHECK(app.OnFocusGained(9200u).IsOk());
    CHECK(advance());
    CHECK(app.FeedPointerButtonHiLo(MouseLeft, true, px, py, owner, 0u, 9300u).IsOk());
    CHECK(advance());
    CHECK(app.Input()->Router().CaptureCount() == 1u);
    CHECK(app.FeedPointerCancelHiLo(owner, px, py, 0u, 9400u, true).IsOk());
    CHECK(advance());
    CHECK(app.Input()->Router().CaptureCount() == 0u && !app.Input()->AnyActionHeld());
    app.Shutdown();

    // PostUpdate runs with a borrowed kernel. Shutdown must close admission,
    // let the step roll back and defer destruction until the owner retries.
    cfg.postUpdatePluginContext = &app;
    cfg.postUpdatePluginHook = [](void* raw, uint64_t) noexcept -> Result<void> {
        static_cast<Runtime2DApp*>(raw)->Shutdown();
        return {};
    };
    for (unsigned mode = 0; mode < 3; ++mode) {
        ++cfg.sessionId;
        CHECK(app.Initialize(cfg));
        if (mode == 0u) {
            CHECK(app.StepFixedTicks(1u).Code() == ErrorCode::Canceled);
        } else if (mode == 1u) {
            CHECK(app.AdvanceFrame(kDefaultFixedDt).Code() == ErrorCode::Canceled);
        } else {
            CHECK(app.AdvanceFrameWithResult(kDefaultFixedDt) == RuntimeFrameResultCode::Failed);
        }
        CHECK(!app.IsInitialized() && app.LastFrameReport().committedSteps == 0u);
        app.Shutdown();
        app.Shutdown();
        CHECK(dev.WaitIdle() && dev.Stats().liveResources == 0u);
    }
    return true;
}

namespace level_test {
struct LevelScript final : IScriptHost2D {
    bool open = false;
    bool failReset = false;
    Result<void> LoadSource(StringView, StringView) noexcept override {
        return {};
    }
    Result<void> TryReload(StringView, StringView) noexcept override {
        return {};
    }
    Result<void> Step(const ScriptTickInput&, ScriptTickOutput&) noexcept override {
        return {};
    }
    int64_t points = 0;
    Result<void> ExportState(Span<ScriptFieldKV> fields, uint32_t& count) const noexcept override {
        count = points != 0 ? 1u : 0u;
        if (count > fields.Size()) return Error{ErrorCode::OutOfCapacity, "test", "missing field", 1u};
        if (count) fields[0] = {101u, points};
        return {};
    }
    Result<void> ImportState(Span<const ScriptFieldKV> fields) noexcept override {
        points = 0;
        for (const auto& field : fields) {
            if (field.fieldId == 101u) points = field.value;
        }
        return {};
    }
    Result<void> Reset() noexcept override {
        points = 0;
        return {};
    }
    uint32_t CurrentVersion() const noexcept override {
        return 1u;
    }
    uint32_t BindingFailureCount() const noexcept override {
        return 0u;
    }
    uint64_t BoundTypeGuid() const noexcept override {
        return 0xc1402u;
    }
    bool SupportsWorldContext() const noexcept override {
        return true;
    }
    Result<void> ResetWorld(IScriptWorldContext&) noexcept override {
        points = 0;
        if (failReset) {
            failReset = false;
            return Error{ErrorCode::InvalidState, "test", "refused scene", 1u};
        }
        return {};
    }
    Result<void> StepWorld(IScriptWorldContext& world) noexcept override {
        if (!open)
            return {};
        open = false;
        const auto emit = [&]() -> Result<void> {
            if (mix == Mix::Vfx || mix == Mix::Both) {
                ScriptVfxEventRequest vfx{};
                vfx.x = 32.f;
                vfx.y = 32.f;
                vfx.burstCount = 1u;
                auto event = world.StageVfxEvent(vfx);
                if (!event) return event;
            }
            if (mix == Mix::Presentation || mix == Mix::Both) {
                ScriptPresentationCmd cmd{};
                cmd.opcode = ScriptUnifiedOpCode::PresQualityRequestTier;
                cmd.u32C = 1u;
                auto staged = world.StagePresentationCommand(cmd);
                if (!staged) return staged.GetError();
            }
            const auto score = world.ReadFieldI64(BoundTypeGuid(), 101u, 0);
            if (!score) return score.GetError();
            return world.WriteFieldI64(BoundTypeGuid(), 101u, score.Value() + 10);
        };
        if (mix != Mix::None && !switchFirst) {
            auto result = emit();
            if (!result) return result;
        }
        const auto requested = restart ? world.RequestRestart() : world.RequestLevelSwitch(next, scene);
        requestCode = requested.Code();
        if (requested && duplicate) return world.RequestLevelSwitch(next, scene);
        if (requested && mix != Mix::None && switchFirst) return emit();
        return requested;
    }
    enum class Mix { None, Vfx, Presentation, Both };
    Mix mix = Mix::None;
    bool switchFirst = false;
    bool restart = false;
    bool duplicate = false;
    ErrorCode requestCode = ErrorCode::Ok;
    uint32_t next = 0;
    StringView scene{};
};
constexpr uint8_t data1[] = {123, 34,  108, 101, 118, 101, 108, 73, 100, 34, 58,  49,  44,  34, 115, 99,
                             101, 110, 101, 78,  97,  109, 101, 34, 58,  34, 111, 110, 101, 34, 125};
constexpr uint8_t data2[] = {123, 34,  108, 101, 118, 101, 108, 73, 100, 34, 58,  50,  44,  34, 115, 99,
                             101, 110, 101, 78,  97,  109, 101, 34, 58,  34, 116, 119, 111, 34, 125};
constexpr uint8_t data3[] = {123, 34,  108, 101, 118, 101, 108, 73, 100, 34,  58,  51,  44,  34,  115, 99, 101,
                             110, 101, 78,  97,  109, 101, 34,  58, 34,  116, 104, 114, 101, 101, 34,  125};
const RuntimeLevelAsset original[] = {
    {1u, "one", "res://content/levels/one.json", 31u, {0x78u, 0xeeu, 0x78u, 0xf8u, 0xa6u, 0xdcu, 0xebu, 0xddu,
                                                       0x26u, 0x89u, 0x2eu, 0x5fu, 0xc3u, 0x29u, 0xf5u, 0xf3u,
                                                       0xb5u, 0x97u, 0x72u, 0xf2u, 0xeeu, 0x38u, 0x6bu, 0x50u,
                                                       0xe7u, 0xd3u, 0x30u, 0xf4u, 0x95u, 0x46u, 0xbdu, 0xa7u}},
    {2u, "two", "res://content/levels/two.json", 31u, {0x5eu, 0x1bu, 0x15u, 0x22u, 0xcdu, 0xd1u, 0x7bu, 0x05u,
                                                       0x4cu, 0x37u, 0x89u, 0xc5u, 0x9eu, 0xbeu, 0xb9u, 0x0cu,
                                                       0x23u, 0x13u, 0x0bu, 0xe8u, 0x30u, 0xfcu, 0x85u, 0x31u,
                                                       0x90u, 0xa9u, 0x74u, 0xaeu, 0x92u, 0x3fu, 0x50u, 0xf4u}},
    {3u, "three", "res://content/levels/three.json", 33u, {0x4eu, 0xa7u, 0x7au, 0x69u, 0xf6u, 0xccu, 0x22u, 0x31u,
                                                           0x48u, 0x44u, 0x70u, 0xf5u, 0x3bu, 0xc6u, 0x57u, 0xb7u,
                                                           0x64u, 0x75u, 0x8eu, 0x0fu, 0x8fu, 0x47u, 0x0au, 0x52u,
                                                           0xa7u, 0x7au, 0x70u, 0xfau, 0xc5u, 0x6cu, 0xbcu, 0xf3u}}};
struct ReadCounter {
    uint32_t submits = 0;
    uint32_t cancels = 0;
    RuntimeAsyncReadTicket ticket{};
    StringView path{};
    uint64_t size = 0;
    bool reject = false;
    Runtime2DApp* sync = nullptr;
};
bool CheckReadProducerRejection(Runtime2DApp& app) noexcept {
    constexpr size_t slots = pal::kAsyncReadSlots;
    enum class Mode { Reject, Accept, ReadyThenReject, PumpThenReject, CancelThenReject };
    struct State {
        Runtime2DApp* app;
        Mode mode = Mode::Reject;
        size_t attempts = 0;
        size_t delivered = 0;
        size_t canceled = 0;
        RuntimeAsyncReadTicket last{};
    };
    State state{&app};
    RuntimeAsyncReadProducerHooks hooks{};
    hooks.context = &state;
    hooks.onSubmit = [](void* ctx, RuntimeAsyncReadTicket t, StringView, uint64_t) noexcept -> Result<void> {
        auto& s = *static_cast<State*>(ctx);
        s.last = t;
        ++s.attempts;
        if (s.mode == Mode::Accept) return {};
        if (s.mode == Mode::CancelThenReject && !s.app->CancelAsyncRead(t))
            return Error{ErrorCode::InvalidState, "test", "reentrant cancellation", 3u};
        if (s.mode == Mode::ReadyThenReject || s.mode == Mode::PumpThenReject) {
            if (!s.app->CompleteAsyncRead(t, ErrorCode::Ok, {data1, sizeof(data1)}))
                return Error{ErrorCode::InvalidState, "test", "synchronous completion", 1u};
            if (s.mode == Mode::PumpThenReject) s.app->PumpAsyncReads();
        }
        return Error{ErrorCode::IOError, "test", "producer refused dispatch", 2u};
    };
    hooks.onCancel = [](void* ctx, RuntimeAsyncReadTicket) noexcept { ++static_cast<State*>(ctx)->canceled; };
    app.SetAsyncReadProducerHooks(hooks);
    auto submit = [&]() {
        return app.SubmitAsyncRead(original[0].path, sizeof(data1), &state,
            [](void* ctx, RuntimeAsyncReadTicket, ErrorCode, Span<const uint8_t>) noexcept {
                ++static_cast<State*>(ctx)->delivered;
            });
    };
    CHECK(app.AsyncReadMetrics().drained);
    const uint64_t tick = app.Snapshot().simTick;
    size_t refused = 0;
    for (size_t i = 0; i <= slots; ++i) {
        if (submit().Code() == ErrorCode::IOError) ++refused;
    }
    const auto after = app.AsyncReadMetrics();
    printf("submit rejected=%zu attempts=%zu retired=%llu producers=%llu bytes=%llu\n", refused, state.attempts,
           static_cast<unsigned long long>(after.retiredSlots), static_cast<unsigned long long>(after.inFlightProducers),
           static_cast<unsigned long long>(after.reservedBytes));
    CHECK(refused == slots + 1u && state.attempts == refused && after.drained);
    CHECK(!app.CompleteAsyncRead(state.last, ErrorCode::Ok, {data1, sizeof(data1)}));
    state.mode = Mode::ReadyThenReject;
    CHECK(submit().Code() == ErrorCode::IOError && app.AsyncReadMetrics().drained);
    app.PumpAsyncReads();
    CHECK(state.delivered == 0u);
    state.mode = Mode::PumpThenReject;
    CHECK(submit().Code() == ErrorCode::IOError && app.AsyncReadMetrics().drained);
    app.PumpAsyncReads();
    CHECK(state.delivered == 1u && state.canceled == 0u);
    state.mode = Mode::CancelThenReject;
    CHECK(submit().Code() == ErrorCode::IOError && app.AsyncReadMetrics().drained);
    CHECK(state.delivered == 1u && state.canceled == 1u);
    const auto drops = app.AsyncReadMetrics().lateRetiredDrops;
    // Real dispatches retain their reservations until the producer returns, even after cancellation.
    state.mode = Mode::Accept;
    RuntimeAsyncReadTicket tickets[slots]{};
    for (size_t i = 0; i < slots; ++i) {
        auto pending = submit();
        CHECK(pending);
        tickets[i] = pending.Value();
        CHECK(app.CancelAsyncRead(tickets[i]));
    }
    const auto full = app.AsyncReadMetrics();
    CHECK(full.activeSlots == 0u && full.retiredSlots == slots && full.inFlightProducers == slots);
    CHECK(full.reservedBytes == slots * sizeof(data1) && state.canceled == slots + 1u);
    CHECK(submit().Code() == ErrorCode::OutOfCapacity);
    CHECK(!app.CompleteAsyncRead(tickets[0], ErrorCode::Canceled, {}));
    auto retry = submit();
    CHECK(retry);
    CHECK(!app.CompleteAsyncRead(tickets[0], ErrorCode::Ok, {data1, sizeof(data1)}));
    CHECK(app.AsyncReadMetrics().activeSlots == 1u && submit().Code() == ErrorCode::OutOfCapacity);
    for (size_t i = slots; i > 1u; --i) CHECK(!app.CompleteAsyncRead(tickets[i - 1u], ErrorCode::Canceled, {}));
    CHECK(app.CompleteAsyncRead(retry.Value(), ErrorCode::Ok, {data1, sizeof(data1)}));
    app.PumpAsyncReads();
    CHECK(app.AsyncReadMetrics().drained && state.delivered == 2u && app.Snapshot().simTick == tick);
    CHECK(app.AsyncReadMetrics().lateRetiredDrops == drops + slots);
    app.SetAsyncReadProducerHooks({});
    return true;
}

bool CheckAsyncSwitches(HeapAllocator& heap) noexcept {
    rhi::DeviceDesc desc{};
    desc.backend = rhi::BackendType::Null;
    desc.uploadRingBytes = 4u * 1024u * 1024u;
    auto device = rhi::NullDevice::Create(heap.Context(), desc);
    CHECK(device);
    auto device2 = rhi::NullDevice::Create(heap.Context(), desc);
    CHECK(device2);
    LevelScript host;
    Runtime2DApp app;
    ProjectConfig cfg{};
    cfg.allocator = heap.Context();
    cfg.device = device.Value().Get();
    cfg.gameId = "test-switch";
    cfg.buildId = "test-http";
    cfg.sessionId = 1002u;
    cfg.enableUi = true;
    cfg.driverPolicy = DriverSelectionPolicy::ExplicitRequired;
    cfg.simulationMode = SimulationMode::ScriptDriven;
    cfg.simulationModeExplicit = true;
    cfg.scriptHost = &host;
    cfg.initialSceneName = "one";
    cfg.initialLevelId = 1u;
    cfg.rmlOverrideUtf8 =
        R"rml(<rml><head><title>Menu</title></head><body data-model="menu"><button id="base" data-event-click="paused_ui_next_sector(1)">Next</button></body></rml>)rml";
    bool rejectStep = false;
    cfg.postUpdatePluginContext = &rejectStep;
    cfg.postUpdatePluginHook = [](void* ctx, uint64_t) noexcept -> Result<void> {
        if (*static_cast<bool*>(ctx))
            return Error{ErrorCode::InvalidArgument, "test", "refuse", 42u};
        return {};
    };
    RuntimeLevelAsset table[3]{original[0], original[1], original[2]};
    cfg.scriptLevelAssets = {table, 3u};
    table[1].levelId = 1u;
    CHECK(app.Initialize(cfg).Code() == ErrorCode::DuplicateKey && !app.IsInitialized());
    table[1] = original[1];
    table[1].path = "res://content/levels/../not.json";
    CHECK(!app.Initialize(cfg) && !app.IsInitialized());
    table[1] = original[1];
    CHECK(app.Initialize(cfg));
    table[1] = {};
    using Phase = ScriptLevelReadPhase;
    auto phase = [&]() { return app.ScriptLevelRead().phase; };
    CHECK(phase() == Phase::Idle);
    CHECK(CheckReadProducerRejection(app));
    ReadCounter count{};
    RuntimeAsyncReadProducerHooks producer{};
    producer.context = &count;
    producer.onSubmit = [](void* ctx, RuntimeAsyncReadTicket t, StringView path,
                           uint64_t bytes) noexcept -> Result<void> {
        auto& read = *static_cast<ReadCounter*>(ctx);
        ++read.submits;
        read.ticket = t;
        read.path = path;
        read.size = bytes;
        if (read.reject)
            return Error{ErrorCode::OutOfCapacity, "test", "reject", 1u};
        if (read.sync) {
            if (!read.sync->CompleteAsyncRead(t, ErrorCode::Ok, {data1, sizeof(data1)}))
                return Error{ErrorCode::InvalidState, "test", "early completion", 2u};
            read.sync->PumpAsyncReads();
        }
        return {};
    };
    producer.onCancel = [](void* ctx, RuntimeAsyncReadTicket) noexcept { ++static_cast<ReadCounter*>(ctx)->cancels; };
    app.SetAsyncReadProducerHooks(producer);
    auto tick = [&]() {
        auto result = app.StepFixedTicks(1u);
        device.Value()->CompleteAllSubmissions();
        device2.Value()->CompleteAllSubmissions();
        return result.IsOk();
    };
    auto request = [&](uint32_t id) {
        host.next = id;
        host.scene = original[id - 1u].sceneName;
        host.open = true;
        return tick();
    };
    auto level = [&]() { return app.ExportWorldSnapshot().levelId; };
    auto complete = [&](ErrorCode err, Span<const uint8_t> payload) {
        bool ok = app.CompleteAsyncRead(count.ticket, err, payload);
        app.PumpAsyncReads();
        return ok;
    };
    const auto invalidScenes = [&]() {
        // Length-bearing names must not alias the valid "two" level.
        const auto world = app.ActiveWorldKey();
        const auto submits = count.submits;
        const auto before = app.ScriptLevelRead();
        const StringView names[] = {StringView("two\0tail", 8u), StringView("two\xc3", 4u),
                                    StringView("012345678901234567890123456789012345678901234567")};
        for (const StringView name : names) {
            CHECK(app.LoadLevel(2u, name).Code() == ErrorCode::InvalidArgument);
            CHECK(app.ActiveWorldKey() == world && level() == 1u);
            host.next = 2u;
            host.scene = name;
            host.open = true;
            CHECK(!tick() && host.requestCode == ErrorCode::InvalidArgument);
            CHECK(count.submits == submits && app.ScriptLevelRead().sequence == before.sequence &&
                  phase() == before.phase && app.ActiveWorldKey() == world && level() == 1u);
            CHECK(tick() && app.ActiveWorldKey() == world && level() == 1u);
        }
        return true;
    };
    CHECK(invalidScenes());
    const auto old = app.ActiveWorldKey();
    CHECK(level() == 1u && tick());
    rejectStep = true;
    CHECK(!request(2u) && count.submits == 0u && phase() == Phase::Idle && level() == 1u);
    rejectStep = false;
    CHECK(request(2u) && count.submits == 1u && phase() == Phase::Reading && level() == 1u);
    CHECK(count.size == sizeof(data2) && count.path == original[1].path);
    CHECK(request(2u) && request(2u) && count.submits == 1u);
    CHECK(complete(ErrorCode::NotFound, {}) && phase() == Phase::Failed &&
          app.ScriptLevelRead().error == ErrorCode::NotFound);
    for (uint32_t i = 0; i < 60; ++i)
        CHECK(request(2u) && count.submits == 1u && level() == 1u && phase() == Phase::Failed);
    CHECK(tick() && level() == 1u && app.ActiveWorldKey() == old);
    CHECK(request(2u) && complete(ErrorCode::Ok, {data2, sizeof(data2) - 1u}) && phase() == Phase::Failed);
    CHECK(tick() && app.ScriptLevelRead().error == ErrorCode::IncompatibleContent && app.ActiveWorldKey() == old);
    uint8_t bad[sizeof(data2)]{};
    CHECK(request(2u) && complete(ErrorCode::Ok, {bad, sizeof(bad)}) && phase() == Phase::Failed);
    CHECK(tick() && level() == 1u && app.ActiveWorldKey() == old);
    count.reject = true;
    for (size_t i = 0; i <= pal::kAsyncReadSlots; ++i) {
        const auto submits = count.submits;
        CHECK(request(2u) && phase() == Phase::Failed && app.ScriptLevelRead().error == ErrorCode::OutOfCapacity);
        CHECK(count.submits == submits + 1u && app.AsyncReadMetrics().drained);
        CHECK(tick() && app.ActiveWorldKey() == old && level() == 1u);
    }
    CHECK(tick() && level() == 1u);
    count.reject = false;
    CHECK(request(2u));
    auto abandoned = count.ticket;
    CHECK(request(3u) && count.cancels == 1u && app.ScriptLevelRead().superseded == 1u);
    (void)app.CompleteAsyncRead(abandoned, ErrorCode::Ok, {data2, sizeof(data2)});
    app.PumpAsyncReads();
    CHECK(phase() == Phase::Reading && level() == 1u && app.ScriptLevelRead().target == 3u);
    CHECK(app.RebindDevice(device2.Value().Get()));
    CHECK(app.ActiveWorldKey() == old && phase() == Phase::Reading);
    CHECK(complete(ErrorCode::Ok, {data3, sizeof(data3)}) && phase() == Phase::Ready && level() == 1u);
    CHECK(tick() && phase() == Phase::Applied && level() == 3u && app.ActiveWorldKey() != old);
    CHECK(request(1u) && app.CancelAsyncRead(count.ticket) && phase() == Phase::Canceled);
    (void)complete(ErrorCode::Ok, {data1, sizeof(data1)});
    CHECK(tick() && phase() == Phase::Canceled && level() == 3u);
    CHECK(request(2u) && phase() == Phase::Reading);
    auto prior = count.ticket;
    CHECK(app.Restart() && phase() == Phase::Canceled);
    (void)app.CompleteAsyncRead(prior, ErrorCode::Ok, {data2, sizeof(data2)});
    CHECK(tick() && level() == 3u && count.cancels == 3u);
    auto frame = [&]() {
        bool ok = app.AdvanceFrame(1.0 / 60.0).IsOk();
        device2.Value()->CompleteAllSubmissions();
        return ok;
    };
    auto opening = app.PushUiWindow("actions", R"rml(<rml><head><title>Pause</title><style>
        body { width:640px; height:360px; margin:0px; }
        button { position:absolute; top:10px; width:80px; height:50px; }
        </style></head><body data-model="menu">
        <button id="go" style="left:10px" data-event-click="paused_ui_next_sector(1)">Next</button>
        </body></rml>)rml",
                                    UiLayerMode::Modal);
    if (!opening)
        printf("Push fault %d %.*s\n", int(opening.Code()), int(opening.GetError().message.Size()),
               opening.GetError().message.Data());
    CHECK(opening);
    app.SetPaused(true);
    CHECK(frame() && app.IsPaused());
    uint64_t time = 9000000u;
    auto click = [&]() {
        host.next = 2u;
        host.scene = original[1].sceneName;
        host.open = true;
        CHECK(app.FeedPointerMove(40.f, 32.f, 1u, ++time));
        CHECK(app.FeedPointerButton(MouseLeft, true, 40.f, 32.f, 1u, ++time));
        CHECK(app.FeedPointerButton(MouseLeft, false, 40.f, 32.f, 1u, ++time));
        return frame();
    };
    const auto tickBefore = app.Snapshot().simTick;
    const auto attempts = count.submits;
    using Mix = decltype(host.mix);
    host.switchFirst = true;
    host.mix = Mix::Vfx;
    CHECK(!click() && count.submits == attempts && app.IsPaused() && level() == 3u);
    host.mix = Mix::Presentation;
    CHECK(!click() && count.submits == attempts && app.IsPaused() && level() == 3u);
    host.mix = Mix::None;
    CHECK(click() && phase() == Phase::Reading && app.IsPaused() && count.submits == attempts + 1u);
    CHECK(complete(ErrorCode::IOError, {}) && frame() && app.IsPaused() && phase() == Phase::Failed && level() == 3u);
    CHECK(app.Snapshot().simTick == tickBefore);
    CHECK(click() && phase() == Phase::Reading && app.IsPaused() && count.submits == attempts + 2u);
    CHECK(complete(ErrorCode::Ok, {data2, sizeof(data2)}) && app.IsPaused() && phase() == Phase::Ready &&
          level() == 3u);
    CHECK(frame() && !app.IsPaused() && phase() == Phase::Applied && level() == 2u);
    printf("pause fail and single-click retry passed, level=%u\n", level());
    count.sync = &app;
    CHECK(request(1u) && phase() == Phase::Ready && level() == 2u);
    CHECK(tick() && phase() == Phase::Applied && level() == 1u);
    count.sync = nullptr;
    CHECK(request(2u) && phase() == Phase::Reading);
    auto previous = count.ticket;
    app.SetAsyncReadProducerHooks(producer);
    CHECK(phase() == Phase::Reading);
    app.SetAsyncReadProducerHooks({});
    CHECK(phase() == Phase::Canceled && count.cancels == 4u);
    (void)app.CompleteAsyncRead(previous, ErrorCode::Ok, {data2, sizeof(data2)});
    CHECK(tick() && level() == 1u);
    CHECK(request(2u) && phase() == Phase::Failed && app.ScriptLevelRead().error == ErrorCode::UnsupportedPlatform);
    app.SetAsyncReadProducerHooks(producer);
    CHECK(tick() && level() == 1u);
    host.next = 99u;
    host.scene = "not_declared";
    host.open = true;
    CHECK(tick() && level() == 1u && phase() == Phase::Failed && app.ScriptLevelRead().error == ErrorCode::NotFound);
    host.failReset = true;
    CHECK(request(2u) && complete(ErrorCode::Ok, {data2, sizeof(data2)}) && phase() == Phase::Ready);
    CHECK(tick() && phase() == Phase::Failed && level() == 1u);
    CHECK(tick() && level() == 1u);
    CHECK(request(1u) && phase() == Phase::Reading);
    const auto last = count.ticket;
    app.Shutdown();
    CHECK(count.cancels == 5u && phase() == Phase::Disabled &&
          !app.CompleteAsyncRead(last, ErrorCode::Ok, {data1, sizeof(data1)}));
    cfg.scriptLevelAssets = {};
    CHECK(app.Initialize(cfg));
    app.SetAsyncReadProducerHooks(producer);
    CHECK(invalidScenes());
    const auto requests = count.submits;
    CHECK(request(2u) && level() == 2u && count.submits == requests && phase() == Phase::Disabled);
    app.Shutdown();
    printf("PASS mapped and legacy %u submits %u cancels\n", count.submits, count.cancels);
    // A mapped request publishes only after the active world's entire step commits.
    // Check both orders against immediate switches and restart, which still replace that step.
    const auto score = [&]() -> int64_t {
        const auto snapshot = app.ExportWorldSnapshot();
        for (uint32_t i = 0; i < snapshot.scriptFieldCount; ++i) {
            if (snapshot.scriptFields[i].fieldId == 101u) return snapshot.scriptFields[i].value;
        }
        return 0;
    };
    cfg.scriptLevelAssets = {original, 3u};
    for (int mode = 0; mode < 2; ++mode) {
        if (mode == 1) cfg.scriptLevelAssets = {};
        CHECK(app.Initialize(cfg));
        CHECK(app.LoadVfxEmitterJson(R"({
            "schema":1, "name":"level_hit", "emitterId":404, "maxParticles":24,
            "localSpace":false, "simMode":"cpu_only", "dimensionMode":2, "seed":777111, "streamId":5,
            "attributes":["position","velocity","color","age","lifetime","size"],
            "spawnRate":0.0, "lifetimeMin":0.2, "lifetimeMax":0.4, "initShape":{"kind":"circle","radius":4.0},
            "outputs":[{"type":"canvas_quad","canvasTarget":"world","textureKey":"particle","blendMode":"alpha"}]
        })"));
        app.SetAsyncReadProducerHooks(producer);
        const auto world = app.ActiveWorldKey();
        const auto before = count.submits;
        const Mix cases[] = {Mix::Vfx, Mix::Presentation, Mix::Both};
        int64_t expected = 0;
        uint32_t reads = before;
        for (int order = 0; order < 2; ++order) {
            host.switchFirst = order != 0;
            for (Mix value : cases) {
                host.mix = value;
                host.restart = true;
                CHECK(!request(2u) && count.submits == reads && score() == expected);
                host.restart = false;
                if (mode == 1) {
                    CHECK(!request(2u) && count.submits == reads && app.ActiveWorldKey() == world && score() == 0);
                    continue;
                }
                host.duplicate = true;
                CHECK(!request(2u) && count.submits == reads && score() == expected);
                host.duplicate = false;
                rejectStep = true;
                CHECK(!request(2u) && count.submits == reads && score() == expected);
                rejectStep = false;
                CHECK(request(2u) && phase() == Phase::Reading);
                ++reads;
                CHECK(count.submits == reads && score() == expected + 10);
                CHECK(complete(ErrorCode::NotFound, {}) && phase() == Phase::Failed);
                CHECK(request(2u) && count.submits == reads && score() == expected + 20);
                CHECK(tick() && app.ActiveWorldKey() == world && level() == 1u);
                expected += 20;
            }
        }
        if (mode == 0) {
            CHECK(request(2u) && score() == 130 && count.submits == before + 7u);
            CHECK(complete(ErrorCode::Ok, {data2, sizeof(data2)}) && phase() == Phase::Ready && score() == 130);
            CHECK(tick() && app.ActiveWorldKey() != world && level() == 2u && score() == 0);
            printf("PASS deferred switch in both orders, 6 failures, 7 reads, 130 points reset on switch\n");
        }
        host.mix = Mix::None;
        app.Shutdown();
    }
    // A newly initialized app can be given the previous session ID.
    // A delayed producer must not complete or cancel the first read in the new app.
    cfg.scriptLevelAssets = {original, 3u};
    for (int mode = 0; mode < 2; ++mode) {
        cfg.buildId = mode == 0 ? StringView("fixed") : StringView();
        cfg.sessionId = mode == 0 ? 1002u : 0u;
        CHECK(app.Initialize(cfg));
        app.SetAsyncReadProducerHooks(producer);
        CHECK(request(2u) && phase() == Phase::Reading);
        const RuntimeAsyncReadTicket stale = count.ticket;
        app.Shutdown();
        cfg.buildId = "fixed";
        cfg.sessionId = stale.session;
        CHECK(app.Initialize(cfg));
        app.SetAsyncReadProducerHooks(producer);
        CHECK(request(2u) && phase() == Phase::Reading);
        CHECK(!app.CancelAsyncRead(stale));
        CHECK(!app.CompleteAsyncRead(stale, ErrorCode::NotFound, {}));
        app.PumpAsyncReads();
        CHECK(phase() == Phase::Reading && level() == 1u);
        CHECK(complete(ErrorCode::Ok, {data2, sizeof(data2)}) && tick() && level() == 2u);
        app.Shutdown();
    }
    return true;
}
} // namespace level_test

namespace wave10_input {

bool ApproxEq(float a, float b, float eps = 1e-3f) noexcept {
    const float diff = a - b;
    return diff >= -eps && diff <= eps;
}

bool LiveRebindAndRollbackDuringHeldKeys(HeapAllocator& heap) noexcept {
    using namespace nova::input;
    static constexpr ActionDef actions[] = {
        {kActionMove, ActionValueType::Axis2D, AggregateMode::SumClamp, 0u},
        {kActionJump, ActionValueType::Button, AggregateMode::MaxMagnitude, 4u},
        {kActionPrimary, ActionValueType::Button, AggregateMode::MaxMagnitude, 2u},
        {kActionSecondary, ActionValueType::Button, AggregateMode::MaxMagnitude, 2u},
    };
    static constexpr InputBinding bindings[] = {
        {101u, kActionMove, DeviceKind::Keyboard, KeyD, KeyA, KeyW, KeyS},
        {103u, kActionJump, DeviceKind::Keyboard, KeySpace},
        {104u, kActionPrimary, DeviceKind::Keyboard, KeyJ},
        {107u, kActionSecondary, DeviceKind::Keyboard, KeyK},
    };
    InputSystem2D io;
    CHECK(io.BeginRebind().Code() == ErrorCode::InvalidState);

    InputSystemConfig cfg{};
    cfg.allocator = heap.Context();
    cfg.customActions = {actions, 4u};
    cfg.customBindings = {bindings, 4u};
    cfg.mappingPolicy = InputMappingPolicy::ExplicitRequired;
    CHECK(io.Initialize(cfg));
    CHECK(io.BindingCode(103u) == KeySpace && io.BindingCode(104u) == KeyJ && io.BindingCode(107u) == KeyK);

    // Hold Jump (Space) and Primary (J) across tick 1.
    CHECK(io.FeedKey(KeySpace, true, false, 1000u));
    CHECK(io.FeedKey(KeyJ, true, false, 1100u));
    auto f1 = io.PumpAndStep(1u);
    CHECK(f1 && f1.Value()->Find(kActionJump)->held && f1.Value()->Find(kActionJump)->justPressed);
    CHECK(f1.Value()->Find(kActionPrimary)->held && f1.Value()->Find(kActionPrimary)->justPressed);

    // Transactional rebind while keys are held: Reject on collision, Swap, then Rollback.
    CHECK(io.BeginRebind() && io.IsRebindTransactionActive());
    RebindChange collide{};
    collide.stableBindingId = 103u;
    collide.primaryCode = KeyJ;
    CHECK(io.StageRebind(collide, RebindConflictPolicy::Reject).Code() == ErrorCode::AlreadyExists);
    CHECK(io.IsRebindTransactionActive());

    auto swapped = io.StageRebind(collide, RebindConflictPolicy::Swap);
    CHECK(swapped && swapped.Value().swapped && swapped.Value().conflictingBindingId == 104u);
    // Uncommitted swap must not alter active router bindings yet.
    CHECK(io.BindingCode(103u) == KeySpace && io.BindingCode(104u) == KeyJ);

    io.RollbackRebind();
    CHECK(!io.IsRebindTransactionActive());
    CHECK(io.BindingCode(103u) == KeySpace && io.BindingCode(104u) == KeyJ);

    // Held keys stay cleanly held on tick 2 with zero phantom press/release edges after rollback.
    auto f2 = io.PumpAndStep(2u);
    CHECK(f2 && f2.Value()->Find(kActionJump)->held && !f2.Value()->Find(kActionJump)->justPressed &&
          !f2.Value()->Find(kActionJump)->justReleased);
    CHECK(f2.Value()->Find(kActionPrimary)->held && !f2.Value()->Find(kActionPrimary)->justPressed &&
          !f2.Value()->Find(kActionPrimary)->justReleased);

    // Live CommitRebind while Space & J are held: rebind Jump Space -> Z, keep Primary on J.
    CHECK(io.BeginRebind());
    RebindChange toZ{};
    toZ.stableBindingId = 103u;
    toZ.primaryCode = KeyZ;
    auto stagedZ = io.StageRebind(toZ, RebindConflictPolicy::Reject);
    CHECK(stagedZ && !stagedZ.Value().swapped && !stagedZ.Value().overwritten);
    CHECK(io.CommitRebind() && !io.IsRebindTransactionActive());
    CHECK(io.BindingCode(103u) == KeyZ && io.BindingCode(104u) == KeyJ);

    // Rebound Jump is cleanly released; untouched Primary remains held without re-triggering.
    auto f3 = io.PumpAndStep(3u);
    CHECK(f3 && !f3.Value()->Find(kActionJump)->held);
    CHECK(f3.Value()->Find(kActionPrimary)->held && !f3.Value()->Find(kActionPrimary)->justPressed);

    // Releasing old Space causes no phantom Jump; pressing new Z triggers Jump.
    CHECK(io.FeedKey(KeySpace, false, false, 2000u));
    auto f4 = io.PumpAndStep(4u);
    CHECK(f4 && !f4.Value()->Find(kActionJump)->held && !f4.Value()->Find(kActionJump)->justPressed);
    CHECK(io.FeedKey(KeyZ, true, false, 2100u));
    auto f5 = io.PumpAndStep(5u);
    CHECK(f5 && f5.Value()->Find(kActionJump)->held && f5.Value()->Find(kActionJump)->justPressed);

    // Overwrite policy clears conflicting binding cleanly.
    CHECK(io.BeginRebind());
    RebindChange overwrite{};
    overwrite.stableBindingId = 107u;
    overwrite.primaryCode = KeyJ;
    auto ow = io.StageRebind(overwrite, RebindConflictPolicy::Overwrite);
    CHECK(ow && ow.Value().overwritten && ow.Value().conflictingBindingId == 104u);
    CHECK(io.CommitRebind());
    CHECK(io.BindingCode(107u) == KeyJ && io.BindingCode(104u) == 0u);

    // Rebind must be rejected while a fixed-step candidate is open.
    CHECK(io.BeginStep(6u));
    CHECK(io.BeginRebind().Code() == ErrorCode::InvalidState);
    CHECK(io.CommitStep(6u));

    io.Shutdown();
    return true;
}

bool NamedProfileSwitching(HeapAllocator& heap) noexcept {
    using namespace nova::input;
    static constexpr ActionDef actions[] = {
        {kActionJump, ActionValueType::Button, AggregateMode::MaxMagnitude, 2u},
        {kActionPrimary, ActionValueType::Button, AggregateMode::MaxMagnitude, 2u},
        {kActionSecondary, ActionValueType::Button, AggregateMode::MaxMagnitude, 2u},
    };
    static constexpr InputBinding profileDefault[] = {
        {103u, kActionJump, DeviceKind::Keyboard, KeySpace},
        {104u, kActionPrimary, DeviceKind::Keyboard, KeyJ},
        {107u, kActionSecondary, DeviceKind::Keyboard, KeyK},
    };
    static constexpr InputBinding profileSouthpaw[] = {
        {103u, kActionJump, DeviceKind::Keyboard, KeyEnter},
        {104u, kActionPrimary, DeviceKind::Keyboard, KeyZ},
        {107u, kActionSecondary, DeviceKind::Keyboard, KeyK},
    };
    InputSystem2D io;
    InputSystemConfig cfg{};
    cfg.allocator = heap.Context();
    cfg.customActions = {actions, 3u};
    cfg.customBindings = {profileDefault, 3u};
    cfg.mappingPolicy = InputMappingPolicy::ExplicitRequired;
    CHECK(io.Initialize(cfg));

    CHECK(io.ProfileCount() == 0u && io.ActiveProfile().IsEmpty());
    CHECK(io.RegisterProfile(StringView("default"), {profileDefault, 3u}));
    CHECK(io.RegisterProfile(StringView("southpaw"), {profileSouthpaw, 3u}));
    CHECK(io.RegisterProfile(StringView("default"), {profileDefault, 3u}).Code() == ErrorCode::DuplicateKey);
    CHECK(io.RegisterProfile(StringView(""), {profileDefault, 3u}).Code() == ErrorCode::InvalidArgument);
    CHECK(io.ProfileCount() == 2u && io.HasProfile(StringView("default")) && io.HasProfile(StringView("southpaw")));

    CHECK(io.SwitchProfile(StringView("default")));
    CHECK(io.ActiveProfile() == StringView("default"));
    CHECK(io.FeedKey(KeySpace, true, false, 1000u) && io.FeedKey(KeyK, true, false, 1050u));
    auto f1 = io.PumpAndStep(1u);
    CHECK(f1 && f1.Value()->Find(kActionJump)->held && f1.Value()->Find(kActionSecondary)->held);

    // Switch profile while Space (changed) and K (unchanged) are held.
    CHECK(io.SwitchProfile(StringView("southpaw")));
    CHECK(io.ActiveProfile() == StringView("southpaw"));
    CHECK(io.BindingCode(103u) == KeyEnter && io.BindingCode(104u) == KeyZ && io.BindingCode(107u) == KeyK);

    auto f2 = io.PumpAndStep(2u);
    CHECK(f2 && !f2.Value()->Find(kActionJump)->held);
    CHECK(f2.Value()->Find(kActionSecondary)->held && !f2.Value()->Find(kActionSecondary)->justPressed);

    // Old Jump key release does not fire; new Enter key fires Jump.
    CHECK(io.FeedKey(KeySpace, false, false, 1200u));
    CHECK(io.FeedKey(KeyEnter, true, false, 1300u));
    auto f3 = io.PumpAndStep(3u);
    CHECK(f3 && f3.Value()->Find(kActionJump)->held && f3.Value()->Find(kActionJump)->justPressed);

    CHECK(io.UnregisterProfile(StringView("default")) && io.ProfileCount() == 1u &&
          !io.HasProfile(StringView("default")));
    CHECK(io.UnregisterProfile(StringView("southpaw")) && io.ProfileCount() == 0u && io.ActiveProfile().IsEmpty());
    CHECK(io.SwitchProfile(StringView("southpaw")).Code() == ErrorCode::NotFound);

    io.Shutdown();
    return true;
}

bool InputBufferOneShotAndWorldSwitchClearing(HeapAllocator& heap) noexcept {
    using namespace nova::input;
    // Part A: Standalone InputSystem2D buffer recording on commit, rollback restoration, one-shot consume,
    // coyote window, tick expiry, and EnterWorld clearing.
    {
        InputSystem2D io;
        InputSystemConfig cfg{};
        cfg.allocator = heap.Context();
        cfg.inputBufferConfig = ActionInputBufferConfig{150000000ULL, 6u};
        cfg.stepDurationNs = 16666667ULL;
        CHECK(io.Initialize(cfg));

        CHECK(io.FeedKey(KeySpace, true, false, 1000u));
        CHECK(io.BeginStep(1u));
        // Uncommitted step must not record into ActionInputBuffer yet.
        CHECK(!io.HasBufferedAction(kActionJump) && io.InputBuffer().ActiveCount() == 0u);
        CHECK(io.RollbackStep(1u));
        CHECK(!io.HasBufferedAction(kActionJump) && io.InputBuffer().ActiveCount() == 0u);

        // Retry and commit records exactly once.
        CHECK(io.BeginStep(1u) && io.CommitStep(1u));
        CHECK(io.HasBufferedAction(kActionJump) && io.InputBuffer().ActiveCount() == 1u);

        // Consuming during an open candidate that rolls back must restore the buffered entry for retry.
        CHECK(io.BeginStep(2u));
        BufferedActionEntry entry{};
        CHECK(io.ConsumeBufferedAction(kActionJump, &entry));
        CHECK(entry.actionId == kActionJump && entry.tick == 1u && entry.consumed);
        CHECK(!io.ConsumeBufferedAction(kActionJump)); // One-shot!
        CHECK(io.RollbackStep(2u));
        // Retry must be able to consume the restored entry once and only once.
        CHECK(io.BeginStep(2u));
        CHECK(io.HasBufferedAction(kActionJump));
        CHECK(io.ConsumeBufferedAction(kActionJump, &entry));
        CHECK(!io.ConsumeBufferedAction(kActionJump));
        CHECK(io.CommitStep(2u));
        CHECK(!io.HasBufferedAction(kActionJump) && io.InputBuffer().ActiveCount() == 0u);

        // Coyote window consumption (respects both buffer window and coyote eligibility window).
        CHECK(io.FeedKey(KeyJ, true, false, 2000u) && io.PumpAndStep(3u));
        const uint64_t ts3 = io.LastCommittedStepTimestampNs();
        CHECK(ts3 == 3u * 16666667ULL);
        CHECK(!io.ConsumeWithCoyoteWindow(kActionPrimary, ts3 + 50000000ULL, 100000000ULL,
                                          ts3 > 120000000ULL ? ts3 - 120000000ULL : 0u, 20000000ULL));
        CHECK(io.HasBufferedActionNs(kActionPrimary, ts3 + 50000000ULL, 100000000ULL));
        CHECK(io.ConsumeWithCoyoteWindow(kActionPrimary, ts3 + 50000000ULL, 100000000ULL, ts3, 100000000ULL, &entry));
        CHECK(entry.actionId == kActionPrimary && entry.tick == 3u);
        CHECK(!io.ConsumeWithCoyoteWindow(kActionPrimary, ts3 + 50000000ULL, 100000000ULL, ts3, 100000000ULL));

        // Window expiration by tick (windowTicks = 6: recorded on tick 4, valid through tick 9, expired at tick 10).
        CHECK(io.FeedKey(KeyK, true, false, 3000u) && io.PumpAndStep(4u));
        CHECK(io.HasBufferedAction(kActionSecondary));
        for (uint64_t t = 5u; t <= 9u; ++t) {
            CHECK(io.PumpAndStep(t));
            CHECK(io.HasBufferedAction(kActionSecondary));
        }
        CHECK(io.PumpAndStep(10u));
        CHECK(!io.HasBufferedAction(kActionSecondary) && !io.ConsumeBufferedAction(kActionSecondary));

        // EnterWorld clears all stale buffered actions (active and unpruned) so they never leak across levels.
        CHECK(io.FeedKey(KeySpace, false, false, 4000u) && io.PumpAndStep(11u));
        CHECK(io.FeedKey(KeySpace, true, false, 4100u) && io.PumpAndStep(12u));
        CHECK(io.HasBufferedAction(kActionJump) && io.InputBuffer().ActiveCount() == 2u);
        io.EnterWorld(2u);
        CHECK(!io.HasBufferedAction(kActionJump) && io.InputBuffer().ActiveCount() == 0u);
        io.Shutdown();
    }

    // Part B: Runtime2DApp LoadLevel & Restart clear ActionInputBuffer across world transitions.
    {
        rhi::DeviceDesc desc{};
        desc.backend = rhi::BackendType::Null;
        desc.uploadRingBytes = 4u * 1024u * 1024u;
        auto device = rhi::NullDevice::Create(heap.Context(), desc);
        CHECK(device);
        auto& dev = *device.Value();
        Runtime2DApp app;
        ProjectConfig cfg{};
        cfg.allocator = heap.Context();
        cfg.device = &dev;
        cfg.gameId = "input_buf_world";
        cfg.buildId = "c14-w10-buf";
        cfg.sessionId = 4101u;
        test::UseArena(cfg);
        cfg.enableUi = true;
        CHECK(app.Initialize(cfg));
        const auto tick = [&]() {
            const auto r = app.StepFixedTicks(1u);
            dev.CompleteAllSubmissions();
            return r.IsOk();
        };
        CHECK(tick());
        CHECK(app.FeedKey(KeySpace, true, false, 1000u) && tick());
        CHECK(app.Input()->HasBufferedAction(kActionJump));
        CHECK(app.LoadLevel(2u, "stage_02"));
        CHECK(!app.Input()->HasBufferedAction(kActionJump) && app.Input()->InputBuffer().ActiveCount() == 0u);

        CHECK(app.FeedKey(KeySpace, false, false, 2000u) && tick());
        CHECK(app.FeedKey(KeySpace, true, false, 2100u) && tick());
        CHECK(app.Input()->HasBufferedAction(kActionJump));
        CHECK(app.Restart());
        CHECK(!app.Input()->HasBufferedAction(kActionJump) && app.Input()->InputBuffer().ActiveCount() == 0u);

        app.Shutdown();
        CHECK(dev.WaitIdle() && dev.Stats().liveResources == 0u);
    }
    return true;
}

bool ComboChordMatchingAndModalClearing(HeapAllocator& heap) noexcept {
    using namespace nova::input;
    constexpr ComboId kComboDash = 501u;
    constexpr ComboId kComboBurst = 502u;

    // Part A: Standalone InputSystem2D sequence + chord matching, rollback safety, modal & world-switch clearing.
    {
        InputSystem2D io;
        InputSystemConfig cfg{};
        cfg.allocator = heap.Context();
        cfg.stepDurationNs = 16666667ULL;
        CHECK(io.Initialize(cfg));

        ComboPattern seq{};
        seq.comboId = kComboDash;
        seq.kind = ComboKind::Sequence;
        seq.stepCount = 2u;
        seq.steps[0] = kActionPrimary;
        seq.steps[1] = kActionJump;
        seq.maxStepGapNs = 100000000ULL;
        seq.maxTotalWindowNs = 250000000ULL;
        seq.priority = 10;
        CHECK(io.RegisterComboPattern(seq));

        ComboPattern chord{};
        chord.comboId = kComboBurst;
        chord.kind = ComboKind::Chord;
        chord.stepCount = 2u;
        chord.steps[0] = kActionPrimary;
        chord.steps[1] = kActionSecondary;
        chord.maxStepGapNs = 100000000ULL;
        chord.priority = 20;
        CHECK(io.RegisterComboPattern(chord));
        CHECK(io.ComboPatternCount() == 2u && io.HasComboPattern(kComboDash) && io.HasComboPattern(kComboBurst));

        // Sequence match with rollback check on the triggering step.
        CHECK(io.FeedKey(KeyJ, true, false, 1000u) && io.PumpAndStep(1u));
        CHECK(io.LastComboMatches().IsEmpty());

        CHECK(io.FeedKey(KeySpace, true, false, 2000u));
        CHECK(io.BeginStep(2u));
        CHECK(io.LastComboMatches().IsEmpty());
        CHECK(io.RollbackStep(2u));
        CHECK(io.LastComboMatches().IsEmpty());
        CHECK(io.BeginStep(2u) && io.CommitStep(2u));
        CHECK(io.HasComboMatch(kComboDash) && io.LastComboMatches().Size() == 1u);
        CHECK(io.LastComboMatches()[0].tick == 2u && io.LastComboMatches()[0].kind == ComboKind::Sequence);

        // Next idle tick clears transient step matches.
        CHECK(io.FeedKey(KeyJ, false, false, 3000u) && io.FeedKey(KeySpace, false, false, 3100u));
        CHECK(io.PumpAndStep(3u) && io.LastComboMatches().IsEmpty());

        // Simultaneous chord match triggers once and does not re-fire while held.
        CHECK(io.FeedKey(KeyJ, true, false, 4000u) && io.FeedKey(KeyK, true, false, 4050u));
        CHECK(io.PumpAndStep(4u));
        CHECK(io.HasComboMatch(kComboBurst) && io.LastComboMatches()[0].kind == ComboKind::Chord);
        CHECK(io.PumpAndStep(5u) && !io.HasComboMatch(kComboBurst));
        CHECK(io.FeedKey(KeyJ, false, false, 5000u) && io.FeedKey(KeyK, false, false, 5050u) && io.PumpAndStep(6u));

        // Modal barrier clears in-progress combo state while retaining registered patterns.
        CHECK(io.FeedKey(KeyJ, true, false, 6000u) && io.PumpAndStep(7u));
        io.SetModalKeyBarrier(true);
        io.Router().SetModalBarrier(true);
        CHECK(io.LastComboMatches().IsEmpty() && io.InputBuffer().ActiveCount() == 0u);
        io.SetModalKeyBarrier(false);
        io.Router().SetModalBarrier(false);
        CHECK(io.FeedKey(KeyJ, false, false, 6500u) && io.FeedKey(KeySpace, true, false, 6600u));
        CHECK(io.PumpAndStep(8u) && !io.HasComboMatch(kComboDash));
        CHECK(io.ComboPatternCount() == 2u);

        // World switch clears in-progress combo state while retaining registered patterns.
        CHECK(io.FeedKey(KeySpace, false, false, 7000u) && io.PumpAndStep(9u));
        CHECK(io.FeedKey(KeyJ, true, false, 7100u) && io.PumpAndStep(10u));
        io.EnterWorld(2u);
        CHECK(io.FeedKey(KeyJ, false, false, 7200u) && io.FeedKey(KeySpace, true, false, 7300u));
        CHECK(io.PumpAndStep(11u) && !io.HasComboMatch(kComboDash));
        CHECK(io.ComboPatternCount() == 2u);

        // Fresh sequence after world switch still matches cleanly.
        CHECK(io.FeedKey(KeySpace, false, false, 8000u) && io.PumpAndStep(12u));
        CHECK(io.FeedKey(KeyJ, true, false, 8100u) && io.PumpAndStep(13u));
        CHECK(io.FeedKey(KeySpace, true, false, 8200u) && io.PumpAndStep(14u));
        CHECK(io.HasComboMatch(kComboDash));

        CHECK(io.UnregisterComboPattern(kComboDash) && !io.HasComboPattern(kComboDash) &&
              io.ComboPatternCount() == 1u);
        io.Shutdown();
    }

    // Part B: Runtime2DApp modal push clears buffered actions & combo state via OnModalBarrierChanged.
    {
        rhi::DeviceDesc desc{};
        desc.backend = rhi::BackendType::Null;
        desc.uploadRingBytes = 4u * 1024u * 1024u;
        auto device = rhi::NullDevice::Create(heap.Context(), desc);
        CHECK(device);
        auto& dev = *device.Value();
        Runtime2DApp app;
        ProjectConfig cfg{};
        cfg.allocator = heap.Context();
        cfg.device = &dev;
        cfg.gameId = "input_modal_clear";
        cfg.buildId = "c14-w10-modal";
        cfg.sessionId = 4102u;
        test::UseArena(cfg);
        cfg.enableUi = true;
        CHECK(app.Initialize(cfg));
        const auto tick = [&]() {
            const auto r = app.StepFixedTicks(1u);
            dev.CompleteAllSubmissions();
            return r.IsOk();
        };
        CHECK(tick());
        CHECK(app.FeedKey(KeySpace, true, false, 1000u) && tick());
        CHECK(app.Input()->HasBufferedAction(kActionJump) && app.Input()->InputBuffer().ActiveCount() == 1u);
        CHECK(app.PushUiWindow("modal_clear", "<rml><head><title>M</title></head><body>M</body></rml>",
                               UiLayerMode::Modal));
        CHECK(!app.Input()->HasBufferedAction(kActionJump) && app.Input()->InputBuffer().ActiveCount() == 0u);
        CHECK(app.Input()->LastComboMatches().IsEmpty());
        CHECK(app.PopUiWindow() && tick());
        app.Shutdown();
        CHECK(dev.WaitIdle() && dev.Stats().liveResources == 0u);
    }
    return true;
}

bool AnalogStickShapingAndSnapshotRouting(HeapAllocator& heap) noexcept {
    using namespace nova::input;
    constexpr uint32_t kLeftStickCode = 10u;
    constexpr uint32_t kTriggerCode = 11u;
    static constexpr ActionDef actions[] = {
        {kActionMove, ActionValueType::Axis2D, AggregateMode::SumClamp, 0u},
        {kActionPrimary, ActionValueType::Axis1D, AggregateMode::MaxMagnitude, 0u},
    };
    static constexpr InputBinding bindings[] = {
        {201u, kActionMove, DeviceKind::Gamepad, kLeftStickCode},
        {202u, kActionPrimary, DeviceKind::Gamepad, kTriggerCode},
    };

    InputSystem2D io;
    InputSystemConfig cfg{};
    cfg.allocator = heap.Context();
    cfg.customActions = {actions, 2u};
    cfg.customBindings = {bindings, 2u};
    cfg.mappingPolicy = InputMappingPolicy::ExplicitRequired;
    CHECK(io.Initialize(cfg));

    auto pad = io.ConnectGamepad(100u);
    CHECK(pad);

    // Invalid configs fail closed without altering current config.
    AnalogStickConfig bad{};
    bad.innerDeadzone = 0.9f;
    bad.outerThreshold = 0.5f;
    CHECK(io.SetAnalogStickConfig(bad).Code() == ErrorCode::InvalidArgument);
    bad = AnalogStickConfig{};
    bad.responseGamma = 0.5f;
    CHECK(io.SetAnalogStickConfig(bad).Code() == ErrorCode::InvalidArgument);

    AnalogStickConfig stickCfg{};
    stickCfg.innerDeadzone = 0.20f;
    stickCfg.outerThreshold = 0.90f;
    stickCfg.axialDeadzone = 0.0f;
    stickCfg.responseGamma = 2.0f;
    stickCfg.axialSnap = false;
    stickCfg.clampToUnitCircle = true;
    CHECK(io.SetAnalogStickConfig(stickCfg));

    // Sub-deadzone stick noise zeroes cleanly before entering ActionFrame / SimulationInput.
    CHECK(io.FeedGamepadStick(pad.Value(), kLeftStickCode, 0.10f, 0.10f, 200u));
    auto f1 = io.PumpAndStep(1u);
    CHECK(f1);
    const SimulationInput sim1 = io.BuildSimulationInput(1u, 1.0f / 60.0f);
    CHECK(ApproxEq(sim1.move.x, 0.0f) && ApproxEq(sim1.move.y, 0.0f));
    CHECK(ApproxEq(f1.Value()->Find(kActionMove)->Value().x, 0.0f));

    // Mid-deflection applies deadzone remap + gamma=2.0: (0.55 - 0.20) / (0.90 - 0.20) = 0.5 -> 0.5^2 = 0.25.
    CHECK(io.FeedGamepadAxis(pad.Value(), kLeftStickCode, 0.55f, 0.0f, 300u));
    auto f2 = io.PumpAndStep(2u);
    CHECK(f2);
    const SimulationInput sim2 = io.BuildSimulationInput(2u, 1.0f / 60.0f);
    CHECK(ApproxEq(sim2.move.x, 0.25f) && ApproxEq(sim2.move.y, 0.0f));
    CHECK(ApproxEq(f2.Value()->Find(kActionMove)->Value().x, 0.25f));

    // Oversaturated diagonal is normalized onto the unit circle (never > 1.0 magnitude).
    CHECK(io.FeedGamepadStick(pad.Value(), kLeftStickCode, 0.95f, 0.95f, 400u));
    auto f3 = io.PumpAndStep(3u);
    CHECK(f3);
    const SimulationInput sim3 = io.BuildSimulationInput(3u, 1.0f / 60.0f);
    CHECK(ApproxEq(sim3.move.x, 0.70710678f) && ApproxEq(sim3.move.y, 0.70710678f));

    // Non-finite input is rejected fail-closed without corrupting router state.
    const uint32_t nanBits = 0x7FC00000u;
    const uint32_t infBits = 0x7F800000u;
    float nanVal = 0.0f;
    float infVal = 0.0f;
    memcpy(&nanVal, &nanBits, sizeof(nanVal));
    memcpy(&infVal, &infBits, sizeof(infVal));
    CHECK(io.FeedGamepadStick(pad.Value(), kLeftStickCode, nanVal, 0.0f, 500u).Code() == ErrorCode::InvalidArgument);
    CHECK(io.FeedGamepadAxis(pad.Value(), kLeftStickCode, 0.0f, infVal, 510u).Code() == ErrorCode::InvalidArgument);
    CHECK(!io.ShapeAnalogStick(Vec2(nanVal, 0.0f)).valid);
    CHECK(!io.ShapeAnalogStick(Vec2(0.0f, infVal)).valid);

    // Axial snap zeroes minor off-axis drift cleanly.
    AnalogStickConfig snapCfg{};
    snapCfg.innerDeadzone = 0.15f;
    snapCfg.outerThreshold = 0.90f;
    snapCfg.axialDeadzone = 0.15f;
    snapCfg.responseGamma = 1.0f;
    snapCfg.axialSnap = true;
    CHECK(io.FeedGamepadStick(pad.Value(), kLeftStickCode, 0.92f, 0.10f, snapCfg, 600u));
    auto f4 = io.PumpAndStep(4u);
    CHECK(f4);
    const SimulationInput sim4 = io.BuildSimulationInput(4u, 1.0f / 60.0f);
    CHECK(ApproxEq(sim4.move.x, 1.0f) && ApproxEq(sim4.move.y, 0.0f));

    // 1D trigger axis is NOT subjected to 2D stick inner deadzone (0.10 passes through).
    CHECK(io.FeedGamepadAxis(pad.Value(), kTriggerCode, 0.10f, 0.0f, 700u));
    auto f5 = io.PumpAndStep(5u);
    CHECK(f5 && ApproxEq(f5.Value()->Find(kActionPrimary)->Value().x, 0.10f));

    io.Shutdown();
    return true;
}

bool Core02ComboConsumptionRollbackAndFocusLost(HeapAllocator& heap) noexcept {
    using namespace nova::input;
    constexpr uint64_t kMs = 1000000ULL;
    constexpr ComboId kChordHigh = 6101u;
    constexpr ComboId kChordLow = 6102u;
    constexpr ComboId kSeqLow = 6103u;
    constexpr ComboId kChordTight = 6104u;

    static constexpr ActionDef actions[] = {
        {kActionPrimary, ActionValueType::Button, AggregateMode::MaxMagnitude, 4u},
        {kActionSecondary, ActionValueType::Button, AggregateMode::MaxMagnitude, 4u},
        {kActionJump, ActionValueType::Button, AggregateMode::MaxMagnitude, 4u},
    };
    static constexpr InputBinding bindings[] = {
        {601u, kActionPrimary, DeviceKind::Keyboard, KeyJ},
        {602u, kActionSecondary, DeviceKind::Keyboard, KeyK},
        {603u, kActionJump, DeviceKind::Keyboard, KeySpace},
    };

    // 1. Scenarios (a2, a3, b2): same-step A↓ A↑ B↓ must NOT fire Chord (only Sequence);
    //    same-step A↓@1ms B↓@12ms must NOT bypass maxStepGapNs=10ms; A↓ B↓ A↑ fires once & not on idle.
    {
        InputSystem2D io;
        InputSystemConfig cfg{};
        cfg.allocator = heap.Context();
        cfg.customActions = {actions, 3u};
        cfg.customBindings = {bindings, 3u};
        cfg.mappingPolicy = InputMappingPolicy::ExplicitRequired;
        cfg.stepDurationNs = 16666667ULL;
        CHECK(io.Initialize(cfg));

        ComboPattern chord{};
        chord.comboId = kChordTight;
        chord.kind = ComboKind::Chord;
        chord.stepCount = 2u;
        chord.steps[0] = kActionPrimary;
        chord.steps[1] = kActionSecondary;
        chord.maxStepGapNs = 10u * kMs;
        chord.consumeOnTrigger = true;
        chord.priority = 30;
        CHECK(io.RegisterComboPattern(chord));

        ComboPattern seq{};
        seq.comboId = kSeqLow;
        seq.kind = ComboKind::Sequence;
        seq.stepCount = 2u;
        seq.steps[0] = kActionPrimary;
        seq.steps[1] = kActionSecondary;
        seq.maxStepGapNs = 50u * kMs;
        seq.maxTotalWindowNs = 100u * kMs;
        seq.consumeOnTrigger = false;
        seq.priority = 5;
        CHECK(io.RegisterComboPattern(seq));

        // Same-step A↓ A↑ B↓: Chord MUST NOT fire; Sequence A->B fires once.
        CHECK(io.FeedKey(KeyJ, true, false, 1000u));
        CHECK(io.FeedKey(KeyJ, false, false, 2000u));
        CHECK(io.FeedKey(KeyK, true, false, 3000u));
        CHECK(io.PumpAndStep(1u));
        CHECK(!io.HasComboMatch(kChordTight));
        CHECK(io.HasComboMatch(kSeqLow) && io.LastComboMatches().Size() == 1u);

        // Release K, then same-step A↓@10ms B↓@21ms (11ms > 10ms): Chord MUST NOT fire.
        CHECK(io.FeedKey(KeyK, false, false, 5000u) && io.PumpAndStep(2u));
        CHECK(io.FeedKey(KeyJ, true, false, 10000u));
        CHECK(io.FeedKey(KeyK, true, false, 21000u));
        CHECK(io.PumpAndStep(3u));
        CHECK(!io.HasComboMatch(kChordTight));
        CHECK(io.HasComboMatch(kSeqLow));
        CHECK(io.PumpAndStep(4u) && !io.HasComboMatch(kChordTight));

        // Release both, then same-step A↓@30ms B↓@36ms A↑@37ms (6ms <= 10ms): Chord fires ONCE, idle step = 0.
        CHECK(io.FeedKey(KeyJ, false, false, 25000u) && io.FeedKey(KeyK, false, false, 26000u) && io.PumpAndStep(5u));
        CHECK(io.FeedKey(KeyJ, true, false, 30000u));
        CHECK(io.FeedKey(KeyK, true, false, 36000u));
        CHECK(io.FeedKey(KeyJ, false, false, 37000u));
        CHECK(io.PumpAndStep(6u));
        CHECK(io.HasComboMatch(kChordTight) && io.LastComboMatches().Size() == 1u);
        CHECK(!io.HasComboMatch(kSeqLow)); // Suppressed by consumeOnTrigger=true on high-priority chord!
        CHECK(io.PumpAndStep(7u) && io.LastComboMatches().IsEmpty());

        io.Shutdown();
    }

    // 2. Scenario (c4): consumeOnTrigger=true vs false suppresses/preserves low-priority combos & ActionInputBuffer.
    for (int consumeHigh = 0; consumeHigh < 2; ++consumeHigh) {
        InputSystem2D io;
        InputSystemConfig cfg{};
        cfg.allocator = heap.Context();
        cfg.customActions = {actions, 3u};
        cfg.customBindings = {bindings, 3u};
        cfg.mappingPolicy = InputMappingPolicy::ExplicitRequired;
        cfg.stepDurationNs = 16666667ULL;
        CHECK(io.Initialize(cfg));

        ComboPattern lowSeq{};
        lowSeq.comboId = kSeqLow;
        lowSeq.kind = ComboKind::Sequence;
        lowSeq.stepCount = 2u;
        lowSeq.steps[0] = kActionPrimary;
        lowSeq.steps[1] = kActionSecondary;
        lowSeq.maxStepGapNs = 50u * kMs;
        lowSeq.maxTotalWindowNs = 100u * kMs;
        lowSeq.consumeOnTrigger = false;
        lowSeq.priority = 5;
        CHECK(io.RegisterComboPattern(lowSeq));

        ComboPattern lowChord{};
        lowChord.comboId = kChordLow;
        lowChord.kind = ComboKind::Chord;
        lowChord.stepCount = 2u;
        lowChord.steps[0] = kActionPrimary;
        lowChord.steps[1] = kActionSecondary;
        lowChord.maxStepGapNs = 50u * kMs;
        lowChord.consumeOnTrigger = false;
        lowChord.priority = 10;
        CHECK(io.RegisterComboPattern(lowChord));

        ComboPattern highChord = lowChord;
        highChord.comboId = kChordHigh;
        highChord.consumeOnTrigger = (consumeHigh != 0);
        highChord.priority = 30;
        CHECK(io.RegisterComboPattern(highChord));

        CHECK(io.FeedKey(KeyJ, true, false, 1000u));
        CHECK(io.FeedKey(KeyK, true, false, 2000u));
        CHECK(io.PumpAndStep(1u));
        if (consumeHigh) {
            CHECK(io.LastComboMatches().Size() == 1u && io.LastComboMatches()[0].comboId == kChordHigh);
            CHECK(!io.HasComboMatch(kChordLow) && !io.HasComboMatch(kSeqLow));
            CHECK(!io.HasBufferedAction(kActionPrimary) && !io.HasBufferedAction(kActionSecondary));
            CHECK(!io.ConsumeBuffered(kActionPrimary) && !io.ConsumeBuffered(kActionSecondary));
            CHECK(io.LastConsumedComboActions().Size() == 2u);
        } else {
            CHECK(io.LastComboMatches().Size() == 3u && io.LastComboMatches()[0].comboId == kChordHigh &&
                  io.LastComboMatches()[1].comboId == kChordLow && io.LastComboMatches()[2].comboId == kSeqLow);
            CHECK(io.HasBufferedAction(kActionPrimary) && io.HasBufferedAction(kActionSecondary));
            CHECK(io.ConsumeBuffered(kActionPrimary) && io.ConsumeBuffered(kActionSecondary));
            CHECK(io.LastConsumedComboActions().IsEmpty());
        }
        io.Shutdown();
    }

    // 3. Scenarios (d1, d3, e1): transactional rollback/retry for Chord & Sequence (including candidate probe),
    //    DiscardCandidate rollback, and complete OnFocusLost clearing + immediate recovery without KeyUp.
    {
        InputSystem2D io;
        InputSystemConfig cfg{};
        cfg.allocator = heap.Context();
        cfg.customActions = {actions, 3u};
        cfg.customBindings = {bindings, 3u};
        cfg.mappingPolicy = InputMappingPolicy::ExplicitRequired;
        cfg.stepDurationNs = 16666667ULL;
        CHECK(io.Initialize(cfg));

        ComboPattern chord{};
        chord.comboId = kChordHigh;
        chord.kind = ComboKind::Chord;
        chord.stepCount = 2u;
        chord.steps[0] = kActionPrimary;
        chord.steps[1] = kActionSecondary;
        chord.maxStepGapNs = 50u * kMs;
        chord.consumeOnTrigger = true;
        chord.priority = 30;
        CHECK(io.RegisterComboPattern(chord));

        ComboPattern seq{};
        seq.comboId = kSeqLow;
        seq.kind = ComboKind::Sequence;
        seq.stepCount = 2u;
        seq.steps[0] = kActionPrimary;
        seq.steps[1] = kActionJump;
        seq.maxStepGapNs = 200u * kMs;
        seq.maxTotalWindowNs = 400u * kMs;
        seq.consumeOnTrigger = true;
        seq.priority = 10;
        CHECK(io.RegisterComboPattern(seq));

        // Chord A↓ B↓ A↑ with rollback + retry -> triggers ONCE with triggerSequence=1, idle step = 0.
        CHECK(io.FeedKey(KeyJ, true, false, 1000u));
        CHECK(io.FeedKey(KeyK, true, false, 2000u));
        CHECK(io.FeedKey(KeyJ, false, false, 3000u));
        auto c1 = io.BeginStep(1u);
        CHECK(c1);
        // Simulate candidate-phase direct matcher evaluation before rollback!
        ComboMatch probe[4]{};
        CHECK(io.ComboMatcher().EvaluateFrame(*c1.Value(), 16666667ULL, {probe, 4}) == 1u &&
              probe[0].triggerSequence == 1u);
        CHECK(io.RollbackStep(1u));
        CHECK(io.LastComboMatches().IsEmpty());
        CHECK(io.BeginStep(1u) && io.CommitStep(1u));
        CHECK(io.LastComboMatches().Size() == 1u && io.LastComboMatches()[0].comboId == kChordHigh &&
              io.LastComboMatches()[0].triggerSequence == 1u);
        CHECK(io.PumpAndStep(2u) && io.LastComboMatches().IsEmpty());

        // FocusLost while holding Primary (advances seq Primary->Jump) clears stuck key, buffer, & combo state.
        CHECK(io.FeedKey(KeyK, false, false, 5000u) && io.PumpAndStep(3u));
        CHECK(io.FeedKey(KeyJ, true, false, 6000u) && io.PumpAndStep(4u));
        CHECK(io.IsKeyCurrentlyHeld(KeyJ) && io.HasBufferedAction(kActionPrimary));
        CHECK(io.OnFocusLost(7000u));
        CHECK(!io.IsKeyCurrentlyHeld(KeyJ) && !io.HasBufferedAction(kActionPrimary) &&
              !io.ConsumeBuffered(kActionPrimary) && io.LastComboMatches().IsEmpty());
        auto f5 = io.PumpAndStep(5u);
        CHECK(f5 && f5.Value()->FocusLost() && f5.Value()->Edges().Size() == 1u &&
              f5.Value()->Edges()[0].kind == EdgeKind::Cancel);
        // Pressing Jump alone after focus loss must NOT complete stale Primary->Jump sequence!
        CHECK(io.FeedKey(KeySpace, true, false, 8000u) && io.PumpAndStep(6u));
        CHECK(!io.HasComboMatch(kSeqLow));
        CHECK(io.ConsumeBufferedAction(kActionJump));
        // Pressing Primary directly (without prior KeyUp!) + Jump triggers fresh sequence cleanly!
        CHECK(io.FeedKey(KeySpace, false, false, 9000u) && io.PumpAndStep(7u));
        CHECK(io.FeedKey(KeyJ, true, false, 10000u) && io.PumpAndStep(8u));
        CHECK(io.FeedKey(KeySpace, true, false, 11000u) && io.PumpAndStep(9u));
        CHECK(io.HasComboMatch(kSeqLow) && !io.HasBufferedAction(kActionJump));

        io.Shutdown();
    }

    return true;
}

bool Core01ProjectInputConfigDeadzoneProfilesAnd64BitCombos(HeapAllocator& heap) noexcept {
    using namespace nova::input;
    constexpr uint32_t kLeftStick = 201u;
    constexpr uint32_t kRightStick = 202u;
    constexpr uint32_t kGamepadSouth = 1u;
    constexpr uint32_t kGamepadEast = 2u;
    constexpr uint32_t kGamepadWest = 3u;
    constexpr uint32_t kGamepadRightShoulder = 6u;
    constexpr ActionId kActionAim = 7ull;
    // Exact starter-2d SHA-256 derived 64-bit comboId for "dash_strike" (> UINT32_MAX).
    constexpr ComboId kDashStrikeComboId = UINT64_C(9337575035492887576);
    constexpr ComboId kDashStrikeTruncated32 = static_cast<uint32_t>(kDashStrikeComboId & UINT64_C(0xFFFFFFFF));
    static_assert(kDashStrikeComboId == UINT64_C(0x8195BB05AE1BEC18));
    static_assert(kDashStrikeComboId > UINT64_C(0xFFFFFFFF));

    // Starter-2D actions plus an extra Axis2D action (aim) without per-action override to prove
    // per-action > global > binding > engine default precedence.
    static constexpr ActionDef actions[] = {
        {1ull, ActionValueType::Axis2D, AggregateMode::SumClamp, 0u, 1u},
        {2ull, ActionValueType::Button, AggregateMode::MaxMagnitude, 4u, 1u},
        {3ull, ActionValueType::Button, AggregateMode::MaxMagnitude, 4u, 1u},
        {4ull, ActionValueType::Pointer, AggregateMode::LastChanged, 0u, 1u},
        {101ull, ActionValueType::Button, AggregateMode::MaxMagnitude, 2u, 2u},
        {102ull, ActionValueType::Button, AggregateMode::MaxMagnitude, 2u, 2u},
        {kActionAim, ActionValueType::Axis2D, AggregateMode::SumClamp, 0u, 1u},
    };

    static constexpr AnalogStickConfig kGlobalCal = {0.15f, 0.95f, 0.08f, 1.6f, true, true};
    static constexpr AnalogStickConfig kMoveCal012 = {0.12f, 0.94f, 0.0f, 1.5f, false, true};
    static constexpr AnalogStickConfig kMoveCal032 = {0.32f, 0.94f, 0.0f, 1.5f, false, true};

    // Exact builder-generated bindings (carrying non-default InputBinding::calibration on Axis2D)
    // to prove zero double-deadzone attenuation when shaping runs inside InputSystem2D.
    static constexpr InputBinding defaultBindings012[] = {
        {3048035510204690382ull, 1ull, DeviceKind::Keyboard, ControlCode(PhysicalKey::KeyD),
         ControlCode(PhysicalKey::KeyA), ControlCode(PhysicalKey::KeyW), ControlCode(PhysicalKey::KeyS), kNoSlot,
         {0.12f, 0.94f, 1.0f, 0.5f, 0.4f, Deadzone::Radial, 1.5f}, kModNone},
        {13853736210607509313ull, 1ull, DeviceKind::Gamepad, kLeftStick, 0u, 0u, 0u, kNoSlot,
         {0.12f, 0.94f, 1.0f, 0.5f, 0.4f, Deadzone::Radial, 1.5f}, kModNone},
        {3373564067967130024ull, 2ull, DeviceKind::Keyboard, ControlCode(PhysicalKey::ShiftLeft)},
        {1109654334976254823ull, 2ull, DeviceKind::Keyboard, ControlCode(PhysicalKey::Space)},
        {7986922709188098949ull, 3ull, DeviceKind::Keyboard, ControlCode(PhysicalKey::KeyJ)},
        {7534061950341802492ull, 3ull, DeviceKind::Mouse, ControlCode(PhysicalKey::MouseLeft)},
        {11437181074823117740ull, 4ull, DeviceKind::Mouse, kMouseHoverAndButtons},
        {8696938906220074464ull, 101ull, DeviceKind::Keyboard, ControlCode(PhysicalKey::Space)},
        {14733443701892837267ull, 102ull, DeviceKind::Keyboard, ControlCode(PhysicalKey::Escape)},
        {9000000000000000007ull, kActionAim, DeviceKind::Gamepad, kRightStick, 0u, 0u, 0u, kNoSlot,
         {0.15f, 0.95f, 1.0f, 0.5f, 0.4f, Deadzone::Axial, 1.6f}, kModNone},
    };
    static constexpr InputBinding defaultBindings032[] = {
        {3048035510204690382ull, 1ull, DeviceKind::Keyboard, ControlCode(PhysicalKey::KeyD),
         ControlCode(PhysicalKey::KeyA), ControlCode(PhysicalKey::KeyW), ControlCode(PhysicalKey::KeyS), kNoSlot,
         {0.32f, 0.94f, 1.0f, 0.5f, 0.4f, Deadzone::Radial, 1.5f}, kModNone},
        {13853736210607509313ull, 1ull, DeviceKind::Gamepad, kLeftStick, 0u, 0u, 0u, kNoSlot,
         {0.32f, 0.94f, 1.0f, 0.5f, 0.4f, Deadzone::Radial, 1.5f}, kModNone},
        {3373564067967130024ull, 2ull, DeviceKind::Keyboard, ControlCode(PhysicalKey::ShiftLeft)},
        {1109654334976254823ull, 2ull, DeviceKind::Keyboard, ControlCode(PhysicalKey::Space)},
        {7986922709188098949ull, 3ull, DeviceKind::Keyboard, ControlCode(PhysicalKey::KeyJ)},
        {7534061950341802492ull, 3ull, DeviceKind::Mouse, ControlCode(PhysicalKey::MouseLeft)},
        {11437181074823117740ull, 4ull, DeviceKind::Mouse, kMouseHoverAndButtons},
        {8696938906220074464ull, 101ull, DeviceKind::Keyboard, ControlCode(PhysicalKey::Space)},
        {14733443701892837267ull, 102ull, DeviceKind::Keyboard, ControlCode(PhysicalKey::Escape)},
        {9000000000000000007ull, kActionAim, DeviceKind::Gamepad, kRightStick, 0u, 0u, 0u, kNoSlot,
         {0.15f, 0.95f, 1.0f, 0.5f, 0.4f, Deadzone::Axial, 1.6f}, kModNone},
    };
    static constexpr InputBinding gamepadBindings012[] = {
        {3048035510204690382ull, 1ull, DeviceKind::Keyboard, ControlCode(PhysicalKey::KeyD),
         ControlCode(PhysicalKey::KeyA), ControlCode(PhysicalKey::KeyW), ControlCode(PhysicalKey::KeyS), kNoSlot,
         {0.12f, 0.94f, 1.0f, 0.5f, 0.4f, Deadzone::Radial, 1.5f}, kModNone},
        {13853736210607509313ull, 1ull, DeviceKind::Gamepad, kLeftStick, 0u, 0u, 0u, kNoSlot,
         {0.12f, 0.94f, 1.0f, 0.5f, 0.4f, Deadzone::Radial, 1.5f}, kModNone},
        {14112627322208093359ull, 2ull, DeviceKind::Keyboard, ControlCode(PhysicalKey::KeyK)},
        {3663987470934342184ull, 2ull, DeviceKind::Gamepad, kGamepadEast},
        {7359893792632479172ull, 2ull, DeviceKind::Gamepad, kGamepadRightShoulder},
        {16239629846008075024ull, 3ull, DeviceKind::Keyboard, ControlCode(PhysicalKey::KeyL)},
        {13455669368406444851ull, 3ull, DeviceKind::Gamepad, kGamepadSouth},
        {15251368284280599292ull, 3ull, DeviceKind::Gamepad, kGamepadWest},
        {11437181074823117740ull, 4ull, DeviceKind::Mouse, kMouseHoverAndButtons},
        {18153588996325072525ull, 101ull, DeviceKind::Keyboard, ControlCode(PhysicalKey::Enter)},
        {15074157511696383790ull, 101ull, DeviceKind::Gamepad, kGamepadSouth},
        {14733443701892837267ull, 102ull, DeviceKind::Keyboard, ControlCode(PhysicalKey::Escape)},
        {458159146376387351ull, 102ull, DeviceKind::Gamepad, kGamepadEast},
        {9000000000000000007ull, kActionAim, DeviceKind::Gamepad, kRightStick, 0u, 0u, 0u, kNoSlot,
         {0.15f, 0.95f, 1.0f, 0.5f, 0.4f, Deadzone::Axial, 1.6f}, kModNone},
    };
    static constexpr InputBinding gamepadBindings032[] = {
        {3048035510204690382ull, 1ull, DeviceKind::Keyboard, ControlCode(PhysicalKey::KeyD),
         ControlCode(PhysicalKey::KeyA), ControlCode(PhysicalKey::KeyW), ControlCode(PhysicalKey::KeyS), kNoSlot,
         {0.32f, 0.94f, 1.0f, 0.5f, 0.4f, Deadzone::Radial, 1.5f}, kModNone},
        {13853736210607509313ull, 1ull, DeviceKind::Gamepad, kLeftStick, 0u, 0u, 0u, kNoSlot,
         {0.32f, 0.94f, 1.0f, 0.5f, 0.4f, Deadzone::Radial, 1.5f}, kModNone},
        {14112627322208093359ull, 2ull, DeviceKind::Keyboard, ControlCode(PhysicalKey::KeyK)},
        {3663987470934342184ull, 2ull, DeviceKind::Gamepad, kGamepadEast},
        {7359893792632479172ull, 2ull, DeviceKind::Gamepad, kGamepadRightShoulder},
        {16239629846008075024ull, 3ull, DeviceKind::Keyboard, ControlCode(PhysicalKey::KeyL)},
        {13455669368406444851ull, 3ull, DeviceKind::Gamepad, kGamepadSouth},
        {15251368284280599292ull, 3ull, DeviceKind::Gamepad, kGamepadWest},
        {11437181074823117740ull, 4ull, DeviceKind::Mouse, kMouseHoverAndButtons},
        {18153588996325072525ull, 101ull, DeviceKind::Keyboard, ControlCode(PhysicalKey::Enter)},
        {15074157511696383790ull, 101ull, DeviceKind::Gamepad, kGamepadSouth},
        {14733443701892837267ull, 102ull, DeviceKind::Keyboard, ControlCode(PhysicalKey::Escape)},
        {458159146376387351ull, 102ull, DeviceKind::Gamepad, kGamepadEast},
        {9000000000000000007ull, kActionAim, DeviceKind::Gamepad, kRightStick, 0u, 0u, 0u, kNoSlot,
         {0.15f, 0.95f, 1.0f, 0.5f, 0.4f, Deadzone::Axial, 1.6f}, kModNone},
    };
    static constexpr RuntimeActionAnalogCalibration actionCals012[] = {
        {1ull, kMoveCal012},
    };
    static constexpr RuntimeActionAnalogCalibration actionCals032[] = {
        {1ull, kMoveCal032},
    };
    static constexpr RuntimeInputProfileDef profiles012[] = {
        {StringView("default"), {defaultBindings012, 10u}},
        {StringView("gamepad"), {gamepadBindings012, 14u}},
    };
    static constexpr RuntimeInputProfileDef profiles032[] = {
        {StringView("default"), {defaultBindings032, 10u}},
        {StringView("gamepad"), {gamepadBindings032, 14u}},
    };
    static constexpr ComboPattern combos[] = {
        {kDashStrikeComboId, ComboKind::Chord, 2u, {2ull, 3ull}, kModNone, 120000000ull, 180000000ull, false, true, 10},
    };

    // 1. ProjectConfig carrier contract (same fields wired by Web/Native templates).
    {
        ProjectConfig pcfg{};
        pcfg.hasAnalogCalibration = true;
        pcfg.analogCalibration = kGlobalCal;
        pcfg.actionAnalogCalibrations = {actionCals012, 1u};
        pcfg.inputProfiles = {profiles012, 2u};
        pcfg.comboPatterns = {combos, 1u};
        pcfg.initialInputProfile = StringView("default");
        CHECK(pcfg.hasAnalogCalibration && ApproxEq(pcfg.analogCalibration.innerDeadzone, 0.15f));
        CHECK(pcfg.actionAnalogCalibrations.Size() == 1u && pcfg.actionAnalogCalibrations[0].actionId == 1ull);
        CHECK(pcfg.inputProfiles.Size() == 2u && pcfg.inputProfiles[1].name == StringView("gamepad"));
        CHECK(pcfg.comboPatterns.Size() == 1u && pcfg.comboPatterns[0].comboId == kDashStrikeComboId);
    }

    // 2. Compare 0.12 vs 0.32 deadzone runtime behavior on identical (0.2, 0.0) analog input,
    //    per-action > global precedence, profile switching ("default" -> "gamepad"), and 64-bit combo triggering.
    {
        InputSystem2D io012;
        InputSystemConfig cfg012{};
        cfg012.allocator = heap.Context();
        cfg012.customActions = {actions, 7u};
        cfg012.customBindings = {defaultBindings012, 10u};
        cfg012.mappingPolicy = InputMappingPolicy::ExplicitRequired;
        cfg012.hasGlobalAnalogCalibration = true;
        cfg012.analogStickConfig = kGlobalCal;
        cfg012.actionAnalogCalibrations = {actionCals012, 1u};
        cfg012.inputProfiles = {profiles012, 2u};
        cfg012.comboPatterns = {combos, 1u};
        cfg012.initialInputProfile = StringView("default");
        CHECK(io012.Initialize(cfg012));

        InputSystem2D io032;
        InputSystemConfig cfg032 = cfg012;
        cfg032.customBindings = {defaultBindings032, 10u};
        cfg032.actionAnalogCalibrations = {actionCals032, 1u};
        cfg032.inputProfiles = {profiles032, 2u};
        CHECK(io032.Initialize(cfg032));

        // Direct per-action shaping formula check: (0.2, 0.0) under 0.12 -> (0.030473, 0.0) active=true,
        // under 0.32 -> (0.0, 0.0) active=false, and aim (no override) -> global (0.011842, 0.0) active=true.
        const AnalogStickResult shaped012 = io012.ShapeAnalogStickForAction(1ull, Vec2(0.2f, 0.0f));
        const AnalogStickResult shaped032 = io032.ShapeAnalogStickForAction(1ull, Vec2(0.2f, 0.0f));
        const AnalogStickResult shapedAim = io012.ShapeAnalogStickForAction(kActionAim, Vec2(0.2f, 0.0f));
        CHECK(shaped012.valid && shaped012.active && ApproxEq(shaped012.value.x, 0.030473f, 0.0002f) &&
              ApproxEq(shaped012.value.y, 0.0f));
        CHECK(shaped032.valid && !shaped032.active && ApproxEq(shaped032.value.x, 0.0f) &&
              ApproxEq(shaped032.value.y, 0.0f));
        CHECK(shapedAim.valid && shapedAim.active && ApproxEq(shapedAim.value.x, 0.011842f, 0.0002f));

        auto pad012 = io012.ConnectGamepad(100u);
        auto pad032 = io032.ConnectGamepad(100u);
        CHECK(pad012 && pad032);

        // Runtime ActionFrame + SimulationInput parity on identical (0.2, 0.0) stick deflection.
        CHECK(io012.FeedGamepadAxis(pad012.Value(), kLeftStick, 0.2f, 0.0f, 200u));
        CHECK(io012.FeedGamepadAxis(pad012.Value(), kRightStick, 0.2f, 0.0f, 210u));
        CHECK(io032.FeedGamepadAxis(pad032.Value(), kLeftStick, 0.2f, 0.0f, 200u));
        CHECK(io032.FeedGamepadAxis(pad032.Value(), kRightStick, 0.2f, 0.0f, 210u));
        auto f012 = io012.PumpAndStep(1u);
        auto f032 = io032.PumpAndStep(1u);
        CHECK(f012 && f032);
        const SimulationInput sim012 = io012.BuildSimulationInput(1u, 1.0f / 60.0f);
        const SimulationInput sim032 = io032.BuildSimulationInput(1u, 1.0f / 60.0f);
        CHECK(ApproxEq(f012.Value()->Find(1ull)->Value().x, 0.030473f, 0.0005f));
        CHECK(ApproxEq(sim012.move.x, 0.030473f, 0.0005f) && ApproxEq(sim012.move.y, 0.0f));
        CHECK(ApproxEq(f032.Value()->Find(1ull)->Value().x, 0.0f) && ApproxEq(sim032.move.x, 0.0f));
        // Unoverridden aim action uses global calibration (0.011842) identically in both configs!
        CHECK(ApproxEq(f012.Value()->Find(kActionAim)->Value().x, 0.011842f, 0.0005f));
        CHECK(ApproxEq(f032.Value()->Find(kActionAim)->Value().x, 0.011842f, 0.0005f));

        // Switch both instances to "gamepad" profile: verify LeftStick still preserves 0.12 vs 0.32
        // without double-deadzone attenuation, and trigger full 64-bit dash_strike combo via gamepad buttons!
        CHECK(io012.ActiveProfile() == StringView("default") && io012.ProfileCount() == 2u);
        CHECK(io012.SwitchProfile(StringView("gamepad")) && io012.ActiveProfile() == StringView("gamepad"));
        CHECK(io032.SwitchProfile(StringView("gamepad")) && io032.ActiveProfile() == StringView("gamepad"));
        CHECK(io012.FeedGamepadAxis(pad012.Value(), kLeftStick, 0.0f, 0.0f, 250u));
        CHECK(io032.FeedGamepadAxis(pad032.Value(), kLeftStick, 0.0f, 0.0f, 250u));
        CHECK(io012.PumpAndStep(2u) && io032.PumpAndStep(2u));
        CHECK(io012.FeedGamepadAxis(pad012.Value(), kLeftStick, 0.2f, 0.0f, 300u));
        CHECK(io032.FeedGamepadAxis(pad032.Value(), kLeftStick, 0.2f, 0.0f, 300u));
        auto gp012 = io012.PumpAndStep(3u);
        auto gp032 = io032.PumpAndStep(3u);
        CHECK(gp012 && gp032);
        CHECK(ApproxEq(gp012.Value()->Find(1ull)->Value().x, 0.030473f, 0.0005f));
        CHECK(ApproxEq(gp032.Value()->Find(1ull)->Value().x, 0.0f));

        // Trigger 64-bit dash_strike (dash=East + attack=South) on "gamepad" profile with rollback + retry!
        CHECK(io012.ComboPatternCount() == 1u && io012.HasComboPattern(kDashStrikeComboId));
        CHECK(!io012.HasComboPattern(kDashStrikeTruncated32));
        CHECK(io012.FeedGamepadButton(pad012.Value(), kGamepadEast, true, 400u));
        CHECK(io012.FeedGamepadButton(pad012.Value(), kGamepadSouth, true, 420u));
        CHECK(io012.BeginStep(4u) && io012.RollbackStep(4u));
        CHECK(io012.LastComboMatches().IsEmpty());
        CHECK(io012.BeginStep(4u) && io012.CommitStep(4u));
        CHECK(io012.LastComboMatches().Size() == 1u);
        CHECK(io012.LastComboMatches()[0].comboId == kDashStrikeComboId);
        CHECK(io012.HasComboMatch(kDashStrikeComboId));
        CHECK(!io012.HasComboMatch(kDashStrikeTruncated32));
        CHECK(io012.PumpAndStep(5u) && io012.LastComboMatches().IsEmpty());

        // Clearing per-action override on move falls back to global calibration (0.011842 on (0.2, 0.0)).
        CHECK(io012.ClearActionAnalogCalibration(1ull) && !io012.HasActionAnalogCalibration(1ull));
        CHECK(io012.FeedGamepadAxis(pad012.Value(), kLeftStick, 0.0f, 0.0f, 500u) && io012.PumpAndStep(6u));
        CHECK(io012.FeedGamepadAxis(pad012.Value(), kLeftStick, 0.2f, 0.0f, 550u));
        auto fellBack = io012.PumpAndStep(7u);
        CHECK(fellBack && ApproxEq(fellBack.Value()->Find(1ull)->Value().x, 0.011842f, 0.0005f));

        io012.Shutdown();
        io032.Shutdown();
    }

    // 3. Binding-derived calibration path (only customBindings passed, no explicit extended config):
    //    0.12 vs 0.32 still produces exact (0.030473, 0.0) vs (0.0, 0.0) with zero double-deadzone!
    {
        InputSystem2D ioBind012;
        InputSystemConfig c1{};
        c1.allocator = heap.Context();
        c1.customActions = {actions, 7u};
        c1.customBindings = {defaultBindings012, 10u};
        c1.mappingPolicy = InputMappingPolicy::ExplicitRequired;
        CHECK(ioBind012.Initialize(c1));

        InputSystem2D ioBind032;
        InputSystemConfig c2 = c1;
        c2.customBindings = {defaultBindings032, 10u};
        CHECK(ioBind032.Initialize(c2));

        auto p1 = ioBind012.ConnectGamepad(100u);
        auto p2 = ioBind032.ConnectGamepad(100u);
        CHECK(p1 && p2);
        CHECK(ioBind012.FeedGamepadAxis(p1.Value(), kLeftStick, 0.2f, 0.0f, 200u));
        CHECK(ioBind032.FeedGamepadAxis(p2.Value(), kLeftStick, 0.2f, 0.0f, 200u));
        auto fb1 = ioBind012.PumpAndStep(1u);
        auto fb2 = ioBind032.PumpAndStep(1u);
        CHECK(fb1 && fb2);
        CHECK(ApproxEq(fb1.Value()->Find(1ull)->Value().x, 0.030473f, 0.0005f));
        CHECK(ApproxEq(fb2.Value()->Find(1ull)->Value().x, 0.0f));
        ioBind012.Shutdown();
        ioBind032.Shutdown();
    }

    // 4. Invalid config fail-closed rollback (both during Initialize and live ApplyExtendedInputConfig)
    //    followed by next valid operation executing cleanly once with 0 leaks.
    {
        // 4A. Invalid Initialize configs fail closed and leave !IsInitialized().
        const AnalogStickConfig badStick{0.90f, 0.50f, 0.0f, 1.0f, false, true};
        const RuntimeActionAnalogCalibration badActionUnknown[] = {{9999ull, kMoveCal012}};
        const RuntimeActionAnalogCalibration badActionDup[] = {{1ull, kMoveCal012}, {1ull, kMoveCal032}};
        const ComboPattern badComboUnknownStep[] = {
            {kDashStrikeComboId, ComboKind::Chord, 2u, {2ull, 9999ull}, kModNone, 120000000ull, 180000000ull, false,
             true, 10},
        };
        const ComboPattern badComboDup[] = {combos[0], combos[0]};
        const InputBinding conflictingProfileBindings[] = {
            {1u, 2ull, DeviceKind::Keyboard, ControlCode(PhysicalKey::KeyK)},
            {2u, 3ull, DeviceKind::Keyboard, ControlCode(PhysicalKey::KeyK)},
        };
        const RuntimeInputProfileDef badProfilesConflict[] = {
            {StringView("default"), {defaultBindings012, 10u}},
            {StringView("broken"), {conflictingProfileBindings, 2u}},
        };

        InputSystem2D badIo;
        InputSystemConfig badCfg{};
        badCfg.allocator = heap.Context();
        badCfg.customActions = {actions, 7u};
        badCfg.customBindings = {defaultBindings012, 10u};
        badCfg.mappingPolicy = InputMappingPolicy::ExplicitRequired;
        badCfg.hasGlobalAnalogCalibration = true;
        badCfg.analogStickConfig = badStick;
        CHECK(badIo.Initialize(badCfg).Code() == ErrorCode::InvalidArgument && !badIo.IsInitialized());

        badCfg.analogStickConfig = kGlobalCal;
        badCfg.actionAnalogCalibrations = {badActionUnknown, 1u};
        CHECK(badIo.Initialize(badCfg).Code() == ErrorCode::NotFound && !badIo.IsInitialized());

        badCfg.actionAnalogCalibrations = {badActionDup, 2u};
        CHECK(badIo.Initialize(badCfg).Code() == ErrorCode::DuplicateKey && !badIo.IsInitialized());

        badCfg.actionAnalogCalibrations = {actionCals012, 1u};
        badCfg.inputProfiles = {badProfilesConflict, 2u};
        CHECK(badIo.Initialize(badCfg).IsErr() && !badIo.IsInitialized());

        badCfg.inputProfiles = {profiles012, 2u};
        badCfg.initialInputProfile = StringView("does_not_exist");
        CHECK(badIo.Initialize(badCfg).Code() == ErrorCode::NotFound && !badIo.IsInitialized());

        badCfg.initialInputProfile = StringView("default");
        badCfg.comboPatterns = {badComboUnknownStep, 1u};
        CHECK(badIo.Initialize(badCfg).Code() == ErrorCode::NotFound && !badIo.IsInitialized());

        badCfg.comboPatterns = {badComboDup, 2u};
        CHECK(badIo.Initialize(badCfg).Code() == ErrorCode::DuplicateKey && !badIo.IsInitialized());

        // 4B. Live rollback on an already-initialized InputSystem2D: bad config updates preserve prior state,
        //     and the next valid operation succeeds cleanly once.
        InputSystem2D io;
        InputSystemConfig goodCfg{};
        goodCfg.allocator = heap.Context();
        goodCfg.customActions = {actions, 7u};
        goodCfg.customBindings = {defaultBindings012, 10u};
        goodCfg.mappingPolicy = InputMappingPolicy::ExplicitRequired;
        goodCfg.hasGlobalAnalogCalibration = true;
        goodCfg.analogStickConfig = kGlobalCal;
        goodCfg.actionAnalogCalibrations = {actionCals012, 1u};
        goodCfg.inputProfiles = {profiles012, 2u};
        goodCfg.comboPatterns = {combos, 1u};
        goodCfg.initialInputProfile = StringView("default");
        CHECK(io.Initialize(goodCfg));

        CHECK(io.ApplyExtendedInputConfig(true, badStick, {actionCals032, 1u}, {profiles032, 2u}, {combos, 1u},
                                          StringView("gamepad"))
                  .Code() == ErrorCode::InvalidArgument);
        CHECK(io.ApplyExtendedInputConfig(true, kGlobalCal, {badActionUnknown, 1u}, {profiles032, 2u}, {combos, 1u},
                                          StringView("gamepad"))
                  .Code() == ErrorCode::NotFound);
        CHECK(io.ApplyExtendedInputConfig(true, kGlobalCal, {actionCals032, 1u}, {badProfilesConflict, 2u},
                                          {combos, 1u}, StringView("default"))
                  .IsErr());
        CHECK(io.ApplyExtendedInputConfig(true, kGlobalCal, {actionCals032, 1u}, {profiles032, 2u},
                                          {badComboUnknownStep, 1u}, StringView("gamepad"))
                  .Code() == ErrorCode::NotFound);
        CHECK(io.ApplyExtendedInputConfig(true, kGlobalCal, {actionCals032, 1u}, {profiles032, 2u}, {combos, 1u},
                                          StringView("missing_profile"))
                  .Code() == ErrorCode::NotFound);
        CHECK(io.SwitchProfile(StringView("missing_profile")).Code() == ErrorCode::NotFound);
        CHECK(io.SetActionAnalogCalibration(1ull, badStick).Code() == ErrorCode::InvalidArgument);
        CHECK(io.SetActionAnalogCalibration(9999ull, kMoveCal032).Code() == ErrorCode::NotFound);

        // Prior active state must be 100% preserved after all rejections!
        CHECK(io.ActiveProfile() == StringView("default") && io.ProfileCount() == 2u);
        CHECK(io.HasComboPattern(kDashStrikeComboId) && io.ComboPatternCount() == 1u);
        CHECK(ApproxEq(io.EffectiveAnalogStickConfigForAction(1ull).innerDeadzone, 0.12f));

        // Next valid operations: switch to "gamepad", verify 0.12 active, trigger 64-bit dash_strike once,
        // then atomically apply 0.32 config and verify (0.2, 0.0) becomes (0.0, 0.0).
        auto pad = io.ConnectGamepad(100u);
        CHECK(pad);
        CHECK(io.SwitchProfile(StringView("gamepad")) && io.ActiveProfile() == StringView("gamepad"));
        CHECK(io.FeedGamepadAxis(pad.Value(), kLeftStick, 0.2f, 0.0f, 200u));
        CHECK(io.FeedGamepadButton(pad.Value(), kGamepadEast, true, 210u));
        CHECK(io.FeedGamepadButton(pad.Value(), kGamepadSouth, true, 220u));
        auto afterRecover = io.PumpAndStep(1u);
        CHECK(afterRecover);
        CHECK(ApproxEq(afterRecover.Value()->Find(1ull)->Value().x, 0.030473f, 0.0005f));
        CHECK(io.HasComboMatch(kDashStrikeComboId) && io.LastComboMatches().Size() == 1u);

        CHECK(io.FeedGamepadButton(pad.Value(), kGamepadEast, false, 300u));
        CHECK(io.FeedGamepadButton(pad.Value(), kGamepadSouth, false, 310u));
        CHECK(io.FeedGamepadAxis(pad.Value(), kLeftStick, 0.0f, 0.0f, 320u));
        CHECK(io.PumpAndStep(2u) && io.LastComboMatches().IsEmpty());

        CHECK(io.ApplyExtendedInputConfig(true, kGlobalCal, {actionCals032, 1u}, {profiles032, 2u}, {combos, 1u},
                                          StringView("gamepad")));
        CHECK(ApproxEq(io.EffectiveAnalogStickConfigForAction(1ull).innerDeadzone, 0.32f));
        CHECK(io.FeedGamepadAxis(pad.Value(), kLeftStick, 0.2f, 0.0f, 400u));
        auto after032 = io.PumpAndStep(3u);
        CHECK(after032 && ApproxEq(after032.Value()->Find(1ull)->Value().x, 0.0f));

        io.Shutdown();
    }

    return true;
}

} // namespace wave10_input
} // namespace

int main() {
    nova::HeapAllocator heap;
    if (!ChordIsolation(heap) || !DeferredModal(heap) || !ModalActions(heap) || !Exercise(heap) ||
        !level_test::CheckAsyncSwitches(heap) || !wave10_input::LiveRebindAndRollbackDuringHeldKeys(heap) ||
        !wave10_input::NamedProfileSwitching(heap) ||
        !wave10_input::InputBufferOneShotAndWorldSwitchClearing(heap) ||
        !wave10_input::ComboChordMatchingAndModalClearing(heap) ||
        !wave10_input::AnalogStickShapingAndSnapshotRouting(heap) ||
        !wave10_input::Core02ComboConsumptionRollbackAndFocusLost(heap) ||
        !wave10_input::Core01ProjectInputConfigDeadzoneProfilesAnd64BitCombos(heap) || heap.ActiveCount() != 0u ||
        heap.ActiveBytes() != 0u || heap.InvalidDeallocationCount() != 0u) {
        printf("heap blocks=%zu bytes=%zu invalid=%zu\n", static_cast<size_t>(heap.ActiveCount()),
               static_cast<size_t>(heap.ActiveBytes()), static_cast<size_t>(heap.InvalidDeallocationCount()));
        return 1;
    }
    printf("C14 Runtime2D rollback, late input, pointer identity and Wave 10 input integration PASS\n");
    return 0;
}

#include <stdio.h>

#include "backends/null/null_device.hpp"
#include "runtime_app.hpp"
#include "vfx_candidate_retry.hpp"
#include "script_world_api.hpp"
#if defined(NOVA_RUNTIME2D_HAS_UI) && NOVA_RUNTIME2D_HAS_UI
#include "window_stack/ui_window_stack.hpp"
#endif

namespace {
using namespace nova;
using namespace nova::runtime2d;

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "FAIL %d %s\n", __LINE__, #x); return false; } } while (false)
#define OK(x) do { auto status = (x); if (status.IsErr()) { const auto& error = status.GetError(); \
    fprintf(stderr, "FAIL %d %s code=%u index=%u %.*s\n", __LINE__, #x, static_cast<unsigned>(error.code), \
            error.position, static_cast<int>(error.message.Size()), error.message.Data()); return false; } } while (false)

constexpr uint64_t kFirst = 1001u;
constexpr uint64_t kSecond = UINT64_C(0x100000000) + kFirst;
constexpr ScriptEntityUuid kActor{1u, 1u};

struct UiWrite {
    enum Kind { Text, Int, Float, Bool } kind;
    StringView model;
    StringView field;
    StringView text{};

    Result<void> Stage(IScriptWorldContext& world) const noexcept {
        if (kind == Int) return world.StageUiBindInt32(model, field, 73);
        if (kind == Float) return world.StageUiBindFloat32(model, field, 1.25f);
        if (kind == Bool) return world.StageUiBindBool(model, field, true);
        return world.StageUiBindText(model, field, text);
    }
};

// Exercise the same checks as a project calling stage_sprite_visual_by_uuid in on_reset.
struct Host final : IScriptHost2D {
    uint64_t texture = 0u;
    uint32_t tile = 0u;
    bool useUv = false;
    bool sdf = false;
    Runtime2DApp* reenter = nullptr;
    ErrorCode nestedReplace = ErrorCode::Ok;
    ErrorCode nestedRemove = ErrorCode::Ok;
    uint32_t resets = 0u;
    uint32_t steps = 0u;
    bool openWindow = false;
    bool rejectWrite = false;
    const UiWrite* write = nullptr;
    bool atomic = false;
    ErrorCode stageCode = ErrorCode::Ok;
    bool retireTransientWindows = false;
    uint32_t pausedCalls = 0u;
    bool sawKeyboardPair = false;

    Result<void> LoadSource(StringView, StringView) noexcept override { return {}; }
    Result<void> TryReload(StringView, StringView) noexcept override { return {}; }
    Result<void> Step(const ScriptTickInput&, ScriptTickOutput&) noexcept override { return {}; }
    Result<void> ExportState(Span<ScriptFieldKV>, uint32_t& out) const noexcept override { out = 0u; return {}; }
    Result<void> ImportState(Span<const ScriptFieldKV>) noexcept override { return {}; }
    Result<void> Reset() noexcept override { return {}; }
    uint32_t CurrentVersion() const noexcept override { return 1u; }
    uint32_t BindingFailureCount() const noexcept override { return 0u; }
    uint64_t BoundTypeGuid() const noexcept override { return UINT64_C(0x54455854555245); }
    bool SupportsWorldContext() const noexcept override { return true; }
    Result<void> ResetWorld(IScriptWorldContext& world) noexcept override {
        ++resets;
        ScriptSpawnEntityDesc actor{};
        actor.uuid = kActor;
        actor.local.x = actor.local.y = 32.0f;
        auto result = world.QueueSpawnEntity(actor);
        if (result.IsErr()) return result;
        if (openWindow) {
            if (retireTransientWindows) {
                ScriptUiWindowCommand trim{};
                trim.kind = ScriptUiWindowCommandKind::PopTo;
                trim.windowId = "hud";
                result = world.StageUiWindowCommand(trim);
                if (!result) return result;
            }
            ScriptUiWindowCommand command{};
            command.windowId = "title";
            command.layerMode = UiLayerMode::Exclusive;
            command.rmlAssetOrContent = "ui/title.rml";
            command.styleAssetOrContent = "ui/title.rcss";
            result = world.StageUiWindowCommand(command);
            if (result.IsErr()) return result;
            // An inferred text placeholder must not win over the script's typed field.
            result = world.StageUiBindText("title", "hero", "星落生存");
            if (result.IsErr()) return result;
            result = world.StageUiBindFloat32("title", "zoom", 1.5f);
            if (result.IsErr()) return result;
            result = world.StageUiBindBool("title", "hidden", false);
            if (result.IsErr()) return result;
            result = world.StageUiBindInt32("title", "health", 50);
            if (result.IsErr()) return result;
        }
        return Bind(world);
    }
    Result<void> StepWorld(IScriptWorldContext& world) noexcept override {
        if (world.StepInfo().paused) {
            ++pausedCalls;
            if (world.UiActionEventCount() != 2u) return {};
            const auto down = world.ReadUiActionEvent(0u);
            const auto up = world.ReadUiActionEvent(1u);
            if (!down) return down.GetError();
            if (!up) return up.GetError();
            sawKeyboardPair = StringView(down.Value().windowId) == "title" &&
                StringView(up.Value().windowId) == "title" &&
                StringView(down.Value().actionName) == "paused_ui_down" &&
                StringView(up.Value().actionName) == "paused_ui_up" &&
                StringView(down.Value().argUtf8) == "1" && StringView(up.Value().argUtf8) == "1";
            return sawKeyboardPair ? world.RequestSetPaused(false) : Result<void>{};
        }
        ++steps;
        if (write) {
            if (!atomic) return write->Stage(world);
            auto first = world.StageUiBindText("title", "hero", "discard");
            if (!first) return first;
            // Even if the caller ignores the error, the batch must roll back.
            stageCode = write->Stage(world).Code();
            return {};
        }
        if (rejectWrite) {
            auto result = world.StageUiBindText("title", "hero", "未提交");
            if (result.IsErr()) return result;
            return world.StageUiBindText("title", "health", "wrong type");
        }
        auto staged = Bind(world);
        if (staged && reenter) {
            // This reference is still staged. The published world uses a different texture.
            const uint8_t pixel[] = {128u, 64u, 0u, 255u};
            nestedReplace = reenter->RegisterProjectTextureRGBA8(texture, 1u, 1u, {pixel, sizeof(pixel)}).Code();
            nestedRemove = reenter->UnregisterProjectTexture(texture).Code();
        }
        return staged;
    }
    Result<void> Bind(IScriptWorldContext& world) const noexcept {
        ScriptSpriteVisualDesc visual{};
        visual.textureAssetId = texture;
        visual.atlasTileIndex = tile;
        visual.useExplicitUv = useUv;
        if (sdf) {
            visual.shape = ScriptShapeKind::SdfRect;
        }
        return world.StageSpriteVisualByUuid(kActor, visual);
    }
};

#if defined(NOVA_RUNTIME2D_HAS_UI) && NOVA_RUNTIME2D_HAS_UI
Result<void> WriteStep(Runtime2DApp& app, Host& host, rhi::IDevice& device, const UiWrite& write,
                       bool atomic = false) noexcept {
    host.write = &write;
    host.atomic = atomic;
    const auto result = app.StepFixedTicks(1u);
    host.write = nullptr;
    host.atomic = false;
    const auto drained = device.WaitIdle();
    return drained.IsErr() ? drained : result;
}

bool CheckFirstWrite(Runtime2DApp& app, Host& host, ui::UiWindowStack& stack, rhi::IDevice& device) noexcept {
    OK(app.RegisterProjectUiFile("ui/later.rml", "<rml><body data-model='title'>{{ later }}</body></rml>"));
    ui::UiFixedText<256> text{};
    const auto initial = stack.GetModelText("title", "late", text);
    CHECK(app.Snapshot().simTick == 0u);
    OK(WriteStep(app, host, device, {UiWrite::Int, "title", "late"}));
    CHECK(initial.Code() == ErrorCode::NotFound);
    OK(app.RenderFrame());
    OK(device.WaitIdle());
    OK(stack.GetWindowElementText("title", "late_score", text));
    CHECK(text.Equals("73"));
    OK(WriteStep(app, host, device, {UiWrite::Float, "title", "later"}));
    float value = 0.0f;
    OK(stack.GetModelFloat32("title", "later", value));
    CHECK(value == 1.25f);
    OK(WriteStep(app, host, device, {UiWrite::Bool, "title", "late_flag"}));
    bool flag = false;
    OK(stack.GetModelBool("title", "late_flag", flag));
    CHECK(flag);
    OK(WriteStep(app, host, device, {UiWrite::Text, "title", "empty"}));
    OK(stack.GetModelText("title", "empty", text));
    CHECK(text.IsEmpty());
    CHECK(WriteStep(app, host, device, {UiWrite::Int, "title", "empty"}).Code() == ErrorCode::InvalidArgument);
    app.ClearLastError();
    OK(WriteStep(app, host, device, {UiWrite::Text, "title", "empty"}));
    return true;
}

bool CheckUiBindingLimits(Runtime2DApp& app, Host& host, ui::UiWindowStack& stack, rhi::IDevice& device) noexcept {
    char name[64];
    char bytes[256];
    for (char& c : name) c = 'k';
    for (char& c : bytes) c = 'a';
    const StringView key(name, 63u);
    const StringView over(name, 64u);
    const StringView maxText(bytes, 255u);
    const uint64_t before = app.Snapshot().simTick;
    OK(WriteStep(app, host, device, {UiWrite::Text, key, key, maxText}));
    ui::UiFixedText<256> saved{};
    OK(stack.GetModelText(key, key, saved));
    CHECK(saved.Equals(maxText));
    const auto rejected = [&](const UiWrite& write, ErrorCode expected) noexcept {
        const auto rejectedStep = WriteStep(app, host, device, write, true);
        CHECK(host.stageCode == expected && rejectedStep.Code() == expected);
        CHECK(app.Snapshot().simTick == before + 1u);
        ui::UiFixedText<256> text{};
        OK(stack.GetModelText(key, key, text));
        CHECK(text.Equals(maxText));
        OK(stack.GetModelText("title", "hero", text));
        CHECK(text.Equals("星落生存"));
        app.ClearLastError();
        return true;
    };
    constexpr ErrorCode cap = ErrorCode::OutOfCapacity;
    constexpr ErrorCode utf = ErrorCode::InvalidEncoding;
    CHECK(rejected({UiWrite::Text, key, key, StringView(bytes, 256u)}, cap));
    CHECK(rejected({UiWrite::Text, over, key, "collision"}, cap));
    CHECK(rejected({UiWrite::Int, key, over}, cap));
    CHECK(rejected({UiWrite::Float, over, key}, cap));
    CHECK(rejected({UiWrite::Bool, key, over}, cap));
    CHECK(rejected({UiWrite::Text, StringView("title\0x", 7u), "hero", "collision"}, utf));
    CHECK(rejected({UiWrite::Int, "title", StringView("health\0x", 8u)}, utf));
    CHECK(rejected({UiWrite::Bool, StringView("\xC0\x80", 2u), "bad"}, utf));
    CHECK(rejected({UiWrite::Float, "title", StringView("\xE2\x82", 2u)}, utf));
    CHECK(rejected({UiWrite::Text, key, key, StringView("a\0b", 3u)}, utf));
    CHECK(rejected({UiWrite::Text, key, key, StringView("\xC0\x80", 2u)}, utf));
    char cjk[256];
    for (char& c : cjk) c = 'b';
    for (size_t i = 0; i < 3u; ++i) cjk[253u + i] = "星"[i];
    CHECK(rejected({UiWrite::Text, key, key, StringView(cjk, 256u)}, cap));
    const StringView retry(cjk + 1u, 255u);
    OK(WriteStep(app, host, device, {UiWrite::Text, key, key, retry}));
    OK(stack.GetModelText(key, key, saved));
    CHECK(saved.Equals(retry) && app.Snapshot().simTick == before + 2u);
    return true;
}
#endif

bool CheckUiFiles(Runtime2DApp& app, ProjectConfig& cfg, Host& host) noexcept {
    char rml[] = "<rml><head><link type='text/rcss' href='title.rcss'/></head>"
                 "<body data-model='title' data-event-keydown='paused_ui_down(ev.shift_key)' "
                 "data-event-keyup='paused_ui_up(ev.ctrl_key)'><div id='score'>{{ health }}</div>"
                 "<div id='hero'>{{ hero }}</div><div id='defaults'>[{{ empty }}]</div>"
                 "<div id='types'>{{ zoom }} {{ hidden }}</div>"
                 "<div id='late_score'>{{ late }}</div><div>{{ late_flag }}</div>"
                 "<div id='before'>{{ existing }}</div></body></rml>";
    char css[] = "#score { width: 24px; }";
    InitialProjectUiFile files[] = {{"ui/title.rml", rml}, {"ui/title.rcss", css}};
    cfg.initialProjectUiFiles = {files, 2u};
    CHECK(app.Initialize(cfg).Code() == ErrorCode::UnsupportedPlatform && !app.IsInitialized());
    app.Shutdown();
#if defined(NOVA_RUNTIME2D_HAS_UI) && NOVA_RUNTIME2D_HAS_UI
    cfg.enableUi = true;
    static ui::UiWindowStack* stack = nullptr;
    cfg.configureHud = [](ui::UiWindowStack& value) noexcept -> Result<void> {
        stack = &value;
        auto result = value.SetModelInt32("title", "existing", 7);
        if (!result) return result;
        return value.DeclareTemplateField("title", "existing");
    };
    host.openWindow = true;
    host.texture = 0u;
    const uint32_t before = host.resets;
    auto reject = [&](StringView path, StringView contents, ErrorCode expected) noexcept -> bool {
        files[1] = {path, contents};
        const auto result = app.Initialize(cfg);
        CHECK(result.Code() == expected && result.GetError().position == 2u);
        CHECK(host.resets == before && !app.IsInitialized());
        app.Shutdown();
        return true;
    };
    CHECK(reject({}, css, ErrorCode::InvalidArgument));
    CHECK(reject("ui/../bad.rcss", css, ErrorCode::InvalidArgument));
    CHECK(reject("ui/title.rml", rml, ErrorCode::DuplicateKey));
    CHECK(reject("ui/title.rcss", StringView("\xC0\x80", 2u), ErrorCode::InvalidArgument));
    CHECK(reject("ui/title.rcss", StringView("a\0b", 3u), ErrorCode::InvalidArgument));
    CHECK(reject("ui/title.rcss", {}, ErrorCode::InvalidArgument));
    cfg.initialProjectUiFiles = {files, 1u};
    CHECK(app.Initialize(cfg).IsErr() && host.resets == before + 1u && !app.IsInitialized());
    app.Shutdown();
    files[1] = {"ui/title.rcss", css};
    cfg.initialProjectUiFiles = {files, 2u};
    OK(app.Initialize(cfg));
    CHECK(host.resets == before + 2u && app.TopUiWindowId() == "title");
    auto checkText = []() noexcept {
        ui::UiFixedText<256> text{};
        CHECK(stack);
        OK(stack->GetWindowElementText("title", "score", text));
        if (!text.Equals("50")) fprintf(stderr, "Rendered title score=[%s], expected [50]\n", text.CStr());
        CHECK(text.Equals("50"));
        OK(stack->GetWindowElementText("title", "hero", text));
        CHECK(text.Equals("星落生存"));
        OK(stack->GetWindowElementText("title", "defaults", text));
        CHECK(text.Equals("[]"));
        OK(stack->GetWindowElementText("title", "before", text));
        CHECK(text.Equals("7"));
        float zoom = 0.0f;
        bool hidden = true;
        OK(stack->GetModelFloat32("title", "zoom", zoom));
        OK(stack->GetModelBool("title", "hidden", hidden));
        CHECK(zoom == 1.5f && !hidden);
        return true;
    };
    OK(app.RenderFrame());
    OK(cfg.device->WaitIdle());
    CHECK(checkText());
    ui::UiFixedText<256> bootTypes{};
    OK(stack->GetWindowElementText("title", "types", bootTypes));
    CHECK(!bootTypes.IsEmpty());
    // All three windows below use the same live model. Show distinct old
    // values first, so a preloaded title cannot pass by retaining its old DOM.
    const auto showPreviousValues = [&](StringView window) noexcept {
        OK(stack->SetModelText("title", "hero", "上一局"));
        OK(stack->SetModelInt32("title", "health", 17));
        OK(stack->SetModelFloat32("title", "zoom", 2.5f));
        OK(stack->SetModelBool("title", "hidden", true));
        OK(stack->Update(0.0));
        OK(app.RenderFrame());
        OK(cfg.device->WaitIdle());
        ui::UiFixedText<256> text{};
        OK(stack->GetWindowElementText(window, "score", text));
        CHECK(text.Equals("17"));
        OK(stack->GetWindowElementText(window, "hero", text));
        CHECK(text.Equals("上一局"));
        OK(stack->GetWindowElementText(window, "types", text));
        CHECK(!text.IsEmpty() && !text.Equals(bootTypes.View()));
        return true;
    };
    const auto restartAndRender = [&]() noexcept {
        const auto previousSteps = host.steps;
        OK(app.Restart());
        OK(app.RenderFrame());
        OK(cfg.device->WaitIdle());
        CHECK(host.steps == previousSteps && app.Snapshot().simTick == 0u);
        CHECK(checkText());
        ui::UiFixedText<256> text{};
        OK(stack->GetWindowElementText("title", "types", text));
        CHECK(text.Equals(bootTypes.View()));
        return true;
    };
    const bool typed = CheckFirstWrite(app, host, *stack, *cfg.device);
    app.ClearLastError();
    const bool exact = CheckUiBindingLimits(app, host, *stack, *cfg.device);
    CHECK(typed && exact);
    CHECK(checkText());
    cfg.initialProjectUiFiles = {};
    rml[0] = css[0] = '\0';
    OK(app.StepFixedTicks(1u));
    OK(app.RenderFrame());
    OK(cfg.device->WaitIdle());
    CHECK(checkText());
    host.rejectWrite = true;
    CHECK(app.StepFixedTicks(1u).Code() == ErrorCode::InvalidArgument);
    CHECK(checkText());
    host.rejectWrite = false;
    app.ClearLastError();
    OK(app.StepFixedTicks(1u));
    OK(cfg.device->WaitIdle());
    CHECK(checkText());
    OK(app.PopUiWindow());
    ui::UiWindowDesc request{};
    request.windowId = "title";
    request.mode = ui::UiWindowMode::Modal;
    request.rmlPath = "ui/title.rml";
    request.isInlineRml = false;
    OK(stack->PushWindow(request));
    OK(app.StepFixedTicks(1u));
    OK(cfg.device->WaitIdle());
    CHECK(checkText());
    // Keyboard callbacks are delivered by StageUpdate only when the project
    // explicitly opts into paused_ui_. The host must not implicitly resume.
    app.SetPaused(true);
    const uint64_t pausedTick = app.Snapshot().simTick;
    OK(app.FeedKey(KeyEscape, true, false, 600u));
    CHECK(stack->PendingActionEvents().Size() == 1u);
    OK(app.OnFocusLost(700u));
    CHECK(stack->PendingActionEvents().IsEmpty());
    OK(app.OnFocusGained(800u));
    OK(app.FeedKey(KeyEscape, false, false, 900u));
    OK(app.AdvanceFrame(1.0 / 60.0));
    OK(cfg.device->WaitIdle());
    CHECK(stack->PendingActionEvents().IsEmpty() && app.IsPaused() && host.pausedCalls == 0u);
    OK(app.FeedKeyWithModifiers(KeyEscape, true, false, static_cast<uint32_t>(ui::UiKeyModifier::Shift), 1000u));
    OK(app.FeedKeyWithModifiers(KeyEscape, false, false, static_cast<uint32_t>(ui::UiKeyModifier::Ctrl), 1100u));
    CHECK(app.IsPaused() && host.pausedCalls == 0u && stack->PendingActionEvents().Size() == 2u);
    CHECK(app.PendingUiActionCount() == 0u);
    OK(app.AdvanceFrame(1.0 / 60.0));
    OK(cfg.device->WaitIdle());
    CHECK(!app.IsPaused() && host.pausedCalls == 1u && host.sawKeyboardPair);
    CHECK(app.Snapshot().simTick == pausedTick && app.PendingUiActionCount() == 0u);
    CHECK(stack->PendingActionEvents().IsEmpty());
    OK(app.StepFixedTicks(1u));
    OK(cfg.device->WaitIdle());
    CHECK(host.pausedCalls == 1u && app.PendingUiActionCount() == 0u);

    // GAME-02. An exclusive window hides existing application windows. It
    // cannot decide which overlays the project intends to keep on restart.
    OK(app.PopUiWindow());
    ui::UiWindowDesc hud{};
    hud.windowId = "hud";
    hud.isHudLayer = true;
    hud.isInlineRml = true;
    hud.rmlContent = "<rml><head><title>Base</title></head><body>HUD</body></rml>";
    OK(stack->PushWindow(hud));
    ui::UiWindowInfo base{};
    OK(stack->GetWindowInfo("hud", base));
    request.windowId = "tactical_overlay";
    request.mode = ui::UiWindowMode::Overlay;
    OK(stack->PushWindow(request));
    ui::UiWindowInfo overlay{};
    OK(stack->GetWindowInfo("tactical_overlay", overlay));
    CHECK(showPreviousValues("tactical_overlay"));
    CHECK(restartAndRender());
    CHECK(stack->GetStackDepth() == 3u && app.TopUiWindowId() == "title");
    ui::UiWindowInfo preserved{};
    OK(stack->GetWindowInfo("tactical_overlay", preserved));
    CHECK(preserved.handle == overlay.handle && preserved.documentVersion == overlay.documentVersion);
    CHECK(!preserved.visible);
    OK(app.PopUiWindow());

    // Request an explicit PopTo before the new title. This must retire both
    // transient handles and the queued action without replacing the base HUD.
    request.windowId = "pause_menu";
    request.mode = ui::UiWindowMode::Modal;
    OK(stack->PushWindow(request));
    ui::UiWindowInfo pause{};
    OK(stack->GetWindowInfo("pause_menu", pause));
    CHECK(showPreviousValues("pause_menu"));
    OK(app.FeedKey(KeyEscape, true, false, 1200u));
    CHECK(stack->PendingActionEvents().Size() == 1u);
    const uint64_t previousWorld = stack->GetWorldKey();
    host.retireTransientWindows = true;
    CHECK(restartAndRender());
    CHECK(stack->GetWorldKey() != previousWorld);
    CHECK(stack->GetStackDepth() == 2u && app.TopUiWindowId() == "title");
    CHECK(!stack->IsWindowAlive("tactical_overlay") && !stack->IsWindowAlive("pause_menu"));
    CHECK(stack->GetWindowState(overlay.handle) != ui::UiWindowState::Active);
    CHECK(stack->GetWindowState(pause.handle) != ui::UiWindowState::Active);
    OK(stack->GetWindowInfo("hud", preserved));
    CHECK(preserved.handle == base.handle && preserved.documentVersion == base.documentVersion);
    OK(app.FeedKey(KeyEscape, false, false, 1300u));
    CHECK(stack->PendingActionEvents().IsEmpty());
    // Reopening the same exclusive ID in the PopTo batch must invalidate its
    // former handle, including when the title was already open at tick zero.
    ui::UiWindowInfo firstTitle{};
    OK(stack->GetWindowInfo("title", firstTitle));
    CHECK(showPreviousValues("title"));
    CHECK(restartAndRender());
    CHECK(stack->GetStackDepth() == 2u && app.TopUiWindowId() == "title");
    OK(stack->GetWindowInfo("title", preserved));
    CHECK(!(preserved.handle == firstTitle.handle) && preserved.documentVersion != firstTitle.documentVersion);
    OK(app.PopUiWindow());
    request.windowId = "tactical_overlay";
    request.mode = ui::UiWindowMode::Overlay;
    OK(stack->PushWindow(request));
    OK(stack->GetWindowInfo("tactical_overlay", preserved));
    CHECK(!(preserved.handle == overlay.handle) && preserved.documentVersion != overlay.documentVersion);
    CHECK(stack->GetStackDepth() == 2u && stack->PendingActionEvents().IsEmpty());
    puts("PASS reset restores title bindings at tick zero after ordinary restart, PopTo and same-ID reopen");
    puts("PASS restart retains HUD, retires overlay and modal after explicit PopTo, discards stale keys");
    app.Shutdown();
    stack = nullptr;
    cfg.configureHud = nullptr;
    host.openWindow = false;
    cfg.rmlOverrideUtf8 = "<rml><body data-model='hud'><div>{{ counter }}</div></body></rml>";
    OK(app.Initialize(cfg));
    OK(WriteStep(app, host, *cfg.device, {UiWrite::Int, "hud", "counter"}));
    OK(app.RenderFrame());
    OK(cfg.device->WaitIdle());
    app.Shutdown();
    cfg.rmlOverrideUtf8 = {};
    puts("PASS deferred template types, exact UI names and values, atomic rejection and retry");
#else
    (void)host;
#endif
    return true;
}

// A live VFX output must follow an atlas replacement without restarting the effect.
// Retaining the old atlas until shutdown would mask this error on the Null backend.
bool CheckLiveVfxAtlas(AllocatorContext alloc, bool multi, bool staged) noexcept {
    constexpr char single[] = R"({
        "schema":1, "name":"atlas", "emitterId":3, "maxParticles":16,
        "lifetimeMin":1.0, "lifetimeMax":1.0, "spawnRate":0.0,
        "bursts":[{"time":0.0,"count":3}],
        "outputs":[{"type":"canvas_quad","sortingLayer":3,"zIndex":7,"textureKey":"sprite"}]
    })";
    constexpr char effect[] = R"({
        "schema":1, "assetGuid":21, "name":"two_atlases", "emitters":[
            {"name":"a", "emitterId":3, "maxParticles":16,
             "lifetimeMin":1.0, "lifetimeMax":1.0, "spawnRate":0.0,
             "bursts":[{"time":0.0,"count":3}],
             "outputs":[{"type":"canvas_quad","sortingLayer":3,"zIndex":7,"textureKey":"sprite"}]},
            {"name":"b", "emitterId":4, "maxParticles":16,
             "lifetimeMin":1.0, "lifetimeMax":1.0, "spawnRate":0.0,
             "bursts":[{"time":0.0,"count":5}],
             "outputs":[{"type":"canvas_quad","sortingLayer":3,"zIndex":7,"textureKey":"tex/sprite"}]}
        ]
    })";
    rhi::DeviceDesc desc{};
    desc.backend = rhi::BackendType::Null;
    desc.uploadRingBytes = 4u * 1024u * 1024u;
    auto first = rhi::NullDevice::Create(alloc, desc);
    auto second = rhi::NullDevice::Create(alloc, desc);
    CHECK(first && second);
    Host host;
    retry_test::BindingFailureAllocator fault(alloc);
    Runtime2DApp app;
    ProjectConfig cfg{};
    cfg.allocator = MakeAllocatorContext(fault);
    cfg.device = first.Value().Get();
    cfg.scriptHost = &host;
    cfg.gameId = "live_vfx_atlas";
    cfg.enableUi = false;
    cfg.workerThreadCount = 0u;
    cfg.simulationMode = SimulationMode::ScriptDriven;
    cfg.simulationModeExplicit = true;
    cfg.driverPolicy = DriverSelectionPolicy::ExplicitRequired;
    cfg.inputMappingPolicy = RuntimeInputMappingPolicy::ExplicitNoBindings;
    OK(app.Initialize(cfg));
    if (multi) {
        OK(app.LoadVfxEffectJson(effect));
    } else {
        OK(app.LoadVfxEmitterJson(single));
    }
    OK(app.StepFixedTicks(2u));
    const auto before = app.Snapshot();
    CHECK(before.vfxStepCount == 2u && before.vfxAliveParticles == (multi ? 8u : 3u));
    const uint64_t hash = app.ActiveVfxEmitterHash();
    auto redraw = [&]() noexcept -> bool {
        OK(cfg.device->WaitIdle());
        app.ReclaimRetiredTextures();
        cfg.device->Poll();
        OK(app.RenderFrame());
        OK(cfg.device->WaitIdle());
        const auto after = app.Snapshot();
        const auto stats = app.LastVfxRenderStats();
        CHECK(after.vfxStepCount == before.vfxStepCount && after.vfxAliveParticles == before.vfxAliveParticles);
        CHECK(app.ActiveVfxEmitterHash() == hash);
        CHECK(stats.bindingCount == (multi ? 2u : 1u));
        CHECK(stats.particlesTraversed == (multi ? 8u : 3u));
#if !defined(NOVA_SHIPPING) || !NOVA_SHIPPING
        CHECK(app.InspectVfxOutputTexture(0u, 0u) == app.Renderer()->SpriteAtlasTexture());
        if (multi) CHECK(app.InspectVfxOutputTexture(1u, 0u) == app.Renderer()->SpriteAtlasTexture());
#endif
        return true;
    };
    CHECK(redraw());
    const uint8_t pixels[] = {0, 11, 33, 255, 22, 44, 55, 255};
    auto replace = [&]() noexcept -> bool {
        if (staged) {
            auto stale = app.StageExternalSpriteUploadRGBA8(1u, 1u, {pixels, 4u});
            CHECK(stale);
            auto next = app.StageExternalSpriteUploadRGBA8(2u, 1u, {pixels, 8u});
            CHECK(next);
            OK(cfg.device->WaitIdle());
            CHECK(app.FinishStagedSpriteUpload(stale.Value()).Code() == ErrorCode::StaleLease);
            CHECK(redraw());
            OK(app.FinishStagedSpriteUpload(next.Value()));
        } else {
            CHECK(app.LoadExternalSpriteTextureRGBA8(2u, 1u, {pixels, 4u}).IsErr());
            CHECK(redraw());
            OK(app.LoadExternalSpriteTextureRGBA8(2u, 1u, {pixels, 8u}));
        }
        CHECK(redraw());
        return true;
    };
    CHECK(replace());
    app.OnDeviceLost();
    cfg.device = second.Value().Get();
    OK(app.RebindDevice(cfg.device));
    CHECK(redraw());
    CHECK(replace());
    OK(app.StepFixedTicks(1u));
    CHECK(app.Snapshot().vfxStepCount == before.vfxStepCount + 1u);
    if (multi && !staged) {
        const auto checkDraw = [&](unsigned, unsigned) noexcept {
            OK(cfg.device->WaitIdle());
            app.ReclaimRetiredTextures();
            cfg.device->Poll();
            OK(app.RenderFrame());
            OK(cfg.device->WaitIdle());
            return true;
        };
        CHECK(retry_test::CheckBindingRetry(app, fault, effect, 2u, 8u, checkDraw));
    }
    app.Shutdown();
    return true;
}

#if !defined(NOVA_SHIPPING) || !NOVA_SHIPPING
bool CheckNamedVfxTexture(AllocatorContext alloc, Span<const uint8_t> png) noexcept {
    constexpr char named[] = R"({
        "schema":1, "name":"named", "emitterId":3, "maxParticles":32,
        "lifetimeMin":1.0, "lifetimeMax":1.0, "spawnRate":0.0,
        "bursts":[{"time":0.0,"count":8}],
        "outputs":[{"type":"canvas_quad","textureKey":"assets/星.png","samplerKey":"linear","pipelineKey":"quad"}]
    })";
    constexpr char unknown[] = R"({
        "schema":1, "name":"missing", "emitterId":4, "maxParticles":16,
        "lifetimeMin":1.0, "lifetimeMax":1.0,
        "outputs":[{"type":"canvas_quad","textureKey":"assets/星.PNG"}]
    })";
    constexpr char invalidPipeline[] = R"({
        "schema":1, "name":"mismatch", "emitterId":7, "maxParticles":16,
        "lifetimeMin":1.0, "lifetimeMax":1.0,
        "outputs":[{"type":"canvas_quad","pipelineKey":"mesh"}]
    })";
    constexpr char invalidSampler[] = R"({
        "schema":1, "name":"typo", "emitterId":7, "maxParticles":16,
        "lifetimeMin":1.0, "lifetimeMax":1.0,
        "outputs":[{"type":"canvas_quad","samplerKey":"neerest"}]
    })";
    constexpr char builtin[] = R"({
        "schema":1, "name":"builtin", "emitterId":5, "maxParticles":16,
        "lifetimeMin":1.0, "lifetimeMax":1.0,
        "outputs":[{"type":"canvas_quad","textureKey":"tex/white"}]
    })";
    rhi::DeviceDesc desc{};
    desc.backend = rhi::BackendType::Null;
    desc.uploadRingBytes = 4u * 1024u * 1024u;
    auto first = rhi::NullDevice::Create(alloc, desc);
    auto second = rhi::NullDevice::Create(alloc, desc);
    CHECK(first && second);
    Host host;
    Runtime2DApp app;
    CHECK(!app.InspectVfxOutputTexture(0u, 0u).IsValid());
    ProjectConfig cfg{};
    cfg.allocator = alloc;
    cfg.device = first.Value().Get();
    cfg.scriptHost = &host;
    cfg.gameId = "live_vfx_named";
    cfg.enableUi = false;
    cfg.workerThreadCount = 0u;
    cfg.simulationMode = SimulationMode::ScriptDriven;
    cfg.simulationModeExplicit = true;
    cfg.driverPolicy = DriverSelectionPolicy::ExplicitRequired;
    cfg.inputMappingPolicy = RuntimeInputMappingPolicy::ExplicitNoBindings;
    char path[] = "assets/星.png";
    InitialProjectTexturePng images[] = {
        {kFirst, 1u, 1u, false, png, StringView(path)},
        {kSecond, 1u, 1u, false, png, StringView(path)}
    };
    cfg.initialProjectTextures = {images, 2u};
    OK(app.Initialize(cfg));
    CHECK(app.LoadVfxEmitterJson(named).Code() == ErrorCode::InvalidHandle);
    app.Shutdown();
    OK(cfg.device->WaitIdle());
    cfg.initialProjectTextures = {images, 1u};
    OK(app.Initialize(cfg));
    cfg.initialProjectTextures = {};
    images[0] = images[1] = {};
    path[0] = 'x';
    OK(app.LoadVfxEmitterJson(named));
    OK(app.StepFixedTicks(2u));
    const auto hash = app.ActiveVfxEmitterHash();
    const auto frame = app.Snapshot();
    CHECK(hash != 0u && frame.vfxAliveParticles == 8u && frame.vfxStepCount == 2u);
    CHECK(!app.InspectVfxOutputTexture(0u, 1u).IsValid());
    CHECK(!app.InspectVfxOutputTexture(1u, 0u).IsValid());
    auto redraw = [&]() noexcept -> bool {
        OK(cfg.device->WaitIdle());
        app.ReclaimRetiredTextures();
        cfg.device->Poll();
        const auto active = app.InspectVfxOutputTexture(0u, 0u);
        CHECK(active.IsValid() && active == app.Renderer()->ResolveProjectTexture(kFirst));
        CHECK(active != app.Renderer()->ParticleTexture());
        OK(app.RenderFrame());
        OK(cfg.device->WaitIdle());
        CHECK(app.ActiveVfxEmitterHash() == hash && app.Snapshot().vfxStepCount == frame.vfxStepCount);
        CHECK(app.Snapshot().vfxAliveParticles == 8u && app.LastVfxRenderStats().particlesTraversed == 8u);
        return true;
    };
    CHECK(redraw());
    const uint8_t pixels[] = {0, 11, 33, 255, 22, 44, 55, 255};
    auto replace = [&]() noexcept -> bool {
        const auto before = app.InspectVfxOutputTexture(0u, 0u);
        CHECK(app.LoadVfxEmitterJson(unknown).Code() == ErrorCode::InvalidHandle);
        CHECK(app.LoadVfxEmitterJson(invalidPipeline).Code() == ErrorCode::InvalidHandle);
        CHECK(app.LoadVfxEmitterJson(invalidSampler).Code() == ErrorCode::InvalidHandle);
        CHECK(app.UnregisterProjectTexture(kFirst).Code() == ErrorCode::InvalidState);
        CHECK(app.RegisterProjectTextureRGBA8(kFirst, 2u, 1u, {pixels, 4u}, false).IsErr());
        CHECK(app.InspectVfxOutputTexture(0u, 0u) == before && redraw());
        OK(app.RegisterProjectTextureRGBA8(kFirst, 2u, 1u, {pixels, 8u}, false));
        CHECK(app.InspectVfxOutputTexture(0u, 0u) != before && redraw());
        return true;
    };
    CHECK(replace());
    app.OnDeviceLost();
    CHECK(!app.InspectVfxOutputTexture(0u, 0u).IsValid());
    cfg.device = second.Value().Get();
    OK(app.RebindDevice(cfg.device));
    CHECK(redraw() && replace());
    OK(app.LoadVfxEmitterJson(named));
    CHECK(app.ActiveVfxEmitterHash() == hash);
    OK(app.LoadVfxEmitterJson(builtin));
    CHECK(app.InspectVfxOutputTexture(0u, 0u) == app.Renderer()->WhiteTexture());
    OK(app.UnregisterProjectTexture(kFirst));
    OK(app.RegisterProjectTextureRGBA8(kFirst, 2u, 1u, {pixels, 8u}, false));
    CHECK(app.LoadVfxEmitterJson(named).Code() == ErrorCode::InvalidHandle);
    CHECK(app.InspectVfxOutputTexture(0u, 0u) == app.Renderer()->WhiteTexture());
    app.Shutdown();
    CHECK(!app.InspectVfxOutputTexture(0u, 0u).IsValid());
    OK(cfg.device->WaitIdle());
    return true;
}
#endif

// Refuse just the large second table after the first page was staged. The
// original allocator stays alive through both cleanup and the retry.
struct AtlasFailureAllocator final : IAllocator {
    explicit AtlasFailureAllocator(AllocatorContext context) noexcept : parent(context) {}
    uint64_t InstanceId() const noexcept override {
        return id;
    }
    void* Allocate(size_t bytes, size_t alignment) noexcept override {
        if (armed && bytes == count * sizeof(ProjectAtlasTile) && alignment == alignof(ProjectAtlasTile)) {
            armed = false;
            return nullptr;
        }
        return parent.AllocateRaw(bytes, alignment);
    }
    bool Deallocate(void* ptr, size_t bytes, size_t alignment) noexcept override {
        return parent.DeallocateRaw(ptr, bytes, alignment);
    }
    static constexpr uint32_t count = 4096u;
    AllocatorContext parent;
    const uint64_t id = NextAllocatorInstanceId();
    bool armed = false;
};

bool CheckProjectAtlas(ProjectConfig cfg, Span<const uint8_t> png, rhi::IDevice& replacement) noexcept {
    AtlasFailureAllocator fault(cfg.allocator);
    cfg.allocator = MakeAllocatorContext(fault);
    Host host;
    Runtime2DApp app;
    cfg.scriptHost = &host;
    // Distinct IDs with matching low words, sparse indices and shared PNG bytes.
    ProjectAtlasTile left[] = {{0u, 0u, 0u, 1u, 1u}, {UINT32_MAX, 0u, 0u, 1u, 1u}};
    ProjectAtlasTile right{17u, 0u, 0u, 1u, 1u};
    InitialProjectTexturePng images[] = {
        {kFirst, 1u, 1u, false, png, {}, {left, 2u}},
        {kSecond, 1u, 1u, true, png, {}, {&right, 1u}},
    };
    cfg.initialProjectTextures = {images, 2u};
    auto invalid = [&](Span<const ProjectAtlasTile> bad) noexcept -> bool {
        images[1].tiles = bad;
        const auto init = app.Initialize(cfg);
        CHECK(init.Code() == ErrorCode::InvalidArgument && init.GetError().position == 2u);
        CHECK(host.resets == 0u && !app.IsInitialized());
        app.Shutdown();
        return true;
    };
    ProjectAtlasTile invalidTiles[] = {right, right};
    CHECK(invalid({invalidTiles, 2u}));
    invalidTiles[1].index = 16u;
    CHECK(invalid({invalidTiles, 2u}));
    invalidTiles[0].width = 0u;
    CHECK(invalid({invalidTiles, 1u}));
    invalidTiles[0].width = UINT32_MAX;
    CHECK(invalid({invalidTiles, 1u}));
    invalidTiles[0] = right;
    invalidTiles[0].y = UINT32_MAX;
    CHECK(invalid({invalidTiles, 1u}));

    Array<ProjectAtlasTile> capacity(cfg.allocator);
    CHECK(capacity.Reserve(4097u));
    for (uint32_t i = 0u; i <= 4096u; ++i) {
        CHECK(capacity.TryPushBack(ProjectAtlasTile{i * 2u, 0u, 0u, 1u, 1u}));
    }
    CHECK(invalid(capacity.AsSpan()));
    images[1].tiles = {capacity.Data(), AtlasFailureAllocator::count};
    host.texture = kSecond;
    host.tile = 2u * (AtlasFailureAllocator::count - 1u);
    fault.armed = true;
    const auto rejected = app.Initialize(cfg);
    CHECK(!fault.armed && rejected.Code() == ErrorCode::OutOfMemory && rejected.GetError().position == 2u);
    CHECK(rejected.GetError().message == StringView("initial project tiles"));
    CHECK(!app.IsInitialized() && host.resets == 0u);
    app.Shutdown();
    OK(app.Initialize(cfg));
    CHECK(host.resets == 1u);
    app.Shutdown();
    OK(cfg.device->WaitIdle());
    capacity.Reset();

    images[1].tiles = {&right, 1u};
    host.tile = 0u;
    CHECK(app.Initialize(cfg).Code() == ErrorCode::NotFound);
    CHECK(host.resets == 2u && !app.IsInitialized());
    app.Shutdown();

    host.texture = kFirst;
    OK(app.Initialize(cfg));
    CHECK(host.resets == 3u);
    cfg.initialProjectTextures = {};
    left[0] = left[1] = right = {};
    host.tile = UINT32_MAX;
    OK(app.StepFixedTicks(1u));
    OK(app.RenderFrame());
    OK(cfg.device->WaitIdle());

    host.texture = kSecond;
    const uint64_t before = app.Snapshot().simTick;
    CHECK(app.StepFixedTicks(1u).Code() == ErrorCode::NotFound);
    CHECK(app.Snapshot().simTick == before);
    app.ClearLastError();
    host.tile = 17u;
    host.reenter = &app;
    OK(app.StepFixedTicks(1u));
    CHECK(host.nestedRemove == ErrorCode::InvalidState && host.nestedReplace == ErrorCode::InvalidState);
    CHECK(app.Snapshot().simTick == before + 1u);
    host.reenter = nullptr;
    OK(app.RenderFrame());
    OK(cfg.device->WaitIdle());
    app.OnDeviceLost();
    CHECK(app.IsDeviceLost());
    cfg.device = &replacement;
    OK(app.RebindDevice(cfg.device));
    CHECK(!app.IsDeviceLost());
    CHECK(app.IsHostBlocked());
    OK(app.RenderFrame());
    CHECK(!app.IsHostBlocked());
    OK(cfg.device->WaitIdle());
    OK(app.StepFixedTicks(1u));
    OK(app.RenderFrame());
    OK(cfg.device->WaitIdle());

    const uint8_t pixels[] = {0u, 255u, 0u, 255u, 0u, 0u, 255u, 255u};
    CHECK(app.UnregisterProjectTexture(kSecond).Code() == ErrorCode::InvalidState);
    CHECK(app.RegisterProjectTextureRGBA8(kSecond, 2u, 1u, {pixels, 8u}).Code() == ErrorCode::InvalidArgument);
    OK(app.RegisterProjectTextureRGBA8(kSecond, 1u, 1u, {pixels, 4u}));
    host.tile = 0u;
    CHECK(app.StepFixedTicks(1u).Code() == ErrorCode::NotFound);
    app.ClearLastError();
    host.useUv = true;
    OK(app.StepFixedTicks(1u));
    OK(cfg.device->WaitIdle());
    host.useUv = false;
    host.sdf = true;
    OK(app.StepFixedTicks(1u));
    OK(cfg.device->WaitIdle());
    host.sdf = false;

    // Removing the first page moves the second one. Neither can inherit the other's table.
    OK(app.UnregisterProjectTexture(kFirst));
    OK(app.RegisterProjectTextureRGBA8(kFirst, 2u, 1u, {pixels, 8u}));
    CHECK(app.StepFixedTicks(1u).Code() == ErrorCode::NotFound);
    app.ClearLastError();
    host.tile = 17u;
    OK(app.StepFixedTicks(1u));
    OK(app.RenderFrame());
    OK(cfg.device->WaitIdle());
    host.texture = kFirst;
    host.tile = 33u;
    OK(app.StepFixedTicks(1u));
    OK(app.RenderFrame());
    OK(cfg.device->WaitIdle());
    app.Shutdown();
    OK(cfg.device->WaitIdle());
    return true;
}

bool Run(AllocatorContext alloc, rhi::IDevice& device, rhi::IDevice& replacement) noexcept {
    Host host;
    Runtime2DApp app;
    ProjectConfig cfg{};
    cfg.allocator = alloc;
    cfg.device = &device;
    cfg.scriptHost = &host;
    cfg.gameId = StringView("texture_reset");
    cfg.enableUi = false;
    cfg.headless = false;
    cfg.workerThreadCount = 0u;
    cfg.simulationMode = SimulationMode::ScriptDriven;
    cfg.simulationModeExplicit = true;
    cfg.driverPolicy = DriverSelectionPolicy::ExplicitRequired;
    cfg.inputMappingPolicy = RuntimeInputMappingPolicy::ExplicitNoBindings;

    OK(app.Initialize(cfg));
    CHECK(host.resets == 1u);
    app.Shutdown();
    host.texture = kFirst;
    const auto missing = app.Initialize(cfg);
    CHECK(missing.Code() == ErrorCode::NotFound && host.resets == 2u && !app.IsInitialized());
    app.Shutdown();

    // Both entries share bytes but have distinct 64-bit IDs with identical low words.
    // The second upload also uses the premultiplied path.
    uint8_t png[] = {
        137, 80, 78, 71, 13, 10, 26, 10, 0, 0, 0, 13, 73, 72, 68, 82, 0, 0, 0, 1, 0, 0, 0, 1,
        8, 6, 0, 0, 0, 31, 21, 196, 137, 0, 0, 0, 13, 73, 68, 65, 84, 120, 156, 99, 168, 151,
        147, 251, 15, 0, 3, 150, 1, 187, 142, 59, 228, 104, 0, 0, 0, 0, 73, 69, 78, 68, 174, 66, 96, 130
    };
#if !defined(NOVA_SHIPPING) || !NOVA_SHIPPING
    CHECK(CheckNamedVfxTexture(alloc, {png, sizeof(png)}));
#endif
    CHECK(CheckProjectAtlas(cfg, {png, sizeof(png)}, replacement));
    InitialProjectTexturePng images[65]{};
    images[0] = {kFirst, 1u, 1u, false, {png, sizeof(png)}};
    images[1] = {kSecond, 1u, 1u, true, {png, sizeof(png)}};
    const auto second = images[1];
    auto rejected = [&](uint32_t position) noexcept -> bool {
        const auto result = app.Initialize(cfg);
        CHECK(result.IsErr() && result.GetError().position == position);
        CHECK(!app.IsInitialized() && host.resets == 2u);
        app.Shutdown();
        OK(device.WaitIdle());
        return true;
    };
    cfg.initialProjectTextures = {images, 65u};
    CHECK(rejected(0u));
    cfg.initialProjectTextures = {images, 2u};
    images[1].assetId = 0u;
    CHECK(rejected(2u));
    images[1].assetId = kFirst;
    CHECK(rejected(2u));
    images[1] = second;
    images[1].width = 2u;
    CHECK(rejected(2u));
    images[1] = second;
    images[1].png = {png, 24u}; // Truncated after IHDR dimensions.
    CHECK(rejected(2u));
    images[1] = second;
    images[1].png = {};
    CHECK(rejected(2u));
    images[1] = second;
    OK(app.Initialize(cfg));
    CHECK(host.resets == 3u);
    cfg.initialProjectTextures = {};
    images[0] = images[1] = {};
    for (uint8_t& byte : png) byte = 0u;
    host.texture = kSecond;
    OK(app.StepFixedTicks(1u));
    OK(app.RenderFrame());
    OK(device.WaitIdle());
    app.OnDeviceLost();
    CHECK(app.IsDeviceLost());
    OK(app.RebindDevice(&replacement));
    CHECK(!app.IsDeviceLost());
    CHECK(app.IsHostBlocked() && host.steps == 1u);
    OK(app.RenderFrame());
    CHECK(!app.IsHostBlocked() && host.steps == 1u);
    OK(replacement.WaitIdle());
    OK(app.StepFixedTicks(1u));
    host.texture = kFirst;
    OK(app.StepFixedTicks(1u));
    CHECK(host.steps == 3u);
    OK(app.RenderFrame());
    OK(replacement.WaitIdle());
    app.Shutdown();
    OK(replacement.WaitIdle());
    cfg.device = &replacement;
    CHECK(CheckUiFiles(app, cfg, host));
    OK(replacement.WaitIdle());
    return true;
}
} // namespace

int main() {
    HeapAllocator heap;
    const auto alloc = heap.Context();
    rhi::DeviceDesc desc{};
    desc.backend = rhi::BackendType::Null;
    desc.uploadRingBytes = 4u * 1024u * 1024u;
    bool vfxOk = true;
    for (unsigned i = 0u; i < 4u; ++i) {
        if (!CheckLiveVfxAtlas(alloc, (i & 2u) != 0u, (i & 1u) != 0u)) vfxOk = false;
    }
    if (!vfxOk) return 1;
    auto first = rhi::NullDevice::Create(alloc, desc);
    auto second = rhi::NullDevice::Create(alloc, desc);
    if (first.IsErr() || second.IsErr() || !Run(alloc, *first.Value(), *second.Value())) return 1;
    first.Value().Reset();
    second.Value().Reset();
    if (heap.ActiveCount() || heap.ActiveBytes() || heap.InvalidDeallocationCount()) return 2;
    puts("PASS project texture and UI preloads, reset validation, rollback and device recovery");
    return 0;
}

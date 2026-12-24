#include <stdio.h>
#include <string.h>

#include "accounting/host_memory_trim.hpp"
#include "backends/null/null_device.hpp"
#include "catalog_texture_fixture.hpp"
#include "memory/allocator.hpp"
#include "presentation/assembly/runtime_presentation_bridge.hpp"
#include "runtime_app.hpp"
#include "script_world_api.hpp"

#include "../../asset/asset_manager.hpp"

namespace nova::runtime2d {
[[nodiscard]] MemoryTrimResult TrimRuntime2DHostMemory(Runtime2DApp& app, uint64_t targetBytes = UINT64_MAX) noexcept;
[[nodiscard]] asset::AssetManager::ResidencyBreakdown QueryRuntime2DAssetResidencyBreakdown(
    const Runtime2DApp& app) noexcept;
[[nodiscard]] Result<void> ConfigureRuntime2DAssetBudget(Runtime2DApp& app, uint64_t totalBudgetBytes,
                                                         uint64_t maxPinnedBytes) noexcept;
[[nodiscard]] Result<void> SetRuntime2DProjectTextureResidencyTier(Runtime2DApp& app, uint64_t assetId,
                                                                   asset::AssetResidencyTier tier) noexcept;
[[nodiscard]] Result<asset::ReadLease> AcquireRuntime2DProjectTextureLease(Runtime2DApp& app,
                                                                           uint64_t assetId) noexcept;
[[nodiscard]] Result<asset::ReloadTransaction> BeginRuntime2DProjectTextureReload(
    Runtime2DApp& app, uint64_t assetId, uint32_t width, uint32_t height, Span<const uint8_t> rgbaPixels,
    bool premultiplied = false) noexcept;
[[nodiscard]] Result<asset::AssetVersion> CommitRuntime2DProjectTextureReload(
    Runtime2DApp& app, const asset::ReloadTransaction& tx) noexcept;
} // namespace nova::runtime2d

namespace {
using namespace nova;
using namespace nova::rhi;
using namespace nova::runtime2d;
using namespace nova::runtime2d::presentation;

#define CHECK(test) do { if (!(test)) { fprintf(stderr, "FAIL %d %s\n", __LINE__, #test); return false; } } while (false)
#define OK(expr) do { auto status = (expr); if (status.IsErr()) { const auto& error = status.GetError(); \
    fprintf(stderr, "FAIL %d %s code=%u index=%u %.*s\n", __LINE__, #expr, static_cast<unsigned>(error.code), \
            error.position, static_cast<int>(error.message.Size()), error.message.Data()); return false; } } while (false)

using test_catalog::Catalog;
using test_catalog::kFirst;
using test_catalog::kSecond;
using test_catalog::UploadFault;

constexpr uint64_t kProject = 405u;
constexpr uint8_t kPixel[] = {1u, 3u, 7u, 255u};

struct Host final : IScriptHost2D {
    uint32_t resets = 0u;
    bool bindAtReset = false;
    uint64_t poseTexture = 0u;
    float poseScaleX = 1.0f;
    uint64_t actorTexture = 0u;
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
        ScriptSpawnEntityDesc actor{};
        actor.uuid = {1u, 91u};
        actor.local.x = actor.local.y = 48.0f;
        ++resets;
        auto queued = world.QueueSpawnEntity(actor);
        if (!queued || !bindAtReset) return queued;
        return StepWorld(world);
    }
    Result<void> StepWorld(IScriptWorldContext& world) noexcept override {
        if (actorTexture) {
            ScriptSpriteVisualDesc visual{};
            visual.textureAssetId = actorTexture;
            visual.visible = false;
            auto result = world.StageSpriteVisualByUuid({1u, 91u}, visual);
            if (!result) return result;
        }
        if (!poseTexture) return {};
        ScriptPresentationCmd spawn{};
        spawn.opcode = ScriptUnifiedOpCode::PresPrefabInstantiate;
        spawn.assetGuid = UINT64_C(0x1111222233334444);
        spawn.uuidHigh = 1u;
        spawn.uuidLow = 101u;
        spawn.f0 = spawn.f1 = 80.0f;
        spawn.f2 = spawn.f3 = 1.0f;
        auto node = world.StagePresentationCommand(spawn);
        if (node.IsErr()) return node.GetError();
        ScriptPresentationCmd sprite{};
        sprite.opcode = ScriptUnifiedOpCode::PresSpriteBind;
        sprite.targetLocalRef = node.Value();
        sprite.assetGuid = poseTexture;
        sprite.keyA = 1u;
        sprite.f2 = poseScaleX;
        sprite.f3 = 1.0f;
        auto bound = world.StagePresentationCommand(sprite);
        if (bound.IsErr()) return bound.GetError();
        return {};
    }
};

bool Bound(const Runtime2DApp& app, uint64_t id, uint32_t variant, uint64_t version, uint32_t width,
           bool premultiplied = false) noexcept {
    ProjectTextureSnapshot state{};
    CHECK(app.InspectProjectTexture(id, variant, state));
    CHECK(state.texture.IsValid() && state.texture == app.Renderer()->ResolveProjectTexture(id));
    CHECK(state.contentVersion == version && state.width == width && state.height == 1u);
    CHECK(state.premultiplied == premultiplied && state.deviceEpoch != 0u);
    return true;
}

// Validate the host boundary independently of a particular platform package.
struct Startup {
    const ProjectConfig& cfg;
    const Catalog& catalog;
    uint32_t calls = 0u;
    bool failAfterMount = false;
    bool cancelAfterMount = false;
    bool verified = false;

    static Result<void> Mount(void* state, Runtime2DApp& app) noexcept {
        auto& boot = *static_cast<Startup*>(state);
        ++boot.calls;
        if (!app.IsInitialized() || app.CommittedStepCount() != 0u || app.CanAcceptUiInput() ||
            app.CanAcceptGameplayInput() || app.Initialize(boot.cfg).IsOk() || app.Restart().IsOk() ||
            app.StepFixedTicks(1u).IsOk() || app.AdvanceFrame(0.0).IsOk() || app.RenderFrame().IsOk()) {
            return Error{ErrorCode::InvalidState, "Boot", "initialization boundary"};
        }
        const auto mounted = app.AutoMountPresentationPackage(boot.catalog.Request(false));
        if (!mounted) return mounted;
        boot.verified = true;
        if (boot.cancelAfterMount) app.Shutdown();
        if (boot.failAfterMount) return Error{ErrorCode::InvalidArgument, "Boot", "host rejected package", 63u};
        return {};
    }
};

bool StartupOrder(const ProjectConfig& cfg, Host& host, NullDevice& gpu) noexcept {
    Runtime2DApp app;
    Catalog catalog(cfg.allocator);
    CHECK(catalog.Build(kFirst, 2u, 7u, 3u, 2u));
    host.bindAtReset = true;
    host.poseTexture = kFirst;
    // Legacy ordering mounts too late for the initial sprite. The spawn and
    // its failed bind still produce separate receipts.
    OK(app.Initialize(cfg));
    CHECK(host.resets == 1u && QueryRuntimePresentationTelemetry(app).activeReceipts == 2u);
    OK(app.AutoMountPresentationPackage(catalog.Request(false)));
    OK(app.RenderFrame());
    CHECK(QueryRuntimePresentationTelemetry(app).extractedSpriteItems == 0u);
    OK(gpu.WaitIdle());
    app.Shutdown();

    Startup boot{cfg, catalog};
    boot.cancelAfterMount = boot.failAfterMount = true;
    const auto failed = app.InitializeWithPackage(cfg, Startup::Mount, &boot);
    CHECK(failed.Code() == ErrorCode::InvalidArgument && failed.GetError().position == 63u);
    CHECK(boot.verified && boot.calls == 1u && host.resets == 1u && !app.IsInitialized());
    OK(gpu.WaitIdle());
    CHECK(gpu.Stats().liveResources == 0u);
    boot.failAfterMount = false;
    CHECK(app.InitializeWithPackage(cfg, Startup::Mount, &boot).Code() == ErrorCode::InvalidState);
    CHECK(boot.calls == 2u && host.resets == 1u && !app.IsInitialized());
    OK(gpu.WaitIdle());
    CHECK(gpu.Stats().liveResources == 0u);
    boot.cancelAfterMount = false;
    OK(app.InitializeWithPackage(cfg, Startup::Mount, &boot));
    CHECK(Bound(app, kFirst, 7u, 3u, 2u));
    const auto initialWorld = app.ActiveWorldKey();
    for (uint32_t i = 0u; i != 2u; ++i) {
        if (i != 0u) {
            OK(app.Restart());
            CHECK(app.ActiveWorldKey() != initialWorld);
        }
        CHECK(host.resets == i + 2u && boot.calls == 3u && app.CommittedStepCount() == 0u);
        OK(app.RenderFrame());
        const auto trace = QueryRuntimePresentationTelemetry(app);
        CHECK(trace.catalogMountEpoch == 1u && trace.catalogRecordCount == 2u);
        CHECK(trace.extractedSpriteItems == 1u && trace.activeSpriteDraws == 1u);
        PresentationSpriteSnapshot sprite{};
        CHECK(app.InspectPresentationSprite(1u, 101u, 1u, sprite));
        CHECK(sprite.textureGuid == kFirst && sprite.world == app.ActiveWorldKey());
        OK(gpu.WaitIdle());
    }
    app.Shutdown();
    OK(gpu.WaitIdle());
    CHECK(gpu.Stats().liveResources == 0u);
    host.bindAtReset = false;
    host.poseTexture = 0u;
    puts("STARTUP catalog pre-reset sprite, callback failure, cancellation, retry and restart passed");
    return true;
}

bool RejectUndrawableResize(ProjectConfig cfg, NullDevice& gpu) noexcept {
    Host host;
    cfg.scriptHost = &host;
    Runtime2DApp app;
    OK(app.Initialize(cfg));
    Catalog catalog(cfg.allocator);
    CHECK(catalog.Build(kFirst, 2u, 0u, 3u, 8u));
    OK(app.AutoMountPresentationPackage(catalog.Request(false)));
    host.poseTexture = kSecond;
    host.poseScaleX = 3.0e37f; // An 8px extent fits. A 16px extent does not.
    OK(app.StepFixedTicks(1u));
    host.poseTexture = 0u;
    CHECK(QueryRuntimePresentationTelemetry(app).extractedSpriteItems == 1u);
    OK(gpu.WaitIdle());
    const auto previousA = app.Renderer()->ResolveProjectTexture(kFirst);
    const auto previousB = app.Renderer()->ResolveProjectTexture(kSecond);
    const auto live = gpu.LiveTextureCount();
    const auto epoch = app.QueryPresentationAutoMountReport().catalogMountEpoch;
    // The first upload succeeds. The second texture invalidates a live sprite.
    CHECK(catalog.Build(kFirst, 2u, 0u, 4u, 16u));
    CHECK(app.AutoMountPresentationPackage(catalog.Request(false)).Code() == ErrorCode::Overflow);
    CHECK(MountRuntimePresentationCatalog(app, catalog.bytes.AsSpan(), catalog.payload.AsSpan()).Code() ==
          ErrorCode::Overflow);
    OK(gpu.WaitIdle());
    CHECK(gpu.LiveTextureCount() == live && app.QueryPresentationAutoMountReport().catalogMountEpoch == epoch);
    CHECK(app.Renderer()->ResolveProjectTexture(kFirst) == previousA);
    CHECK(app.Renderer()->ResolveProjectTexture(kSecond) == previousB);
    CHECK(Bound(app, kFirst, 0u, 3u, 8u) && Bound(app, kSecond, 0u, 3u, 8u));
    OK(app.RenderFrame());
    OK(gpu.WaitIdle());
    CHECK(catalog.Build(kFirst, 2u, 0u, 4u, 8u));
    OK(app.AutoMountPresentationPackage(catalog.Request(false)));
    CHECK(Bound(app, kSecond, 0u, 4u, 8u));
    const auto retained = app.Renderer()->ResolveProjectTexture(kSecond);
    uint8_t pixels[16u * 4u]{};
    CHECK(app.RegisterProjectTextureRGBA8(kSecond, 16u, 1u, {pixels, sizeof(pixels)}).Code() == ErrorCode::Overflow);
    CHECK(app.Renderer()->ResolveProjectTexture(kSecond) == retained && Bound(app, kSecond, 0u, 4u, 8u));
    OK(app.RenderFrame());
    OK(gpu.WaitIdle());
    OK(app.RegisterProjectTextureRGBA8(kSecond, 4u, 1u, {pixels, 16u}));
    CHECK(Bound(app, kSecond, 0u, 1u, 4u));
    OK(app.RenderFrame());
    OK(gpu.WaitIdle());
    app.Shutdown();
    OK(gpu.WaitIdle());
    CHECK(gpu.Stats().liveResources == 0u);
    return true;
}

bool Exercise(AllocatorContext alloc, UploadFault& fault, NullDevice& gpu, NullDevice& replacement) noexcept {
    Host host;
    Runtime2DApp app;
    ProjectConfig cfg{};
    cfg.allocator = alloc;
    cfg.device = &gpu;
    cfg.scriptHost = &host;
    cfg.gameId = StringView("catalog_tx");
    cfg.initialSceneName = StringView("arena");
    cfg.initialLocale = StringView("en-US");
    cfg.enableUi = false;
    cfg.headless = false;
    cfg.workerThreadCount = 0u;
    cfg.simulationMode = SimulationMode::ScriptDriven;
    cfg.simulationModeExplicit = true;
    cfg.driverPolicy = DriverSelectionPolicy::ExplicitRequired;
    cfg.inputMappingPolicy = RuntimeInputMappingPolicy::ExplicitNoBindings;
    CHECK(StartupOrder(cfg, host, gpu));
    CHECK(RejectUndrawableResize(cfg, gpu));
    OK(app.Initialize(cfg));
    CHECK(app.SelectPresentationEffectPlan(static_cast<PresentationEffectMode>(255), true, true).Code() ==
          ErrorCode::InvalidArgument);
    OK(app.RegisterProjectTextureRGBA8(kProject, 1u, 1u, {kPixel, sizeof(kPixel)}, true));
    const auto projectHandle = app.Renderer()->ResolveProjectTexture(kProject);
    CHECK(projectHandle.IsValid());

    Catalog catalog(alloc);
    // The failed first attempt must not install a profile or shadow a project texture.
    CHECK(catalog.Build(kProject, 1u, 0u, 1u, 1u));
    CHECK(app.AutoMountPresentationPackage(catalog.Request(true)).Code() == ErrorCode::AlreadyExists);
    const auto firstFailure = app.QueryPresentationAutoMountReport();
    CHECK(firstFailure.rejectedCatalogMountCount == 1u && firstFailure.catalogMountEpoch == 0u);
    CHECK(!firstFailure.computeEnabled && !firstFailure.catalogMounted);
    CHECK(app.Renderer()->ResolveProjectTexture(kProject) == projectHandle);
    CHECK(Bound(app, kProject, 0u, 1u, 1u, true));
    CHECK(app.SelectPresentationEffectPlan(PresentationEffectMode::ForceGpu, true, false).IsErr());
    CHECK(catalog.Build(kFirst, 2u, 7u, 3u, 2u));
    OK(app.AutoMountPresentationPackage(catalog.Request(false)));
    CHECK(Bound(app, kFirst, 7u, 3u, 2u) && Bound(app, kSecond, 7u, 3u, 2u));
    ProjectTextureSnapshot state{};
    CHECK(!app.InspectProjectTexture(kFirst, 0u, state));
    const auto& renderer = *app.Renderer();
    const auto beforeA = renderer.ResolveProjectTexture(kFirst);
    const auto beforeB = renderer.ResolveProjectTexture(kSecond);
    CHECK(beforeA != beforeB && renderer.ProjectTextureCount() == 3u);
    host.poseTexture = kFirst;
    OK(app.StepFixedTicks(1u));
    host.poseTexture = 0u;
    OK(app.RenderFrame());
    const auto baseline = QueryRuntimePresentationTelemetry(app);
    CHECK(baseline.activeSpriteDraws == 1u && baseline.extractedSpriteItems == 1u);
    CHECK(baseline.catalogMountEpoch == 1u && baseline.catalogRecordCount == 2u);
    CHECK(baseline.committedPresentationOps == 2u && baseline.logicFingerprint != UINT64_C(0xCBF29CE484222325));
    CHECK(!app.InspectProjectTexture(kFirst, 0u, state));
    OK(gpu.WaitIdle());
    const auto liveTextures = gpu.LiveTextureCount();
    const auto liveViews = gpu.LiveTextureViewCount();
    const auto successes = gpu.Stats().submissionsSucceeded;
    const auto failures = gpu.Stats().submissionsFailed;

    CHECK(catalog.Build(kFirst, 2u, 7u, 9u, 5u));
    fault.device = &gpu;
    fault.after = successes + 1u;
    const auto refused = app.AutoMountPresentationPackage(catalog.Request(true));
    fault.device = nullptr;
    CHECK(refused.IsErr() && fault.fired);
    CHECK(gpu.Stats().submissionsSucceeded == successes + 1u && gpu.Stats().submissionsFailed == failures + 1u);
    OK(gpu.WaitIdle());
    CHECK(gpu.LiveTextureCount() == liveTextures && gpu.LiveTextureViewCount() == liveViews);
    const auto old = app.QueryPresentationAutoMountReport();
    CHECK(old.catalogMountEpoch == 1u && !old.computeEnabled && old.rejectedCatalogMountCount == 2u);
    CHECK(QueryRuntimePresentationTelemetry(app).logicFingerprint == baseline.logicFingerprint);
    CHECK(renderer.ResolveProjectTexture(kFirst) == beforeA && renderer.ResolveProjectTexture(kSecond) == beforeB);
    CHECK(Bound(app, kFirst, 7u, 3u, 2u) && Bound(app, kSecond, 7u, 3u, 2u));
    OK(app.RenderFrame());
    CHECK(QueryRuntimePresentationTelemetry(app).extractedSpriteItems == 1u);

    // Retry the very same candidate. No active facts, users or material slots are reset.
    OK(app.AutoMountPresentationPackage(catalog.Request(true)));
    const auto current = QueryRuntimePresentationTelemetry(app);
    CHECK(current.computeEnabled && current.catalogMountEpoch == 2u && current.logicFingerprint == baseline.logicFingerprint);
    CHECK(current.activeSpriteDraws == 1u && renderer.ResolveProjectTexture(kFirst) != beforeA);
    CHECK(renderer.ResolveProjectTexture(kSecond) != beforeB && renderer.ResolveProjectTexture(kProject) == projectHandle);
    CHECK(Bound(app, kFirst, 7u, 9u, 5u) && Bound(app, kSecond, 7u, 9u, 5u));
    const auto forced = app.SelectPresentationEffectPlan(PresentationEffectMode::ForceGpu, true, false);
    CHECK(forced.IsOk() && forced.Value() == PresentationEffectPlan::ComputeGpu);
    OK(app.ConfigurePresentationCapabilities(false, false, false));
    CHECK(app.SelectPresentationEffectPlan(PresentationEffectMode::ForceGpu, true, false).IsErr());
    CHECK(QueryRuntimePresentationTelemetry(app).logicFingerprint == baseline.logicFingerprint);

    // Deleting a live sprite (including via an empty catalog) or changing its variant is rejected.
    PresentationAutoMountRequest empty{};
    empty.explicitEmptyCatalog = true;
    CHECK(app.UnregisterProjectTexture(kFirst).Code() == ErrorCode::InvalidState);
    CHECK(app.RegisterProjectTextureRGBA8(kFirst, 1u, 1u, {kPixel, sizeof(kPixel)}).Code() == ErrorCode::InvalidState);
    CHECK(app.AutoMountPresentationPackage(empty).Code() == ErrorCode::InvalidState);
    CHECK(catalog.Build(kFirst, 2u, 8u, 10u, 5u));
    CHECK(MountRuntimePresentationCatalog(app, catalog.bytes.AsSpan(), catalog.payload.AsSpan()).Code() ==
          ErrorCode::InvalidState);
    CHECK(Bound(app, kFirst, 7u, 9u, 5u) && !app.InspectProjectTexture(kFirst, 8u, state));
    CHECK(app.QueryPresentationAutoMountReport().catalogMountEpoch == 2u);
    CHECK(app.InspectProjectTexture(kSecond, 7u, state));
    const auto epoch = state.deviceEpoch;
    OK(gpu.WaitIdle());
    app.OnDeviceLost();
    CHECK(!app.InspectProjectTexture(kSecond, 7u, state));
    OK(app.RebindDevice(&replacement));
    CHECK(app.InspectProjectTexture(kSecond, 7u, state) && state.deviceEpoch > epoch);
    CHECK(Bound(app, kProject, 0u, 1u, 1u, true));
    CHECK(Bound(app, kFirst, 7u, 9u, 5u) && Bound(app, kSecond, 7u, 9u, 5u));
    OK(app.AdvanceFrame(1.0 / 60.0));
    CHECK(QueryRuntimePresentationTelemetry(app).extractedSpriteItems == 1u);
    OK(app.Restart());
    CHECK(QueryRuntimePresentationTelemetry(app).activeSpriteDraws == 0u);

    // A hidden simulation sprite is still a user, independent of presentation draw requests.
    host.actorTexture = kFirst;
    OK(app.StepFixedTicks(1u));
    CHECK(app.AutoMountPresentationPackage(empty).Code() == ErrorCode::InvalidState);
    host.actorTexture = 0u;
    OK(app.Restart());
    // A successful explicit override detaches the cooked variant and survives catalog retirement.
    OK(app.RegisterProjectTextureRGBA8(kSecond, 1u, 1u, {kPixel, sizeof(kPixel)}, true));
    CHECK(!app.InspectProjectTexture(kSecond, 7u, state) && Bound(app, kSecond, 0u, 1u, 1u, true));
    OK(app.AutoMountPresentationPackage(empty));
    CHECK(!app.InspectProjectTexture(kFirst, 7u, state) && !renderer.ResolveProjectTexture(kFirst).IsValid());
    CHECK(Bound(app, kSecond, 0u, 1u, 1u, true) && Bound(app, kProject, 0u, 1u, 1u, true));
    CHECK(renderer.ProjectTextureCount() == 2u);
    OK(app.UnregisterProjectTexture(kProject));
    OK(app.UnregisterProjectTexture(kSecond));
    CHECK(renderer.ProjectTextureCount() == 0u);
    CHECK(!app.InspectProjectTexture(kSecond, 0u, state));

    // Full replacement must free candidate slots before reserving new ones.
    for (uint32_t i = 1u; i <= 3u; ++i) {
        const uint64_t start = 10000u * i;
        CHECK(catalog.Build(start, 64u, 0u, i, 1u, 1u));
        OK(MountRuntimePresentationCatalog(app, catalog.bytes.AsSpan(), catalog.payload.AsSpan()));
        CHECK(renderer.ProjectTextureCount() == 64u);
        CHECK(Bound(app, start, 0u, i, 1u) && Bound(app, start + 63u, 0u, i, 1u));
        CHECK(!app.InspectProjectTexture(start - 10000u, 0u, state));
        OK(replacement.WaitIdle());
    }
    CHECK(catalog.Build(40000u, 65u, 0u, 4u, 1u, 1u));
    CHECK(app.AutoMountPresentationPackage(catalog.Request(true)).Code() == ErrorCode::OutOfCapacity);
    CHECK(Bound(app, 30063u, 0u, 3u, 1u) && renderer.ProjectTextureCount() == 64u);
    constexpr uint8_t empty32[32] = {'N', 'P', 'A', 'C', 1};
    empty.catalogBytes = {empty32, sizeof(empty32)};
    OK(app.AutoMountPresentationPackage(empty));
    CHECK(renderer.ProjectTextureCount() == 0u && !app.InspectProjectTexture(30063u, 0u, state));
    CHECK(app.QueryPresentationAutoMountReport().explicitEmptyCatalog);
    // A pending external view is not an owner of the project row. Replacing
    // and removing a reused GUID must leave the old texture with the device.
    OK(replacement.WaitIdle());
    const auto baseTextures = replacement.LiveTextureCount();
    const auto baseViews = replacement.LiveTextureViewCount();
    const auto beforeStats = replacement.TextureRetirements();
    constexpr uint64_t reused = 71u;
    constexpr size_t kPinned = 72u;
    TextureViewHandle held[kPinned]{};
    TextureHandle parents[kPinned]{};
    for (size_t i = 0; i < kPinned; ++i) {
        if (i % 3u == 0u) {
            CHECK(catalog.Build(reused, 1u, 1u, i + 1u, 2u));
            OK(app.AutoMountPresentationPackage(catalog.Request(false)));
            CHECK(Bound(app, reused, 1u, i + 1u, 2u));
        } else {
            OK(app.RegisterProjectTextureRGBA8(reused, 1u, 1u, {kPixel, sizeof(kPixel)}, true));
            CHECK(Bound(app, reused, 0u, 1u, 1u, true));
        }
        parents[i] = renderer.ResolveProjectTexture(reused);
        auto pin = replacement.CreateTextureView(parents[i], {});
        CHECK(pin.IsOk());
        held[i] = pin.Value();
        if (i % 3u == 0u) {
            OK(app.AutoMountPresentationPackage(empty));
            CHECK(!app.InspectProjectTexture(reused, 1u, state));
        } else if (i % 3u == 1u) {
            // A rejected new upload must not transfer the current texture.
            replacement.SimulateNextSubmitFailure();
            CHECK(app.RegisterProjectTextureRGBA8(reused, 1u, 1u, {kPixel, sizeof(kPixel)}, false).IsErr());
            CHECK(renderer.ResolveProjectTexture(reused) == parents[i]);
            CHECK(Bound(app, reused, 0u, 1u, 1u, true));
            OK(app.RegisterProjectTextureRGBA8(reused, 1u, 1u, {kPixel, sizeof(kPixel)}, false));
            CHECK(renderer.ResolveProjectTexture(reused) != parents[i]);
            OK(app.UnregisterProjectTexture(reused));
        } else {
            OK(app.UnregisterProjectTexture(reused));
        }
        OK(replacement.WaitIdle());
        CHECK(!renderer.ResolveProjectTexture(reused).IsValid());
        CHECK(!app.InspectProjectTexture(reused, 0u, state));
        CHECK(replacement.TextureRetirements().pendingTextures == i + 1u);
        CHECK(replacement.LiveTextureCount() == baseTextures + i + 1u);
        CHECK(replacement.LiveTextureViewCount() == baseViews + i + 1u);
    }
    for (size_t i = kPinned; i > 0u; --i) {
        CHECK(replacement.GetTextureViewTexture(held[i - 1u]).Value() == parents[i - 1u]);
        OK(replacement.DestroyTextureView(held[i - 1u]));
    }
    replacement.Poll();
    CHECK(replacement.LiveTextureCount() == baseTextures && replacement.LiveTextureViewCount() == baseViews);
    CHECK(replacement.TextureRetirements().pendingTextures == 0u);
    CHECK(replacement.TextureRetirements().reclaimedTextures >= beforeStats.reclaimedTextures + kPinned);
    OK(app.RegisterProjectTextureRGBA8(reused, 1u, 1u, {kPixel, sizeof(kPixel)}, false));
    const auto last = renderer.ResolveProjectTexture(reused);
    auto shutdownView = replacement.CreateTextureView(last, {});
    CHECK(shutdownView.IsOk());
    OK(app.StepFixedTicks(1u));
    OK(app.RenderFrame());
    OK(replacement.WaitIdle());
    app.Shutdown();
    OK(gpu.WaitIdle());
    OK(replacement.WaitIdle());
    CHECK(replacement.TextureRetirements().pendingTextures == 1u);
    CHECK(replacement.GetTextureViewTexture(shutdownView.Value()).Value() == last);
    OK(replacement.DestroyTextureView(shutdownView.Value()));
    OK(replacement.WaitIdle());
    const auto afterStats = replacement.TextureRetirements();
    CHECK(afterStats.pendingTextures == 0u && afterStats.pendingViews == 0u);
    CHECK(!replacement.GetTextureDesc(last));
    printf("PROJECT_RETIRE held=72 failed_uploads=24 shutdown_early=1 pending=0 reclaimed=%llu views=%llu\n",
           static_cast<unsigned long long>(afterStats.reclaimedTextures - beforeStats.reclaimedTextures),
           static_cast<unsigned long long>(afterStats.reclaimedViews - beforeStats.reclaimedViews));
    CHECK(gpu.Stats().liveResources == 0u && replacement.Stats().liveResources == 0u);
    return true;
}

bool FillByteArray(Array<uint8_t>& out, size_t count, uint8_t value) noexcept {
    out.Clear();
    if (!out.Reserve(count)) return false;
    for (size_t i = 0u; i < count; ++i) {
        if (!out.TryPushBack(value)) return false;
    }
    return true;
}

bool BuildSizedSingleTextureCatalog(uint64_t guid, uint16_t width, uint16_t height,
                                    uint32_t variant, uint64_t version, Array<uint8_t>& outCat,
                                    Array<uint8_t>& outPayload) noexcept {
    outCat.Clear();
    outPayload.Clear();
    const uint64_t pixelBytes = static_cast<uint64_t>(width) * static_cast<uint64_t>(height) * 4u;
    const uint64_t recordSize64 = pixelBytes + asset::kNrg1HeaderBytes;
    if (width == 0u || height == 0u || recordSize64 > UINT32_MAX) return false;
    const uint32_t recordSize = static_cast<uint32_t>(recordSize64);
    if (!outCat.Reserve(32u + 84u) || !outPayload.Reserve(recordSize)) return false;
    const uint8_t hdr[asset::kNrg1HeaderBytes] = {
        'N', 'R', 'G', '1',
        static_cast<uint8_t>(width & 0xFFu),
        static_cast<uint8_t>((width >> 8u) & 0xFFu),
        static_cast<uint8_t>(height & 0xFFu),
        static_cast<uint8_t>((height >> 8u) & 0xFFu),
    };
    for (uint8_t b : hdr) {
        if (!outPayload.TryPushBack(b)) return false;
    }
    for (uint64_t i = 0u; i < pixelBytes; ++i) {
        if (!outPayload.TryPushBack(0x3Cu)) return false;
    }

    const auto digest = nova::runtime2d::presentation::ComputeSha256(outPayload.AsSpan());
    test_catalog::WriteLe32(outCat, nova::runtime2d::presentation::kNpacMagic);
    test_catalog::WriteLe16(outCat, nova::runtime2d::presentation::kNpacMajorV1);
    test_catalog::WriteLe16(outCat, nova::runtime2d::presentation::kNpacMinorV1);
    test_catalog::WriteLe32(outCat, 0u);
    test_catalog::WriteLe32(outCat, 1u);
    test_catalog::WriteLe32(outCat, 0u);
    test_catalog::WriteLe32(outCat, 1u);
    test_catalog::WriteLe64(outCat, 0u);
    test_catalog::WriteLe64(outCat, guid);
    test_catalog::WriteLe32(outCat, variant);
    test_catalog::WriteLe16(
        outCat, static_cast<uint16_t>(nova::runtime2d::presentation::PresentationAssetKind::Nrg1Texture));
    test_catalog::WriteLe16(outCat, 1u);
    test_catalog::WriteLe64(outCat, version);
    test_catalog::WriteLe64(outCat, 0u);
    test_catalog::WriteLe32(outCat, recordSize);
    test_catalog::WriteLe32(outCat, 0u);
    test_catalog::WriteLe32(outCat, 0u);
    test_catalog::WriteLe32(outCat, 0u);
    for (uint32_t j = 0u; j < 32u; ++j) {
        if (!outCat.TryPushBack(digest.bytes[j])) return false;
    }
    test_catalog::WriteLe32(outCat, 0u);
    return outCat.Size() == 32u + 84u && outPayload.Size() == recordSize;
}

uint64_t QueryRenderDomainActiveBytes(const Runtime2DApp& app) noexcept {
    TrackedMemorySnapshot snap{};
    if (!app.CopyMemorySnapshot(snap) || snap.domainCount <= 2u) {
        return UINT64_MAX;
    }
    return snap.domains[2].activeBytes;
}

bool TextureBudgetAnd2048Acceptance(AllocatorContext alloc) noexcept {
    DeviceDesc desc{};
    desc.backend = BackendType::Null;
    desc.uploadRingBytes = 64u * 1024u * 1024u;
    auto gpuRes = NullDevice::Create(alloc, desc);
    CHECK(gpuRes.IsOk());
    auto& gpu = *gpuRes.Value();

    Host host;
    Runtime2DApp app;
    ProjectConfig cfg{};
    cfg.allocator = alloc;
    cfg.device = &gpu;
    cfg.scriptHost = &host;
    cfg.gameId = StringView("core03_budget");
    cfg.initialSceneName = StringView("arena");
    cfg.initialLocale = StringView("en-US");
    cfg.enableUi = false;
    cfg.headless = false;
    cfg.workerThreadCount = 0u;
    cfg.simulationMode = SimulationMode::ScriptDriven;
    cfg.simulationModeExplicit = true;
    cfg.driverPolicy = DriverSelectionPolicy::ExplicitRequired;
    cfg.inputMappingPolicy = RuntimeInputMappingPolicy::ExplicitNoBindings;
    OK(app.Initialize(cfg));

    constexpr uint64_t kTex2048 = 91001u;
    constexpr uint64_t kTexOversize = 91002u;
    constexpr uint64_t kTexSmall = 91003u;
    constexpr uint32_t kDim2048 = 2048u;
    constexpr uint64_t kPixels2048 = static_cast<uint64_t>(kDim2048) * static_cast<uint64_t>(kDim2048) * 4u;
    constexpr uint64_t kNrg2048 = kPixels2048 + asset::kNrg1HeaderBytes;

    // 1) Default budget accepts valid 2048x2048 RGBA8 (16,777,224 B NRG1), pinning, and transactional hot-reload.
    Array<uint8_t> px2048(alloc);
    CHECK(FillByteArray(px2048, static_cast<size_t>(kPixels2048), 0x42u));
    OK(app.RegisterProjectTextureRGBA8(kTex2048, kDim2048, kDim2048, px2048.AsSpan(), false));
    OK(gpu.WaitIdle());
    const auto tex2048HandleV1 = app.Renderer()->ResolveProjectTexture(kTex2048);
    CHECK(tex2048HandleV1.IsValid());
    auto lease2048V1 = AcquireRuntime2DProjectTextureLease(app, kTex2048);
    OK(lease2048V1);
    CHECK(lease2048V1.Value().Bytes().Size() == kNrg2048);
    CHECK(lease2048V1.Value().Bytes()[asset::kNrg1HeaderBytes] == 0x42u);
    OK(SetRuntime2DProjectTextureResidencyTier(app, kTex2048, asset::AssetResidencyTier::Pinned));

    // Hot-reload 2048x2048 inside default 2x budget while holding v1 lease -> commits cleanly, v1 retired & freed.
    memset(px2048.Data(), 0x79, px2048.Size());
    auto reloadTx = BeginRuntime2DProjectTextureReload(app, kTex2048, kDim2048, kDim2048, px2048.AsSpan(), false);
    OK(reloadTx);
    auto reloadVer = CommitRuntime2DProjectTextureReload(app, reloadTx.Value());
    OK(reloadVer);
    OK(gpu.WaitIdle());
    CHECK(QueryRuntime2DAssetResidencyBreakdown(app).retiredLeaseBytes == kNrg2048);
    CHECK(lease2048V1.Value().Bytes()[asset::kNrg1HeaderBytes] == 0x42u);
    lease2048V1.Value() = asset::ReadLease{};
    CHECK(QueryRuntime2DAssetResidencyBreakdown(app).retiredLeaseBytes == 0u);
    auto lease2048V2 = AcquireRuntime2DProjectTextureLease(app, kTex2048);
    OK(lease2048V2);
    CHECK(lease2048V2.Value().Bytes()[asset::kNrg1HeaderBytes] == 0x79u);
    lease2048V2.Value() = asset::ReadLease{};

    // Trim idle scratch before verifying zero scratch drift on over-budget / oversized rejections!
    (void)TrimRuntime2DHostMemory(app, UINT64_MAX);
    const auto tex2048HandleV2 = app.Renderer()->ResolveProjectTexture(kTex2048);
    CHECK(tex2048HandleV2.IsValid() && tex2048HandleV2 != tex2048HandleV1);

    // 2) Oversized 2049x2048 (16,785,416 B > 16,777,224 B) is rejected fail-closed with 0 render2d scratch drift,
    //    preserving prior 2048x2048 texture & ledger, and next valid op succeeds.
    Array<uint8_t> pxOversize(alloc);
    CHECK(FillByteArray(pxOversize, 2049u * 2048u * 4u, 0xAAu));

    const auto bdBeforeOver = QueryRuntime2DAssetResidencyBreakdown(app);
    const uint64_t renderBeforeOver = QueryRenderDomainActiveBytes(app);
    CHECK(renderBeforeOver != UINT64_MAX);
    CHECK(app.RegisterProjectTextureRGBA8(kTexOversize, 2049u, 2048u, pxOversize.AsSpan(), false).Code() ==
          ErrorCode::OutOfCapacity);
    CHECK(BeginRuntime2DProjectTextureReload(app, kTex2048, 2049u, 2048u, pxOversize.AsSpan(), false).Code() ==
          ErrorCode::OutOfCapacity);
    const auto bdAfterOver = QueryRuntime2DAssetResidencyBreakdown(app);
    const uint64_t renderAfterOver = QueryRenderDomainActiveBytes(app);
    CHECK(renderAfterOver == renderBeforeOver);
    CHECK(bdAfterOver.totalResidentBytes == bdBeforeOver.totalResidentBytes);
    CHECK(bdAfterOver.pendingStagingBytes == 0u);
    CHECK(app.Renderer()->ResolveProjectTexture(kTex2048) == tex2048HandleV2);
    CHECK(!app.Renderer()->ResolveProjectTexture(kTexOversize).IsValid());

    // Oversized catalog NRG1 (2049x2048) is rejected cleanly with rollback; valid 2048x2048 catalog mounts cleanly.
    {
        Array<uint8_t> catBytes(alloc);
        Array<uint8_t> catPayload(alloc);
        CHECK(BuildSizedSingleTextureCatalog(91010u, 2049u, 2048u, 0u, 1u, catBytes, catPayload));
        CHECK(MountRuntimePresentationCatalog(app, catBytes.AsSpan(), catPayload.AsSpan()).Code() ==
              ErrorCode::OutOfCapacity);
        CHECK(!app.Renderer()->ResolveProjectTexture(91010u).IsValid());
        CHECK(app.Renderer()->ResolveProjectTexture(kTex2048) == tex2048HandleV2);

        CHECK(BuildSizedSingleTextureCatalog(91011u, 2048u, 2048u, 0u, 1u, catBytes, catPayload));
        OK(MountRuntimePresentationCatalog(app, catBytes.AsSpan(), catPayload.AsSpan()));
        OK(gpu.WaitIdle());
        CHECK(app.Renderer()->ResolveProjectTexture(91011u).IsValid());
        PresentationAutoMountRequest empty{};
        empty.explicitEmptyCatalog = true;
        OK(app.AutoMountPresentationPackage(empty));
        OK(gpu.WaitIdle());
        CHECK(!app.Renderer()->ResolveProjectTexture(91011u).IsValid());
    }
    pxOversize.Reset();

    // Next valid operation after rejection succeeds cleanly.
    Array<uint8_t> pxSmall(alloc);
    CHECK(FillByteArray(pxSmall, 32u * 32u * 4u, 0x55u));
    OK(app.RegisterProjectTextureRGBA8(kTexSmall, 32u, 32u, pxSmall.AsSpan(), false));
    OK(gpu.WaitIdle());
    CHECK(app.Renderer()->ResolveProjectTexture(kTexSmall).IsValid());

    // Clear 2048^2 and small textures before testing dynamic ConfigureRuntime2DAssetBudget raise/lower/unlimited.
    OK(app.UnregisterProjectTexture(kTex2048));
    OK(app.UnregisterProjectTexture(kTexSmall));
    (void)TrimRuntime2DHostMemory(app, UINT64_MAX);
    OK(gpu.WaitIdle());
    px2048.Reset();

    // 3) ConfigureRuntime2DAssetBudget raise (64 MiB / 32 MiB), unlimited (0, 0), and lower enforcement!
    constexpr uint64_t kBudget64M = UINT64_C(64) * 1024u * 1024u;
    constexpr uint64_t kPinned32M = UINT64_C(32) * 1024u * 1024u;
    OK(ConfigureRuntime2DAssetBudget(app, kBudget64M, kPinned32M));
    const auto raisedBd = QueryRuntime2DAssetResidencyBreakdown(app);
    CHECK(raisedBd.totalBudgetBytes == kBudget64M && raisedBd.maxPinnedBytes == kPinned32M);

    // 3 x 12 MiB textures (1024x3072 = 12,582,920 B NRG1 each; 3x = 37,748,760 B <= 64 MiB) MUST succeed!
    Array<uint8_t> px12M(alloc);
    CHECK(FillByteArray(px12M, 1024u * 3072u * 4u, 0x24u));
    OK(app.RegisterProjectTextureRGBA8(92001u, 1024u, 3072u, px12M.AsSpan(), false));
    OK(gpu.WaitIdle());
    OK(app.RegisterProjectTextureRGBA8(92002u, 1024u, 3072u, px12M.AsSpan(), false));
    OK(gpu.WaitIdle());
    OK(app.RegisterProjectTextureRGBA8(92003u, 1024u, 3072u, px12M.AsSpan(), false));
    OK(gpu.WaitIdle());
    CHECK(QueryRuntime2DAssetResidencyBreakdown(app).totalResidentBytes >= UINT64_C(3) * (1024u * 3072u * 4u + 8u));

    // Pinning 2 x 12 MiB (25,165,840 B <= 32 MiB) MUST succeed; 3rd pin (37.7 MiB > 32 MiB) fails closed!
    OK(SetRuntime2DProjectTextureResidencyTier(app, 92001u, asset::AssetResidencyTier::Pinned));
    OK(SetRuntime2DProjectTextureResidencyTier(app, 92002u, asset::AssetResidencyTier::Pinned));
    CHECK(SetRuntime2DProjectTextureResidencyTier(app, 92003u, asset::AssetResidencyTier::Pinned).Code() ==
          ErrorCode::OutOfCapacity);

    // Lowering below current residency or current pinned fails closed with limits untouched.
    CHECK(ConfigureRuntime2DAssetBudget(app, UINT64_C(16) * 1024u * 1024u, kPinned32M).Code() ==
          ErrorCode::InvalidArgument);
    CHECK(ConfigureRuntime2DAssetBudget(app, UINT64_C(20) * 1024u * 1024u, UINT64_C(16) * 1024u * 1024u).Code() ==
          ErrorCode::OutOfCapacity);
    CHECK(ConfigureRuntime2DAssetBudget(app, kBudget64M, UINT64_C(16) * 1024u * 1024u).Code() ==
          ErrorCode::OutOfCapacity);
    CHECK(QueryRuntime2DAssetResidencyBreakdown(app).totalBudgetBytes == kBudget64M);

    // Lowering to resident + 2 MiB rejects a 4 MiB (1024x1024) texture with 0 scratch drift, then small succeeds.
    (void)TrimRuntime2DHostMemory(app, UINT64_MAX);
    // Keep only pinned 92001 & 92002 (25.1 MiB); tighten budget to resident + 2 MiB.
    const auto tightBase = QueryRuntime2DAssetResidencyBreakdown(app);
    OK(ConfigureRuntime2DAssetBudget(app, tightBase.totalResidentBytes + UINT64_C(2) * 1024u * 1024u,
                                     tightBase.totalTierPinnedBytes + UINT64_C(1) * 1024u * 1024u));
    Array<uint8_t> px4M(alloc);
    CHECK(FillByteArray(px4M, 1024u * 1024u * 4u, 0x66u));
    const uint64_t renderBeforeTight = QueryRenderDomainActiveBytes(app);
    CHECK(app.RegisterProjectTextureRGBA8(92004u, 1024u, 1024u, px4M.AsSpan(), false).Code() ==
          ErrorCode::OutOfCapacity);
    CHECK(QueryRenderDomainActiveBytes(app) == renderBeforeTight);
    // Next valid small texture fits in the 2 MiB headroom and succeeds!
    OK(app.RegisterProjectTextureRGBA8(92005u, 32u, 32u, pxSmall.AsSpan(), false));
    OK(gpu.WaitIdle());

    // Unlimited (0, 0) allows loading 4 MiB texture and pinning it!
    OK(ConfigureRuntime2DAssetBudget(app, 0u, 0u));
    OK(app.RegisterProjectTextureRGBA8(92004u, 1024u, 1024u, px4M.AsSpan(), false));
    OK(gpu.WaitIdle());
    OK(SetRuntime2DProjectTextureResidencyTier(app, 92004u, asset::AssetResidencyTier::Pinned));

    px4M.Reset();
    px12M.Reset();
    pxSmall.Reset();
    app.Shutdown();
    OK(gpu.WaitIdle());
    CHECK(gpu.Stats().liveResources == 0u);
    puts("CORE03_BUDGET 2048x2048_ok=1 oversize_rejected=1 budget_sync=1 zero_scratch_drift=1 leaks=0");
    return true;
}

bool Run(AllocatorContext alloc) noexcept {
    UploadFault fault{alloc};
    DeviceDesc desc{};
    desc.backend = BackendType::Null;
    auto gpu = NullDevice::Create(alloc, desc);
    auto replacement = NullDevice::Create(alloc, desc);
    CHECK(gpu && replacement);
    if (!Exercise(fault.Context(), fault, *gpu.Value(), *replacement.Value())) return false;
    return TextureBudgetAnd2048Acceptance(alloc);
}
} // namespace

int main() {
    HeapAllocator heap;
    if (!Run(heap.Context())) return 1;
    if (heap.ActiveBytes() || heap.ActiveCount()) return 2;
    printf("PASS catalog upload rollback, retry, profile, live references, device rebind, "
           "3 x 64 replacements, explicit overrides, empty catalogs and zero leaks\n");
    return 0;
}

// C22 material transactions. With two paths from the TD-025 Slang fixture,
// also exercise the public package APIs and draw via the host NullDevice.
#include "backends/null/null_device.hpp"
#include "catalog_texture_fixture.hpp"
#include "presentation/assembly/material_pipeline_registry.hpp"
#include "presentation/assembly/runtime_presentation_bridge.hpp"
#include "runtime_app.hpp"
#include "script_world_api.hpp"

#include <stdio.h>

namespace {
using namespace nova;
using namespace nova::rhi;
using namespace nova::runtime2d;
using namespace nova::runtime2d::presentation;

#define CHECK(expr) do { if (!(expr)) { fprintf(stderr, "FAIL %d %s\n", __LINE__, #expr); return false; } } while (0)

MaterialPipelineDesc Manual(uint32_t id, RenderPipelineHandle pipeline) {
    MaterialPipelineDesc d{};
    d.materialSlotId = id;
    d.pipeline = pipeline;
    d.materialId = StringView("manual");
    d.passId = StringView("main");
    d.vsLayoutSha256.bytes[0] = d.fsLayoutSha256.bytes[0] = d.materialLayoutSha256.bytes[0] = 1;
    return d;
}

bool Registry(AllocatorContext alloc) {
    struct Gate {
        AllocatorContext heap;
        bool reject = false;
    } gate{alloc};
    const AllocatorContext guarded{
        &gate,
        [](void* state, size_t size, size_t alignment) noexcept -> void* {
            auto& g = *static_cast<Gate*>(state);
            return g.reject ? nullptr : g.heap.AllocateRaw(size, alignment);
        },
        [](void* state, void* data, size_t size, size_t alignment) noexcept {
            return static_cast<Gate*>(state)->heap.DeallocateRaw(data, size, alignment);
        },
        NextAllocatorInstanceId()};
    MaterialPipelineRegistry live;
    CHECK(live.Initialize(guarded, 2));
    auto first = Manual(10, RenderPipelineHandle(1));
    first.deviceGeneration = 7;
    CHECK(live.RegisterOrUpdate(first));
    live.InvalidateDeviceGeneration(7);
    CHECK(live.RegisterOrUpdate(Manual(20, RenderPipelineHandle(2))));
    MaterialPipelineRegistry staged;
    gate.reject = true;
    CHECK(staged.StageFrom(live).Code() == ErrorCode::OutOfMemory && !staged.IsInitialized());
    CHECK(live.Initialize(guarded, 3).Code() == ErrorCode::OutOfMemory);
    CHECK(live.Capacity() == 2 && live.StaleCount() == 1 && live.ActiveCount() == 1);
    gate.reject = false;
    CHECK(staged.StageFrom(live));
    CHECK(staged.Find(10) && staged.Find(10)->stale && staged.TotalCount() == 2);
    CHECK(staged.Unregister(20));
    CHECK(staged.RegisterOrUpdate(Manual(30, RenderPipelineHandle(3))));
    CHECK(staged.RegisterOrUpdate(Manual(40, RenderPipelineHandle(4))).Code() == ErrorCode::OutOfCapacity);
    CHECK(!live.Find(30) && live.Find(20) && live.Find(20)->pipeline.value == 2);
    CHECK(live.StaleCount() == 1 && live.ActiveCount() == 1);
    MaterialPipelineRegistry retry;
    CHECK(retry.StageFrom(live));
    CHECK(retry.Unregister(20));
    CHECK(retry.RegisterOrUpdate(Manual(50, RenderPipelineHandle(5))));
    live.CommitStaged(std::move(retry));
    CHECK(live.Find(10) && live.Find(10)->stale && live.Find(50) && live.Find(50)->pipeline.value == 5);
    CHECK(!live.Find(20));

    int keys[kMaxAttachedRuntimeApps + 2]{};
    for (size_t i = 0; i + 1 < kMaxAttachedRuntimeApps; ++i) CHECK(BindAppMaterialRegistry(&keys[i], &live));
    const auto* app = &keys[kMaxAttachedRuntimeApps];
    const auto* renderer = app + 1;
    CHECK(BindAppMaterialRegistryPair(app, renderer, live).Code() == ErrorCode::OutOfCapacity);
    CHECK(!LookupAppMaterialRegistry(app) && !LookupAppMaterialRegistry(renderer));
    unsigned shutdownCount = 0;
    AppLifecycleCallbacks cb{};
    cb.userData = &shutdownCount;
    cb.onShutdown = [](void* data) noexcept { ++*static_cast<unsigned*>(data); };
    CHECK(SetAppLifecycleCallbacks(renderer, cb));
    CHECK(BindAppMaterialRegistryPair(&keys[0], app, staged).Code() == ErrorCode::OutOfCapacity);
    CHECK(LookupAppMaterialRegistry(&keys[0]) == &live && !LookupAppMaterialRegistry(app));
    UnbindAppMaterialRegistry(&keys[0]);
    CHECK(BindAppMaterialRegistryPair(app, renderer, live));
    CHECK(LookupAppMaterialRegistry(app) == &live && LookupAppMaterialRegistry(renderer) == &live);
    CHECK(BindAppMaterialRegistryPair(app, renderer, staged));
    CHECK(LookupAppMaterialRegistry(app) == &staged && LookupAppMaterialRegistry(renderer) == &staged);
    for (auto& key : keys) UnbindAppMaterialRegistry(&key);
    CHECK(shutdownCount == 1);
    return true;
}

bool Read(const char* path, Array<uint8_t>& bytes) {
#if defined(_MSC_VER)
    FILE* file = nullptr;
    if (fopen_s(&file, path, "rb") != 0) return false;
#else
    FILE* file = fopen(path, "rb");
#endif
    if (!file) return false;
    const auto length = fseek(file, 0, SEEK_END) == 0 ? ftell(file) : -1L;
    if (length <= 0 || fseek(file, 0, SEEK_SET) || !bytes.Reserve(static_cast<size_t>(length))) {
        fclose(file);
        return false;
    }
    for (int c = fgetc(file); c != EOF; c = fgetc(file)) {
        if (!bytes.TryPushBack(static_cast<uint8_t>(c))) {
            fclose(file);
            return false;
        }
    }
    const bool ok = !ferror(file) && !bytes.IsEmpty();
    return fclose(file) == 0 && ok;
}

struct Host final : IScriptHost2D {
    bool textured = false;
    Result<void> LoadSource(StringView, StringView) noexcept override { return Result<void>::Success(); }
    Result<void> TryReload(StringView, StringView) noexcept override { return Result<void>::Success(); }
    Result<void> Step(const ScriptTickInput&, ScriptTickOutput&) noexcept override { return Result<void>::Success(); }
    Result<void> ExportState(Span<ScriptFieldKV>, uint32_t& count) const noexcept override {
        count = 0;
        return Result<void>::Success();
    }
    Result<void> ImportState(Span<const ScriptFieldKV>) noexcept override { return Result<void>::Success(); }
    Result<void> Reset() noexcept override { return Result<void>::Success(); }
    uint32_t CurrentVersion() const noexcept override { return 1; }
    uint32_t BindingFailureCount() const noexcept override { return 0; }
    bool SupportsWorldContext() const noexcept override { return true; }
    Result<void> ResetWorld(IScriptWorldContext& world) noexcept override {
        for (uint32_t i = 1; i <= 2; ++i) {
            ScriptSpawnEntityDesc sprite{};
            sprite.uuid = {0, i};
            sprite.local = ScriptTransform2D{150.0f * i, 90, 0, 1, 1};
            sprite.width = sprite.height = 32;
            sprite.kind = i;
            auto result = world.QueueSpawnEntity(sprite);
            if (!result) return result;
        }
        return Result<void>::Success();
    }
    Result<void> StepWorld(IScriptWorldContext& world) noexcept override {
        ScriptSpriteVisualDesc visual{};
        visual.visible = true;
        visual.colorRgba = 0xffffffffu;
        visual.blend = ScriptBlendMode::Alpha;
        visual.sampler = ScriptSamplerMode::Nearest;
        visual.materialSlotId = 1;
        if (textured) visual.textureAssetId = test_catalog::kFirst;
        auto result = world.StageSpriteVisualByUuid({0, 1}, visual);
        if (!result) return result;
        visual.materialSlotId = 100;
        if (textured) visual.textureAssetId = test_catalog::kSecond;
        visual.zOrder = 1;
        return world.StageSpriteVisualByUuid({0, 2}, visual);
    }
};

// Test-only fault gate. The NullDevice allocates through the parent heap so
// these failures can only affect runtime-side staging, not device execution.
struct LateStageFault {
    AllocatorContext heap;
    NullDevice* gpu = nullptr;
    uint64_t pipelineTarget = 0;
    uint64_t submitTarget = 0;
    uint32_t mode = 0;
    size_t rejectedBytes = 0;
    AllocatorContext Context() noexcept {
        return {this, [](void* state, size_t bytes, size_t alignment) noexcept -> void* {
            auto& self = *static_cast<LateStageFault*>(state);
            if ((self.mode == 1 && self.gpu->LiveRenderPipelineCount() >= self.pipelineTarget) ||
                (self.mode == 2 && self.gpu->Stats().submissionsSucceeded >= self.submitTarget)) {
                self.rejectedBytes = bytes;
                self.mode = 0;
                return nullptr;
            }
            return self.heap.AllocateRaw(bytes, alignment);
        }, [](void* state, void* data, size_t bytes, size_t alignment) noexcept {
            return static_cast<LateStageFault*>(state)->heap.DeallocateRaw(data, bytes, alignment);
        }, heap.instanceId};
    }
};

// Exercise the actual TD-025 package and two NRG1s in the same transaction.
// Both textures have identical low 32 bits, so compare the full GUID and handle.
bool JointPackage(ProjectConfig cfg, NullDevice& gpu, Span<const uint8_t> json, Span<const uint8_t> nvsh,
                  bool injectAllocationFailures = false) {
    LateStageFault gate{cfg.allocator, &gpu};
    test_catalog::UploadFault fault{injectAllocationFailures ? gate.Context() : cfg.allocator};
    Host host;
    host.textured = true;
    cfg.allocator = fault.Context();
    cfg.scriptHost = &host;
    cfg.inputMappingPolicy = RuntimeInputMappingPolicy::ExplicitNoBindings;
    constexpr uint64_t ids[] = {test_catalog::kFirst, test_catalog::kSecond};
    constexpr uint32_t slots[] = {1u, 100u};
    ProjectMaterialMountSpec specs[2]{};
    for (uint32_t i = 0; i < 2; ++i) {
        specs[i].materialId = i ? StringView("project.tint_b") : StringView("project.tint_a");
        specs[i].materialSlotId = slots[i];
        specs[i].sceneId = cfg.initialSceneName;
        specs[i].passId = StringView("main");
    }
    char hex[64]{}, wrong[64]{};
    auto digest = ComputeSha256(json);
    CHECK(digest.FormatHex64({hex, sizeof(hex)}));
    digest.bytes[0] ^= 1u;
    CHECK(digest.FormatHex64({wrong, sizeof(wrong)}));
    test_catalog::Catalog initial(cfg.allocator), candidate(cfg.allocator);
    CHECK(initial.Build(ids[0], 2, 0, 3, 2));
    CHECK(candidate.Build(ids[0], 2, 0, 9, 5));
    auto request = initial.Request(false);
    request.shaderManifestV2Bytes = json;
    request.expectedShaderPackageSha256Hex = StringView(hex, sizeof(hex));
    request.singleShaderBundleBytes = nvsh;
    request.projectMaterials = {specs, 2};
    request.activeSceneId = cfg.initialSceneName;
    struct Boot {
        const PresentationAutoMountRequest& request;
        unsigned calls = 0;
    } boot{request};
    Runtime2DApp app;
    auto mount = [](void* context, Runtime2DApp& target) noexcept -> Result<void> {
        auto& startup = *static_cast<Boot*>(context);
        ++startup.calls;
        return target.AutoMountPresentationPackage(startup.request);
    };
    CHECK(app.InitializeWithPackage(cfg, mount, &boot));
    CHECK(boot.calls == 1 && app.CommittedStepCount() == 0);
    CHECK(app.AdvanceFrame(1.0 / 60.0) && app.Snapshot().lastRenderStats.drawCalls >= 2);
    CHECK(gpu.WaitIdle());
    const auto* live = LookupAppMaterialRegistry(app.Renderer());
    CHECK(live && live->TotalCount() == 2 && live->ActiveCount() == 2);
    RenderPipelineHandle pipes[2]{};
    ProjectTextureSnapshot textures[2]{};
    for (uint32_t i = 0; i < 2; ++i) {
        const auto* entry = live->Find(slots[i]);
        CHECK(entry && entry->MaterialId() == specs[i].materialId && entry->pipeline.IsValid());
        pipes[i] = entry->pipeline;
        CHECK(app.InspectProjectTexture(ids[i], 0, textures[i]));
        CHECK(textures[i].texture.IsValid() && textures[i].width == 2 && textures[i].contentVersion == 3);
    }
    CHECK(pipes[0] != pipes[1] && textures[0].texture != textures[1].texture);
    const auto baseline = app.QueryPresentationAutoMountReport();
    CHECK(baseline.catalogMountEpoch == 1 && baseline.catalogRecordCount == 2);
    CHECK(baseline.rejectedMaterialMountCount == 0 && baseline.rejectedCatalogMountCount == 0);
    const auto resources = gpu.Stats().liveResources;
    const auto liveTextures = gpu.LiveTextureCount();
    const auto liveViews = gpu.LiveTextureViewCount();
    const auto livePipelines = gpu.LiveRenderPipelineCount();
    const auto liveShaders = gpu.LiveShaderCount();
    auto unchanged = [&](uint32_t materials, uint32_t catalogs) -> bool {
        CHECK(gpu.WaitIdle());
        const auto report = app.QueryPresentationAutoMountReport();
        CHECK(report.catalogMountEpoch == baseline.catalogMountEpoch && report.catalogRecordCount == 2);
        CHECK(report.activeMaterialCount == 2 && report.autoManagedMaterialCount == 2 && !report.staleMaterialCount);
        CHECK(report.rejectedMaterialMountCount == materials && report.rejectedCatalogMountCount == catalogs);
        CHECK(gpu.Stats().liveResources == resources && gpu.LiveShaderCount() == liveShaders);
        CHECK(gpu.LiveTextureCount() == liveTextures && gpu.LiveTextureViewCount() == liveViews);
        CHECK(gpu.LiveRenderPipelineCount() == livePipelines && app.Renderer()->ProjectTextureCount() == 2);
        CHECK(LookupAppMaterialRegistry(app.Renderer()) == live && live->TotalCount() == 2);
        for (uint32_t i = 0; i < 2; ++i) {
            const auto* entry = live->Find(slots[i]);
            CHECK(entry && entry->pipeline == pipes[i] && entry->MaterialId() == specs[i].materialId);
            ProjectTextureSnapshot current{};
            CHECK(app.InspectProjectTexture(ids[i], 0, current));
            CHECK(current.texture == textures[i].texture && current.deviceEpoch == textures[i].deviceEpoch);
            CHECK(current.contentVersion == 3 && current.width == 2 && current.height == 1);
            const auto original = gpu.GetTextureDesc(current.texture);
            CHECK(original && original.Value().extent.width == 2u);
            CHECK(!gpu.IsResourceContentsInvalidated(ResourceKind::Texture, current.texture.value));
            CHECK(app.Renderer()->ResolveProjectTexture(ids[i]) == current.texture);
        }
        return true;
    };

    request.catalogBytes = candidate.bytes.AsSpan();
    request.payloadBytes = candidate.payload.AsSpan();
    auto bad = request;
    bad.expectedShaderPackageSha256Hex = StringView(wrong, sizeof(wrong));
    CHECK(app.AutoMountPresentationPackage(bad).Code() == ErrorCode::VersionMismatch);
    CHECK(unchanged(1, 0));
    // Isolate both ways of specifying project inputs without a manifest.
    bad = request;
    bad.expectedShaderPackageSha256Hex = {};
    bad.shaderManifestV2Bytes = {};
    bad.singleShaderBundleBytes = {};
    CHECK(app.AutoMountPresentationPackage(bad).Code() == ErrorCode::InvalidArgument);
    CHECK(unchanged(2, 0));
    bad.projectMaterials = {};
    bad.singleShaderBundleBytes = nvsh;
    CHECK(app.AutoMountPresentationPackage(bad).Code() == ErrorCode::InvalidArgument);
    CHECK(unchanged(3, 0));
    const PresentationNamedShaderBundle named{StringView("shaders/web/WebGL2/shaders.nvsh"), nvsh};
    const PresentationNamedShaderBundle duplicates[] = {named, named};
    bad = request;
    bad.shaderBundles = {&named, 1};
    CHECK(app.AutoMountPresentationPackage(bad).Code() == ErrorCode::InvalidArgument);
    CHECK(unchanged(4, 0));
    bad.singleShaderBundleBytes = {};
    bad.shaderBundles = {duplicates, 2};
    CHECK(app.AutoMountPresentationPackage(bad).Code() == ErrorCode::DuplicateKey);
    CHECK(unchanged(5, 0));

    // A single named bundle is valid. Both replacement pipelines must exist
    // when upload two fails, and neither can escape into the active registry.
    request.singleShaderBundleBytes = {};
    request.shaderBundles = {&named, 1};
    if (injectAllocationFailures) {
        const auto prior = gpu.Stats();
        gate.mode = 1u;
        gate.pipelineTarget = livePipelines + 2u;
        const auto registryFailure = app.AutoMountPresentationPackage(request);
        printf("C12 material gate code=%u loc=%u alloc=%zu newPipes=%llu submitted=%llu textures=%llu\n",
               static_cast<unsigned>(registryFailure.Code()), registryFailure.IsErr() ? registryFailure.GetError().position : 0u,
               gate.rejectedBytes, static_cast<unsigned long long>(gpu.Stats().renderPipelinesCreated - prior.renderPipelinesCreated),
               static_cast<unsigned long long>(gpu.Stats().submissionsSucceeded - prior.submissionsSucceeded),
               static_cast<unsigned long long>(gpu.Stats().texturesCreated - prior.texturesCreated));
        CHECK(gate.mode == 0u && gate.rejectedBytes && registryFailure.Code() == ErrorCode::OutOfMemory);
        CHECK(gpu.Stats().renderPipelinesCreated == prior.renderPipelinesCreated + 2u);
        CHECK(gpu.Stats().submissionsSucceeded == prior.submissionsSucceeded);
        CHECK(gpu.Stats().texturesCreated == prior.texturesCreated);
        CHECK(unchanged(6, 0));

        const auto uploaded = gpu.Stats();
        gate.mode = 2u;
        gate.submitTarget = uploaded.submissionsSucceeded + 1u;
        gate.rejectedBytes = 0;
        const auto cpuFailure = app.AutoMountPresentationPackage(request);
        printf("C12 allocation gate code=%u loc=%u alloc=%zu newPipes=%llu submitted=%llu gpuFailures=%llu textures=%llu\n",
               static_cast<unsigned>(cpuFailure.Code()), cpuFailure.IsErr() ? cpuFailure.GetError().position : 0u,
               gate.rejectedBytes, static_cast<unsigned long long>(gpu.Stats().renderPipelinesCreated - uploaded.renderPipelinesCreated),
               static_cast<unsigned long long>(gpu.Stats().submissionsSucceeded - uploaded.submissionsSucceeded),
               static_cast<unsigned long long>(gpu.Stats().submissionsFailed - uploaded.submissionsFailed),
               static_cast<unsigned long long>(gpu.Stats().texturesCreated - uploaded.texturesCreated));
        CHECK(gate.mode == 0u && gate.rejectedBytes && cpuFailure.Code() == ErrorCode::OutOfMemory);
        CHECK(gpu.Stats().submissionsSucceeded == uploaded.submissionsSucceeded + 1u);
        CHECK(gpu.Stats().submissionsFailed == uploaded.submissionsFailed);
        CHECK(gpu.Stats().texturesCreated == uploaded.texturesCreated + 1u);
        CHECK(gpu.Stats().renderPipelinesCreated == uploaded.renderPipelinesCreated + 2u);
        CHECK(unchanged(6, 1));
    }
    const auto before = gpu.Stats();
    fault.device = &gpu;
    fault.after = before.submissionsSucceeded + 1;
    const auto refused = app.AutoMountPresentationPackage(request);
    fault.device = nullptr;
    CHECK(!refused && fault.fired);
    CHECK(gpu.Stats().submissionsSucceeded == before.submissionsSucceeded + 1);
    CHECK(gpu.Stats().submissionsFailed == before.submissionsFailed + 1);
    CHECK(gpu.Stats().renderPipelinesCreated >= before.renderPipelinesCreated + 2);
    CHECK(gpu.Stats().texturesCreated >= before.texturesCreated + 2);
    if (injectAllocationFailures) {
        CHECK(unchanged(6, 2));
    } else {
        CHECK(unchanged(5, 1));
    }
    CHECK(app.AdvanceFrame(1.0 / 60.0) && app.Snapshot().lastRenderStats.drawCalls >= 2);
    CHECK(gpu.WaitIdle());
    CHECK(app.AutoMountPresentationPackage(request));
    const auto updated = app.QueryPresentationAutoMountReport();
    CHECK(updated.catalogMountEpoch == baseline.catalogMountEpoch + 1 && updated.catalogRecordCount == 2);
    if (injectAllocationFailures) {
        CHECK(updated.rejectedMaterialMountCount == 6 && updated.rejectedCatalogMountCount == 2);
    } else {
        CHECK(updated.rejectedMaterialMountCount == 5 && updated.rejectedCatalogMountCount == 1);
    }
    CHECK(LookupAppMaterialRegistry(app.Renderer()) == live && live->ActiveCount() == 2);
    for (uint32_t i = 0; i < 2; ++i) {
        const auto* entry = live->Find(slots[i]);
        CHECK(entry && entry->pipeline.IsValid() && entry->pipeline != pipes[i]);
        ProjectTextureSnapshot current{};
        CHECK(app.InspectProjectTexture(ids[i], 0, current));
        CHECK(current.texture.IsValid() && current.texture != textures[i].texture);
        CHECK(current.texture == app.Renderer()->ResolveProjectTexture(ids[i]));
        CHECK(current.contentVersion == 9 && current.width == 5 && current.height == 1);
        const auto replacement = gpu.GetTextureDesc(current.texture);
        CHECK(replacement && replacement.Value().extent.width == 5u);
        CHECK(!gpu.IsResourceContentsInvalidated(ResourceKind::Texture, current.texture.value));
    }
    CHECK(app.AdvanceFrame(1.0 / 60.0) && app.Snapshot().lastRenderStats.drawCalls >= 2);
    CHECK(gpu.WaitIdle());
    for (const auto& prior : textures) CHECK(gpu.GetTextureDesc(prior.texture).IsErr());
    app.Shutdown();
    CHECK(gpu.WaitIdle() && gpu.Stats().liveResources == 0);
    return true;
}

bool Packages(AllocatorContext alloc, const char* manifest, const char* bundle) {
    Array<uint8_t> json(alloc), nvsh(alloc);
    CHECK(Read(manifest, json) && Read(bundle, nvsh));
    DeviceDesc deviceDesc{};
    deviceDesc.backend = BackendType::Null;
    auto device = NullDevice::Create(alloc, deviceDesc);
    CHECK(device);
    auto& gpu = *device.Value();
    Host host;
    ProjectConfig cfg{};
    cfg.allocator = alloc;
    cfg.device = &gpu;
    cfg.scriptHost = &host;
    cfg.gameId = StringView("material_tx");
    cfg.initialSceneName = StringView("arena");
    cfg.initialLocale = StringView("en-US");
    cfg.width = 640;
    cfg.height = 384;
    cfg.enableUi = cfg.headless = false;
    cfg.workerThreadCount = 0;
    cfg.runtimeMode = RuntimeMode::Runtime2D;
    cfg.driverPolicy = DriverSelectionPolicy::ExplicitRequired;
    cfg.simulationMode = SimulationMode::ScriptDriven;
    cfg.simulationModeExplicit = true;
    cfg.buildId = StringView("td025-build-v1");
    cfg.sessionId = 1001;
    cfg.requireExplicitSessionIdentity = true;
    Runtime2DApp app;
    CHECK(app.Initialize(cfg));
    ProjectMaterialMountSpec specs[2]{};
    for (uint32_t i = 0; i < 2; ++i) {
        specs[i].materialId = i ? StringView("project.tint_b") : StringView("project.tint_a");
        specs[i].materialSlotId = i + 1;
        specs[i].sceneId = cfg.initialSceneName;
        specs[i].passId = StringView("main");
    }
    const uint8_t empty[32] = {'N', 'P', 'A', 'C', 1};
    PresentationAutoMountRequest request{};
    request.mountCatalog = request.explicitEmptyCatalog = true;
    request.catalogBytes = {empty, sizeof(empty)};
    request.singleShaderBundleBytes = nvsh.AsSpan();
    request.shaderManifestV2Bytes = json.AsSpan();
    request.activeSceneId = cfg.initialSceneName;
    request.projectMaterials = {specs, 1};
    CHECK(app.AutoMountPresentationPackage(request));
    const auto* live = LookupAppMaterialRegistry(app.Renderer());
    CHECK(live && live->Find(1));
    const auto old = live->Find(1)->pipeline;
    const auto external = app.Renderer()->QuadAlphaPipeline();
    CHECK(old != external);
    for (uint32_t i = 0; i < kDefaultMaterialPipelineSlots - 1; ++i) {
        CHECK(RegisterRuntimeMaterialPipeline(app, Manual(100 + i, external)));
    }
    CHECK(app.AdvanceFrame(1.0 / 60.0));
    CHECK(gpu.WaitIdle());
    const auto baseline = app.QueryPresentationAutoMountReport();
    CHECK(baseline.activeMaterialCount == kDefaultMaterialPipelineSlots && baseline.autoManagedMaterialCount == 1);
    const auto resources = gpu.Stats().liveResources;
    const auto created = gpu.Stats().renderPipelinesCreated;
    request.projectMaterials = {specs, 2};
    auto rejected = app.AutoMountPresentationPackage(request);
    const auto report = app.QueryPresentationAutoMountReport();
    CHECK(LookupAppMaterialRegistry(app.Renderer()) == live && live->Find(1));
    printf("joint status=%u epoch=%llu managed=%u active=%u old=%llu current=%llu missing2=%d\n",
           static_cast<unsigned>(rejected.Code()), static_cast<unsigned long long>(report.catalogMountEpoch),
           report.autoManagedMaterialCount, report.activeMaterialCount, static_cast<unsigned long long>(old.value),
           static_cast<unsigned long long>(live->Find(1)->pipeline.value), !live->Find(2));
    CHECK(rejected.Code() == ErrorCode::OutOfCapacity);
    CHECK(gpu.Stats().renderPipelinesCreated > created);
    CHECK(report.catalogMountEpoch == baseline.catalogMountEpoch);
    CHECK(report.rejectedMaterialMountCount == baseline.rejectedMaterialMountCount + 1);
    CHECK(report.rejectedCatalogMountCount == baseline.rejectedCatalogMountCount);
    CHECK(app.RegisterProjectMaterialsFromPackage(json.AsSpan(), nvsh.AsSpan(), {}, {specs, 2}, false,
                                                 cfg.initialSceneName).Code() == ErrorCode::OutOfCapacity);
    specs[1].materialSlotId = 100;
    CHECK(app.AutoMountPresentationPackage(request).Code() == ErrorCode::DuplicateKey);
    CHECK(RegisterRuntimeMaterialPipeline(app, Manual(1, external)).Code() == ErrorCode::DuplicateKey);
    CHECK(app.QueryPresentationAutoMountReport().rejectedMaterialMountCount == baseline.rejectedMaterialMountCount + 3);
    CHECK(LookupAppMaterialRegistry(app.Renderer()) == live && live->Find(1));
    CHECK(live->Find(1)->pipeline == old && !live->Find(2));
    for (uint32_t i = 0; i < kDefaultMaterialPipelineSlots - 1; ++i) {
        CHECK(live->Find(100 + i) && live->Find(100 + i)->pipeline == external);
    }
    CHECK(gpu.WaitIdle() && gpu.Stats().liveResources == resources);
    CHECK(app.AdvanceFrame(1.0 / 60.0) && app.Snapshot().lastRenderStats.drawCalls >= 2);
    CHECK(gpu.WaitIdle());
    // Slot 1 is project-managed. The second camera sees only the stable manual slot 100.
    uint32_t views[2]{};
    uint64_t versions[2]{};
    for (uint32_t i = 0; i < 2; ++i) {
        const auto target = CreateRuntimeOffscreenTarget(app, 64, 64);
        CHECK(target);
        views[i] = target.Value();
        OffscreenCameraConfig camera{};
        camera.position = Vec2(150.0f * (i + 1), 90.0f);
        camera.kindMask = 1u << (i + 1);
        camera.renderLivePresentation = false;
        CHECK(SetRuntimeOffscreenTargetCamera(app, views[i], camera));
    }
    CHECK(app.RenderFrame() && gpu.WaitIdle());
    for (uint32_t i = 0; i < 2; ++i) {
        const auto status = QueryRuntimeOffscreenTargetStatus(app, views[i]);
        CHECK(status && status.Value().renderCount == 1 && status.Value().extractedDrawCount == 1);
        versions[i] = status.Value().contentVersion;
    }
    for (uint32_t retry = 0; retry < 2; ++retry) {
        CHECK(app.AutoMountPresentationPackage(request).Code() == ErrorCode::DuplicateKey);
        CHECK(app.RenderFrame() && gpu.WaitIdle());
        for (uint32_t i = 0; i < 2; ++i) {
            const auto status = QueryRuntimeOffscreenTargetStatus(app, views[i]);
            CHECK(status && status.Value().renderCount == 1 && status.Value().contentVersion == versions[i]);
        }
    }
    request.projectMaterials = {specs, 1};
    specs[0].materialId = specs[1].materialId;
    CHECK(app.AutoMountPresentationPackage(request));
    CHECK(app.QueryPresentationAutoMountReport().catalogMountEpoch == baseline.catalogMountEpoch + 1);
    CHECK(live == LookupAppMaterialRegistry(app.Renderer()) && live->Find(1) && live->Find(1)->pipeline != old);
    CHECK(live->Find(100) && live->Find(100)->pipeline == external && live->TotalCount() == kDefaultMaterialPipelineSlots);
    // A pipeline change within the same slot must invalidate exactly one target, once.
    for (uint32_t redraw = 0; redraw < 2; ++redraw) {
        CHECK(app.RenderFrame() && gpu.WaitIdle());
        for (uint32_t i = 0; i < 2; ++i) {
            const auto status = QueryRuntimeOffscreenTargetStatus(app, views[i]);
            CHECK(status && status.Value().extractedDrawCount == 1);
            CHECK(status.Value().renderCount == (i == 0 ? 2u : 1u));
            if (i == 0 && redraw == 0) CHECK(status.Value().contentVersion > versions[i]);
            else CHECK(status.Value().contentVersion == versions[i]);
            versions[i] = status.Value().contentVersion;
        }
    }
    CHECK(app.AdvanceFrame(1.0 / 60.0) && app.Snapshot().lastRenderStats.drawCalls >= 2);
    CHECK(gpu.WaitIdle());
    app.Shutdown();
    CHECK(gpu.Stats().liveResources == 0);
    CHECK(JointPackage(cfg, gpu, json.AsSpan(), nvsh.AsSpan()));
    return JointPackage(cfg, gpu, json.AsSpan(), nvsh.AsSpan(), true);
}
} // namespace

int main(int argc, char** argv) {
    nova::HeapAllocator heap;
    if (!Registry(heap.Context())) return 1;
    if (argc != 1 && argc != 3) return 2;
    if (argc == 3 && !Packages(heap.Context(), argv[1], argv[2])) return 3;
    if (heap.ActiveBytes() || heap.ActiveCount()) return 4;
    printf("material transaction pass registry=1 package=%d heap=0\n", argc == 3);
    return 0;
}

// Exercise the legacy shader transaction with a NullDevice. A minimal SPIR-V
// header is a module-lifetime fixture only. The separate D3D12 run draws pixels.
#include <stdio.h>
#include "backends/null/null_device.hpp"
#include "device/device_base.hpp"
#include "memory/ownership.hpp"
#include "runtime_app.hpp"
#include "shader/shader_runtime.hpp"

namespace {

using namespace nova;
using namespace nova::runtime2d;

#define EXPECT(expr) do { if (!(expr)) { \
    fprintf(stderr, "cache test failed at %d: %s\n", __LINE__, #expr); return false; } } while (0)

struct FaultAllocator {
    AllocatorContext upstream{};
    size_t failSize = 0u;
    bool failed = false;
    AllocatorContext Context() noexcept {
        return {this, [](void* context, size_t n, size_t align) noexcept -> void* {
            auto& s = *static_cast<FaultAllocator*>(context);
            if (!s.failed && s.failSize != 0u && n == s.failSize) {
                s.failed = true;
                return nullptr;
            }
            return s.upstream.AllocateRaw(n, align);
        }, [](void* context, void* ptr, size_t n, size_t align) noexcept {
            return static_cast<FaultAllocator*>(context)->upstream.DeallocateRaw(ptr, n, align);
        }, upstream.instanceId};
    }
};

struct Fixture {
    char json[768]{};
    Array<uint8_t> bundle;
    explicit Fixture(AllocatorContext allocator) : bundle(allocator) {}
    bool Init(AllocatorContext allocator, const char* key, uint8_t tag, bool symbolic = false) {
        const uint8_t header[20] = {3u, 2u, 35u, 7u, 0u, 3u, 1u, 0u, tag, 0u, 0u, 0u, 1u};
        shader::ShaderVariantInput row{};
        row.shaderId = StringView("project.tint");
        char variant[65]{};
        shader::FormatDigestHex(shader::ComputeSha256(key, StringView(key).Size()), variant);
        row.variantKey = StringView(symbolic ? key : variant);
        row.entryPoint = StringView("main");
        row.payload = Span<const uint8_t>(header, sizeof(header));
        row.reflectionSha256 = shader::ComputeSha256("reflection", 10u);
        row.layoutSha256 = shader::ComputeSha256("layout", 6u);
        EXPECT(shader::SerializeShaderBundle(allocator, rhi::BackendType::Vulkan,
            Span<const shader::ShaderVariantInput>(&row, 1u), bundle));
        char hash[65]{}, reflection[65]{}, layout[65]{};
        shader::FormatDigestHex(row.reflectionSha256, reflection);
        shader::FormatDigestHex(row.layoutSha256, layout);
        shader::FormatDigestHex(shader::ComputeSha256(row.payload), hash);
        const int size = snprintf(json, sizeof(json),
            R"({"schemaVersion":1,"target":"android","backendType":"Vulkan",)"
            R"("diskCacheHeader":{"gpuVendorId":33,"deviceId":44,"driverVersion":"2.7.1",)"
            R"("backendType":"Vulkan","engineCacheVersion":1,"buildId":"c08-transaction"},)"
            R"("tiers":{"bootstrap":[{"variantKey":"%s","backend":"Vulkan","binaryHash":"%s",)"
            R"("stage":"vertex","reflectionSha256":"%s","layout":"%s","outputOrientation":"direct"}],)"
            R"("scene":[],"optional":[]}})", symbolic ? key : variant, hash, reflection, layout);
        return size > 0 && static_cast<size_t>(size) < sizeof(json);
    }
};

bool ProjectTextureTransactions(HeapAllocator& heap) {
    FaultAllocator fault{heap.Context()};
    rhi::DeviceDesc desc{};
    desc.backend = rhi::BackendType::Null;
    auto first = rhi::NullDevice::Create(heap.Context(), desc);
    auto second = rhi::NullDevice::Create(heap.Context(), desc);
    EXPECT(first && second);
    auto& device = *first.Value();
    Renderer2DConfig cfg{};
    cfg.allocator = fault.Context();
    cfg.device = &device;
    cfg.width = 64u;
    cfg.height = 64u;
    Renderer2D renderer;
    EXPECT(renderer.Initialize(cfg));
    const auto oldTextures = device.LiveTextureCount();
    const auto oldViews = device.LiveTextureViewCount();
    const uint8_t red[4] = {255u, 0u, 0u, 255u};
    const uint8_t pair[8] = {1u, 2u, 3u, 4u, 5u, 6u, 7u, 8u};
    const Span<const uint8_t> pixels(red, sizeof(red));
    const Span<const uint8_t> replacement(pair, sizeof(pair));
    EXPECT(renderer.RegisterProjectTextureRGBA8(1u, 1u, 1u, pixels));
    const auto original = renderer.ResolveProjectTexture(1u);
    const auto preserved = [&]() {
        return renderer.ProjectTextureCount() == 1u && renderer.ResolveProjectTexture(1u) == original &&
               !renderer.IsProjectTexturePremultiplied(1u) && device.GetTextureDesc(original).IsOk();
    };
    const auto rolledBack = [&]() {
        return preserved() && !renderer.ResolveProjectTexture(2u).IsValid() &&
               device.LiveTextureCount() == oldTextures + 1u && device.LiveTextureViewCount() == oldViews + 1u;
    };
    EXPECT(original.IsValid() && rolledBack());
    EXPECT(renderer.BeginProjectTextureBatch());
    EXPECT(renderer.BeginProjectTextureBatch().IsErr());
    const auto candidate = renderer.PrepareProjectTextureRGBA8(1u, 2u, 1u, replacement, true);
    EXPECT(candidate && candidate.Value() != original && preserved());
    EXPECT(renderer.PrepareProjectTextureRemoval(1u).Code() == ErrorCode::DuplicateKey);
    renderer.CommitProjectTextureBatch();
    EXPECT(rolledBack() && device.GetTextureDesc(candidate.Value()).IsErr());

    EXPECT(renderer.BeginProjectTextureBatch());
    EXPECT(renderer.PrepareProjectTextureRemoval(1u));
    EXPECT(renderer.PrepareProjectTextureRGBA8(2u, 1u, 1u, pixels));
    EXPECT(renderer.PrepareProjectTextureRGBA8(2u, 1u, 1u, pixels).Code() == ErrorCode::DuplicateKey);
    renderer.RollbackProjectTextureBatch();
    EXPECT(rolledBack());

    EXPECT(renderer.BeginProjectTextureBatch());
    EXPECT(renderer.PrepareProjectTextureRGBA8(1u, 2u, 1u, replacement, true));
    fault.failed = false;
    fault.failSize = sizeof(red);
    const auto oom = renderer.PrepareProjectTextureRGBA8(2u, 1u, 1u, pixels);
    fault.failSize = 0u;
    EXPECT(fault.failed && oom.Code() == ErrorCode::OutOfMemory);
    renderer.RollbackProjectTextureBatch();
    EXPECT(rolledBack());

    EXPECT(renderer.BeginProjectTextureBatch());
    EXPECT(renderer.PrepareProjectTextureRGBA8(1u, 2u, 1u, replacement, true));
    device.SimulateNextSubmitFailure();
    EXPECT(renderer.PrepareProjectTextureRGBA8(2u, 1u, 1u, pixels).IsErr());
    EXPECT(preserved());
    renderer.RollbackProjectTextureBatch();
    EXPECT(rolledBack());

    EXPECT(renderer.BeginProjectTextureBatch());
    for (uint64_t i = 2u; i <= 64u; ++i) EXPECT(renderer.PrepareProjectTextureRGBA8(i, 1u, 1u, pixels));
    EXPECT(preserved());
    renderer.CommitProjectTextureBatch();
    EXPECT(renderer.ProjectTextureCount() == 64u);
    EXPECT(renderer.RegisterProjectTextureRGBA8(65u, 1u, 1u, pixels).Code() == ErrorCode::OutOfCapacity);
    EXPECT(renderer.BeginProjectTextureBatch());
    for (uint64_t i = 1u; i <= 64u; ++i) EXPECT(renderer.PrepareProjectTextureRemoval(i));
    for (uint64_t i = 65u; i <= 128u; ++i) {
        EXPECT(renderer.PrepareProjectTextureRGBA8(i, 2u, 1u, replacement, true));
    }
    EXPECT(renderer.ResolveProjectTexture(1u) == original && !renderer.ResolveProjectTexture(65u).IsValid());
    renderer.CommitProjectTextureBatch();
    EXPECT(!renderer.ResolveProjectTexture(1u).IsValid() && device.GetTextureDesc(original).IsErr());
    EXPECT(device.LiveTextureCount() == oldTextures + 64u && device.LiveTextureViewCount() == oldViews + 64u);
    const auto checkRows = [&]() {
        for (uint32_t i = 0u; i <= 64u; ++i) {
            uint64_t id = 0u;
            uint32_t width = 0u, height = 0u;
            rhi::TextureHandle handle{};
            const bool found = renderer.ProjectTextureAt(i, id, width, height, handle);
            if (i == 64u) return !found;
            if (!found || id != i + 65u || width != 2u || height != 1u || !handle.IsValid() ||
                handle != renderer.ResolveProjectTexture(id) || !renderer.IsProjectTexturePremultiplied(id)) return false;
        }
        return false;
    };
    EXPECT(checkRows());
    EXPECT(renderer.BeginProjectTextureBatch());
    EXPECT(renderer.PrepareProjectTextureRGBA8(65u, 1u, 1u, pixels));
    renderer.OnDeviceLost();
    EXPECT(device.LiveTextureCount() == 0u && device.LiveTextureViewCount() == 0u);
    EXPECT(renderer.RebindDevice(second.Value().Get()));
    EXPECT(checkRows());
    EXPECT(renderer.UnregisterProjectTexture(65u));
    EXPECT(renderer.ProjectTextureCount() == 63u);
    renderer.Shutdown();
    EXPECT(second.Value()->LiveTextureCount() == 0u && second.Value()->LiveTextureViewCount() == 0u);
    return true;
}

bool Exercise(HeapAllocator& heap, IScriptHost2D& host) {
    const auto alloc = heap.Context();
    FaultAllocator fault{alloc};
    rhi::DeviceDesc desc{};
    desc.backend = rhi::BackendType::Null;
    auto dev = rhi::NullDevice::Create(alloc, desc);
    auto other = rhi::NullDevice::Create(alloc, desc);
    EXPECT(dev && other);
    auto& device = *dev.Value();
    constexpr rhi::BackendType vk = rhi::BackendType::Vulkan;
    const StringView build("c08-transaction");
    EXPECT(!device.GetShaderCacheIdentity().IsAvailable());
    EXPECT(shader::DeviceDiskCacheIdentity(device, vk, build).gpuVendorId == 0u);

    ProjectConfig cfg{};
    cfg.allocator = fault.Context();
    cfg.device = &device;
    cfg.scriptHost = &host;
    cfg.gameId = StringView("warmup-test");
    cfg.initialSceneName = StringView("arena");
    cfg.initialLocale = StringView("en-US");
    cfg.width = 640u;
    cfg.height = 384u;
    cfg.enableUi = false;
    cfg.headless = false;
    cfg.driverPolicy = DriverSelectionPolicy::ExplicitRequired;
    cfg.simulationMode = SimulationMode::ScriptDriven;
    cfg.simulationModeExplicit = true;
    cfg.buildId = build;
    cfg.sessionId = 108u;
    cfg.requireExplicitSessionIdentity = true;
    Runtime2DApp app;
    EXPECT(app.Initialize(cfg));
    Fixture first(alloc), next(alloc), duplicate(alloc);
    EXPECT(first.Init(alloc, "project/first", 1u));
    EXPECT(next.Init(alloc, "project/other", 2u));
    EXPECT(duplicate.Init(alloc, "Runtime2D.QuadAlpha", 3u, true));
    const auto load = [&](Fixture& f, bool strict = true) {
        return app.LoadShaderWarmupManifest(StringView(f.json), {}, f.bundle.AsSpan(), strict);
    };
    EXPECT(load(first).Code() == ErrorCode::VersionMismatch);
    EXPECT(!app.LastShaderWarmupStats().projectManifestLoaded);
    const auto shaderCount = device.LiveShaderCount();
    device.SetShaderCacheIdentityForTest({33u, 44u, StringView("2.7.1")});
    const auto accepted = load(first);
    if (accepted.IsErr()) {
        const auto& e = accepted.GetError();
        fprintf(stderr, "accepted code=%u position=%u %.*s\n", static_cast<unsigned>(e.code), e.position,
                static_cast<int>(e.message.Size()), e.message.Data());
    }
    EXPECT(accepted);
    EXPECT(device.LiveShaderCount() == shaderCount + 1u);
    const auto stable = [&]() {
        const auto s = app.LastShaderWarmupStats();
        return s.projectManifestLoaded && s.diskCacheCompatible && !s.diskCacheResetRequired &&
               s.pipelineIndexEntries == 5u && s.projectEntriesWarmed == 1u &&
               device.LiveShaderCount() == shaderCount + 1u;
    };
    EXPECT(stable());

    device.SetShaderCacheIdentityForTest({33u, 44u, StringView("2.7.2")});
    EXPECT(load(next).Code() == ErrorCode::VersionMismatch && stable());
    device.SetShaderCacheIdentityForTest({33u, 45u, StringView("2.7.1")});
    EXPECT(load(next).Code() == ErrorCode::VersionMismatch && stable());
    device.SetShaderCacheIdentityForTest({33u, 44u, StringView("2.7.1")});
    next.bundle.Data()[0] ^= 1u;
    EXPECT(load(next).IsErr() && stable());
    next.bundle.Data()[0] ^= 1u;

    // A symbolic key cannot authenticate a module. A manifest-only load must
    // still reject the same key when it collides with the built-in index.
    EXPECT(load(duplicate).Code() == ErrorCode::IncompatibleContent && stable());
    EXPECT(app.LoadShaderWarmupManifest(StringView(duplicate.json)).Code() == ErrorCode::DuplicateKey && stable());
    // The valid replacement creates its module before the final index allocation.
    const auto created = device.Stats().shadersCreated;
    fault.failSize = sizeof(shader::PipelineLookup) * 5u;
    fault.failed = false;
    const auto failed = load(next);
    fault.failSize = 0u;
    EXPECT(fault.failed && failed.Code() == ErrorCode::OutOfMemory && stable());
    EXPECT(device.Stats().shadersCreated == created + 1u);

    const auto hits = app.LastShaderWarmupStats().pipelineIndexHits;
    EXPECT(app.AdvanceFrame(1.0 / 60.0));
    device.CompleteSubmissionsUpTo(device.LastSubmittedToken().value);
    EXPECT(app.LastShaderWarmupStats().pipelineIndexHits > hits && stable());
    app.OnDeviceLost();
    other.Value()->SetShaderCacheIdentityForTest({33u, 44u, StringView("2.7.2")});
    EXPECT(app.RebindDevice(other.Value().Get()));
    auto rebound = app.LastShaderWarmupStats();
    EXPECT(!rebound.diskCacheCompatible && rebound.diskCacheResetRequired &&
           rebound.projectEntriesWarmed == 1u && rebound.pipelineIndexEntries == 5u);
    EXPECT(load(next).Code() == ErrorCode::VersionMismatch);
    EXPECT(load(next, false));
    EXPECT(!app.LastShaderWarmupStats().diskCacheCompatible && app.LastShaderWarmupStats().projectEntriesWarmed == 1u);
    app.Shutdown();
    EXPECT(device.LiveShaderCount() == 0u && other.Value()->LiveShaderCount() == 0u);
    return true;
}


class CacheEpochDevice final : public rhi::DeviceBase {
public:
    CacheEpochDevice(AllocatorContext a) noexcept : DeviceBase(a, rhi::DeviceCaps{rhi::BackendType::Vulkan}, rhi::DeviceDesc{}) {}
    rhi::ShaderCacheIdentity identity{33u, 44u, StringView("2.7.1")};
    rhi::ShaderCacheIdentity GetShaderCacheIdentity() const noexcept override { return identity; }
    bool Next(rhi::ShaderCacheIdentity value) noexcept {
        identity = value;
        return ResetResourceTablesForNewEpoch(AllocateNextDeviceEpoch());
    }
};
bool CheckEpochIdentity(AllocatorContext a) {
    auto device = MakeUnique<CacheEpochDevice>(a, a);
    EXPECT(device.Get() && device->IsInitialized());
    Fixture f(a);
    EXPECT(f.Init(a, "first", 1));
    shader::ShaderLibrary library;
    shader::ShaderLibraryConfig config{};
    config.targetBackend = rhi::BackendType::Vulkan;
    config.diskCacheIdentity.buildId = StringView("c08-transaction");
    EXPECT(library.Initialize(a, *device, config));
    shader::WarmupManifest manifest;
    EXPECT(manifest.LoadFromJson(a, StringView(f.json)));
    EXPECT(library.MountProjectBundle(f.bundle.AsSpan(), manifest));
    bool stable = true;
    const auto check = [&](bool want) {
        auto w = library.WarmupFromManifest(manifest, shader::WarmupTier::Bootstrap);
        EXPECT(w.IsOk());
        printf("epoch=%u compatible=%d expected=%d reset=%d\n",
               device->GetEpoch(), w.Value().diskCacheCompatible, want, w.Value().diskCacheResetRequired);
        stable = stable && w.Value().diskCacheCompatible == want;
        return true;
    };
    EXPECT(check(true));
    EXPECT(device->Next({33u, 44u, StringView("2.7.2")}) && check(false));
    EXPECT(device->Next({33u, 45u, StringView("2.7.1")}) && check(false));
    EXPECT(device->Next({}) && check(false));
    EXPECT(device->Next({33u, 44u, StringView("2.7.1")}) && check(true));
    library.Shutdown();
    return stable;
}

} // namespace

int CheckCacheTransactions(nova::runtime2d::IScriptHost2D& host) {
    nova::HeapAllocator heap;
    if (!CheckEpochIdentity(heap.Context()) || heap.ActiveCount() || heap.ActiveBytes()) return 1;
    if (!Exercise(heap, host) || heap.ActiveCount() != 0u || heap.ActiveBytes() != 0u) return 1;
    printf("PASS C08 Null cache identity, corrupt bundle, late duplicate and OOM rollback, draw and device rebind\n");
    if (!ProjectTextureTransactions(heap) || heap.ActiveCount() != 0u || heap.ActiveBytes() != 0u) return 1;
    printf("PASS C10 project texture transaction, 64 replacements, duplicate, OOM, upload refusal, rebind and release\n");
    return 0;
}

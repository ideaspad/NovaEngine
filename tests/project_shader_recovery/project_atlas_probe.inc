// Separate from PSO timing. Use a fresh working directory for each hardware run.
#include "backends/null/null_device.hpp"
#include "presentation/assembly/runtime_presentation_bridge.hpp"
#include "renderer_2d.hpp"

namespace {

constexpr uint64_t kAtlas = 5001u;
constexpr uint64_t kNoTiles = 5002u;
// 2x2 RGBA8 PNG. Left to right from the top: red, green, blue, yellow.
constexpr uint8_t kAtlasPng[] = {137, 80, 78,  71,  13,  10,  26,  10,  0,   0,   0,   13, 73,  72,  68,  82,
                                 0,   0,  0,   2,   0,   0,   0,   2,   8,   6,   0,   0,  0,   114, 182, 13,
                                 36,  0,  0,   0,   23,  73,  68,  65,  84,  120, 156, 99, 248, 207, 192, 240,
                                 31,  12, 25,  24,  254, 255, 255, 255, 159, 225, 63,  0,  71,  202, 8,   248,
                                 253, 93, 163, 202, 0,   0,   0,   0,   73,  69,  78,  68, 174, 66,  96,  130};

class AtlasHost final : public IScriptHost2D {
public:
    uint64_t texture = kAtlas;
    uint32_t left = 0u, right = 42u;
    ScriptSamplerMode sampler = ScriptSamplerMode::Nearest;
    bool explicitRight = false;
    ErrorCode stageCode = ErrorCode::Ok;
    Result<void> LoadSource(StringView, StringView) noexcept override {
        return {};
    }
    Result<void> TryReload(StringView, StringView) noexcept override {
        return {};
    }
    Result<void> Step(const ScriptTickInput&, ScriptTickOutput&) noexcept override {
        return {};
    }
    Result<void> ExportState(Span<ScriptFieldKV>, uint32_t& count) const noexcept override {
        count = 0u;
        return {};
    }
    Result<void> ImportState(Span<const ScriptFieldKV>) noexcept override {
        return {};
    }
    Result<void> Reset() noexcept override {
        return {};
    }
    uint32_t CurrentVersion() const noexcept override {
        return 1u;
    }
    uint32_t BindingFailureCount() const noexcept override {
        return 0u;
    }
    bool SupportsWorldContext() const noexcept override {
        return true;
    }

    Result<void> ResetWorld(IScriptWorldContext& world) noexcept override {
        for (unsigned side = 0u; side < 2u; ++side) {
            ScriptSpawnEntityDesc actor{};
            actor.uuid = {0u, 101u + side};
            actor.local = {288.0f + 64.0f * side, 192.0f, 0.0f, 1.0f, 1.0f};
            actor.width = actor.height = 48.0f;
            actor.kind = 1u;
            auto queued = world.QueueSpawnEntity(actor);
            if (!queued) {
                return queued;
            }
        }
        return {};
    }

    Result<void> StepWorld(IScriptWorldContext& world) noexcept override {
        ScriptSpriteVisualDesc v{};
        v.textureAssetId = texture;
        v.sampler = sampler;
        v.atlasTileIndex = left;
        auto first = world.StageSpriteVisualByUuid({0u, 101u}, v);
        if (!first) {
            return first;
        }
        v.atlasTileIndex = right;
        v.useExplicitUv = explicitRight;
        v.u0 = 0.5f;
        v.v1 = 0.5f;
        stageCode = world.StageSpriteVisualByUuid({0u, 102u}, v).Code();
        // Ignore the second result deliberately. A missing tile must still cancel both writes.
        return {};
    }
};

class AtlasReadback final : public IReadbackProvider {
public:
    explicit AtlasReadback(D3D12Device& device) noexcept : m_device(device) {}
    Result<void> ReadTextureRGBA8(TextureHandle texture, uint32_t, uint32_t, Span<uint8_t> out) noexcept override {
        return m_device.Readback(texture, out);
    }

private:
    D3D12Device& m_device;
};

bool CheckAtlasPixels(const char* tag, const char* view, const uint8_t* pixels, unsigned w, unsigned h,
                      const char* left, const char* right) {
    char name[96]{};
    const int count = snprintf(name, sizeof(name), "atlas-%s-%s.rgba", tag, view);
    CHECK(count > 0 && static_cast<size_t>(count) < sizeof(name));
    FILE* file = nullptr;
    CHECK(fopen_s(&file, name, "wbx") == 0 && file);
    const size_t bytes = static_cast<size_t>(w) * h * 4u;
    const size_t written = fwrite(pixels, 1u, bytes, file);
    CHECK(fclose(file) == 0 && written == bytes);
    for (unsigned side = 0; side < 2u; ++side) {
        for (unsigned q = 0; q < 4u; ++q) {
            const unsigned x = w / 2u - 32u + side * 64u - 12u + (q & 1u) * 24u;
            const unsigned y = h / 2u - 12u + (q >> 1u) * 24u;
            const uint8_t* rgba = pixels + (y * w + x) * 4u;
            const auto bits = static_cast<unsigned>((side == 0 ? left : right)[q] - '0');
            for (unsigned i = 0; i < 4u; ++i) {
                // RGB bits 4,2,1. Every source texel has alpha 255.
                const bool on = i == 3u || (bits & (4u >> i)) != 0u;
                if (on ? rgba[i] < 253u : rgba[i] > 2u) {
                    printf("atlas mismatch %s (%u,%u) expected %u actual %u,%u,%u,%u\n", name, x, y, bits, rgba[0],
                           rgba[1], rgba[2], rgba[3]);
                    return false;
                }
            }
        }
    }
    return true;
}

bool ExerciseAtlas(ProjectConfig& cfg, AtlasHost& host, bool hardware) {
    ProjectAtlasTile tiles[] = {{0u, 1u, 1u, 1u, 1u}, {42u, 0u, 1u, 1u, 1u}};
    const Span<const uint8_t> png{kAtlasPng, sizeof(kAtlasPng)};
    InitialProjectTexturePng images[] = {{kAtlas, 2u, 2u, false, png, {}, {tiles, 2u}},
                                         {kNoTiles, 2u, 2u, false, png, {}, {}}};
    cfg.initialProjectTextures = {images, 2u};
    Runtime2DApp app;
    REQUIRE(app.Initialize(cfg));
    cfg.initialProjectTextures = {};
    images[0] = images[1] = {};
    tiles[0] = tiles[1] = {}; // Descriptors are only borrowed through Initialize.
    const auto target = nova::runtime2d::presentation::CreateRuntimeOffscreenTarget(app, 128u, 64u);
    CHECK(target.IsOk());
    OffscreenCameraConfig cam{};
    cam.position = {320.0f, 192.0f};
    REQUIRE(SetRuntimeOffscreenTargetCamera(app, target.Value(), cam));
    uint64_t version = 0u;
    auto shot = [&](const char* tag, const char* left, const char* right, bool changed = true) -> bool {
        REQUIRE(app.RenderFrame());
        REQUIRE(cfg.device->WaitIdle());
        const auto status = QueryRuntimeOffscreenTargetStatus(app, target.Value());
        CHECK(status && status.Value().extractedDrawCount == 2u && status.Value().failureCount == 0u);
        CHECK(app.Snapshot().lastRenderStats.drawCalls != 0u);
        const auto published = status.Value().contentVersion;
        CHECK(changed ? published > version : published == version);
        version = published;
        printf("atlas %s screen %llu target %llu\n", tag, static_cast<unsigned long long>(app.PresentFrameId()),
               static_cast<unsigned long long>(status.Value().contentVersion));
        if (hardware) {
            static uint8_t screen[640u * 384u * 4u], view[128u * 64u * 4u];
            REQUIRE(app.ReadbackRGBA8({screen, sizeof(screen)}));
            REQUIRE(ReadbackRuntimeOffscreenTargetRGBA8(app, target.Value(), {view, sizeof(view)}));
            CHECK(CheckAtlasPixels(tag, "screen", screen, 640u, 384u, left, right));
            CHECK(CheckAtlasPixels(tag, "target", view, 128u, 64u, left, right));
        }
        return true;
    };
    REQUIRE(app.StepFixedTicks(1u));
    CHECK(host.stageCode == ErrorCode::Ok && shot("tiles", "6666", "1111"));
    const auto beforeReject = app.PresentFrameId();
    host.left = 42u;
    host.right = 41u;
    CHECK(app.StepFixedTicks(1u).Code() == ErrorCode::NotFound && host.stageCode == ErrorCode::NotFound);
    CHECK(app.PresentFrameId() == beforeReject);
    CHECK(shot("rejected", "6666", "1111", false));
    host.right = 0u;
    REQUIRE(app.StepFixedTicks(1u));
    CHECK(host.stageCode == ErrorCode::Ok && shot("swapped", "1111", "6666"));
    // A one-texel region magnified to 48x48 must not interpolate with other tiles.
    host.sampler = ScriptSamplerMode::Linear;
    REQUIRE(app.StepFixedTicks(1u));
    CHECK(host.stageCode == ErrorCode::Ok && shot("linear", "1111", "6666"));
    host.sampler = ScriptSamplerMode::Nearest;
    host.right = 41u;
    host.explicitRight = true;
    REQUIRE(app.StepFixedTicks(1u));
    CHECK(host.stageCode == ErrorCode::Ok && shot("explicit", "1111", "2222"));
    const uint8_t colors[] = {0, 255, 255, 255, 0, 0, 255, 255, 255, 0, 255, 255, 255, 0, 0, 255};
    const Span<const uint8_t> next{colors, sizeof(colors)};
    CHECK(app.RegisterProjectTextureRGBA8(kAtlas, 4u, 1u, next).Code() == ErrorCode::InvalidArgument);
    CHECK(shot("resize-denied", "1111", "2222", false));
    REQUIRE(app.RegisterProjectTextureRGBA8(kAtlas, 2u, 2u, next));
    CHECK(shot("replaced", "5555", "1111")); // No tick between same-ID texture changes.
    host.texture = kNoTiles;
    host.explicitRight = false;
    REQUIRE(app.StepFixedTicks(1u));
    CHECK(host.stageCode == ErrorCode::Ok && shot("whole", "4216", "4216"));
    REQUIRE(app.UnregisterProjectTexture(kAtlas));
    REQUIRE(app.RegisterProjectTextureRGBA8(kAtlas, 2u, 2u, next));
    host.texture = kAtlas;
    REQUIRE(app.StepFixedTicks(1u));
    CHECK(host.stageCode == ErrorCode::Ok && shot("reused", "3154", "3154"));
    app.Shutdown();
    REQUIRE(cfg.device->WaitIdle());
    cfg.device->CollectGarbage();
    return true;
}

bool RunAtlas(AllocatorContext alloc, HWND hwnd, char** args) {
    Array<uint8_t> manifest(alloc), bundle(alloc), sprite(alloc);
    CHECK(ReadFileBytes(args[1], manifest) && ReadFileBytes(args[2], bundle) && ReadFileBytes(args[3], sprite));
    AtlasHost host;
    ProjectConfig cfg{};
    cfg.allocator = alloc;
    cfg.scriptHost = &host;
    cfg.gameId = StringView(args[4]);
    cfg.initialSceneName = "arena";
    cfg.initialLocale = "en-US";
    cfg.width = 640u;
    cfg.height = 384u;
    cfg.enableUi = false;
    cfg.headless = false;
    cfg.workerThreadCount = 0u;
    cfg.runtimeMode = RuntimeMode::Runtime2D;
    cfg.driverPolicy = DriverSelectionPolicy::ExplicitRequired;
    cfg.simulationMode = SimulationMode::ScriptDriven;
    cfg.simulationModeExplicit = true;
    cfg.buildId = StringView(args[5]);
    cfg.sessionId = 1002u;
    cfg.requireExplicitSessionIdentity = true;
    cfg.externalSpritePngBytes = sprite.AsSpan();
    if (!hwnd) {
        DeviceDesc desc{};
        desc.backend = BackendType::Null;
        auto device = NullDevice::Create(alloc, desc);
        CHECK(device.IsOk());
        cfg.device = device.Value().Get();
        return ExerciseAtlas(cfg, host, false);
    }
    D3D12Surface surface(hwnd);
    D3D12Diagnostics diag{};
    D3D12Device device(alloc);
    REQUIRE(device.Open(surface, diag, false));
    cfg.shaderManifestV2 = manifest.AsSpan();
    cfg.builtinNvsh = bundle.AsSpan();
    printf("atlas adapter %u %u %s\n", diag.vendorId, diag.deviceId, diag.adapter);
    AtlasReadback pixels(device);
    cfg.device = &device;
    cfg.readbackProvider = &pixels;
    CHECK(ExerciseAtlas(cfg, host, true));
    CHECK(!device.LiveTextureCount() && !device.LiveTextureViewCount() && !device.LiveBindGroupCount());
    CHECK(!device.LiveRenderPipelineCount() && !device.LiveBufferCount() && !diag.errors);
    return true;
}

int AtlasEntry(char** args, bool hardware) {
    HWND hwnd = hardware ? CreateHiddenWindow(L"NovaProjectAtlas", 640, 384) : nullptr;
    if (hardware && !hwnd) {
        return 2;
    }
    HeapAllocator heap;
    const bool ok = RunAtlas(heap.Context(), hwnd, args);
    if (hwnd) {
        DestroyWindow(hwnd);
    }
    if (!ok || heap.ActiveCount() || heap.ActiveBytes()) {
        return 1;
    }
    printf("PASS project atlas %s\n", hardware ? "D3D12" : "Null");
    return 0;
}

} // namespace

#include "d3d12_device.hpp"
#include "runtime_app.hpp"
#include "vfx_candidate_retry.hpp"
#include "script_world_api.hpp"
#include <stdio.h>
#include <string.h>

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

namespace {
using namespace nova;
using namespace nova::rhi;
using namespace nova::runtime2d;

#define CHECK(x) do { if (!(x)) { printf("FAIL %d %s\n", __LINE__, #x); return false; } } while (false)
#define OK(x) do { auto status = (x); if (status.IsErr()) { const auto& error = status.GetError(); \
    printf("FAIL %d %s code=%u index=%u %.*s\n", __LINE__, #x, static_cast<unsigned>(error.code), \
           error.position, static_cast<int>(error.message.Size()), error.message.Data()); return false; } } while (false)

constexpr uint32_t kWidth = 640u;
constexpr uint32_t kHeight = 384u;
constexpr uint32_t kBytes = kWidth * kHeight * 4u;
constexpr uint64_t kProject = 1004u;
constexpr char kKey[] = "assets/textures/vfx_blend.png";
// One opaque red RGBA pixel.
constexpr uint8_t kPng[] = {
    137, 80, 78, 71, 13, 10, 26, 10, 0, 0, 0, 13, 73, 72, 68, 82, 0, 0, 0, 1, 0, 0, 0, 1, 8, 6, 0, 0, 0, 31, 21,
    196, 137, 0, 0, 0, 13, 73, 68, 65, 84, 120, 156, 99, 248, 207, 192, 240, 31, 0, 5, 0, 1, 255, 137, 153, 61,
    29, 0, 0, 0, 0, 73, 69, 78, 68, 174, 66, 96, 130};
constexpr uint8_t kRed[] = {255, 0, 0, 255};
constexpr uint8_t kGreen[] = {0, 255, 0, 255};
constexpr uint8_t kBlue[] = {0, 0, 255, 255};
constexpr uint8_t kCyan[] = {0, 255, 255, 255};
constexpr uint8_t kYellow[] = {255, 255, 0, 255};
constexpr uint8_t kMagenta[] = {255, 0, 255, 255};

struct Host final : IScriptHost2D {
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
    Result<void> ResetWorld(IScriptWorldContext&) noexcept override { return {}; }
    Result<void> StepWorld(IScriptWorldContext&) noexcept override { return {}; }
};

bool Load(AllocatorContext alloc, const char* dir, const char* name, Array<uint8_t>& bytes) noexcept {
    char path[1024]{};
    const int n = snprintf(path, sizeof(path), "%s/%s", dir, name);
    CHECK(n > 0 && static_cast<size_t>(n) < sizeof(path));
    FILE* file = nullptr;
    CHECK(fopen_s(&file, path, "rb") == 0 && file);
    (void)fseek(file, 0, SEEK_END);
    const long length = ftell(file);
    rewind(file);
    bytes = Array<uint8_t>(alloc);
    bool ok = length > 0 && bytes.Reserve(static_cast<size_t>(length));
    for (long i = 0; i < length && ok; ++i) ok = bytes.TryPushBack(0u);
    if (ok) ok = fread(bytes.Data(), 1u, bytes.Size(), file) == bytes.Size();
    fclose(file);
    return ok;
}

// Concentric opaque quads allow separate assertions for the project path and both sprite aliases.
constexpr char kEffect[] = R"({
    "schema":1,"name":"vfx_texture_layers","assetGuid":715,
    "emitters":[
        {"name":"project","emitterId":1,"maxParticles":8,"lifetimeMin":1.0,"lifetimeMax":1.0,"spawnRate":0.0,
         "bursts":[{"time":0.0,"count":1}],"initialSizeMin":[64,64],"initialSizeMax":[64,64],
         "outputs":[{"type":"canvas_quad","textureKey":"assets/textures/vfx_blend.png","sortingLayer":3}]},
        {"name":"middle","emitterId":2,"maxParticles":8,"lifetimeMin":1.0,"lifetimeMax":1.0,"spawnRate":0.0,
         "bursts":[{"time":0.0,"count":2}],"initialSizeMin":[40,40],"initialSizeMax":[40,40],
         "outputs":[{"type":"canvas_quad","textureKey":"sprite","sortingLayer":4}]},
        {"name":"inner","emitterId":3,"maxParticles":8,"lifetimeMin":1.0,"lifetimeMax":1.0,"spawnRate":0.0,
         "bursts":[{"time":0.0,"count":3}],"initialSizeMin":[16,16],"initialSizeMax":[16,16],
         "initialColor":"#FFFF00FF",
         "outputs":[{"type":"canvas_quad","textureKey":"tex/sprite","sortingLayer":5}]}
    ]})";
constexpr char kMiss[] = R"({
    "schema":1,"name":"unresolved","emitterId":8,"maxParticles":8,"lifetimeMin":1.0,"lifetimeMax":1.0,
    "outputs":[{"type":"canvas_quad","textureKey":"assets/textures/vfx_blend.PNG"}]})";

uint8_t background[kBytes]{};
uint8_t rgba[kBytes]{};
bool dumpFrames = false;

bool Read(Runtime2DApp& app, D3D12Device& device, const char* name, uint8_t* dest) noexcept {
    OK(device.WaitIdle());
    app.ReclaimRetiredTextures();
    device.Poll();
    OK(app.RenderFrame());
    OK(device.WaitIdle());
    OK(device.Readback(app.ColorTexture(), {dest, kBytes}));
    if (!dumpFrames) return true;
    FILE* file = nullptr;
    CHECK(fopen_s(&file, name, "wb") == 0 && file);
    const auto written = fwrite(dest, 1, kBytes, file);
    CHECK(fclose(file) == 0 && written == kBytes);
    return true;
}

bool Verify(Runtime2DApp& app, D3D12Device& device, const char* name, const uint8_t* outer,
            const uint8_t* inner, uint64_t hash, uint64_t step) noexcept {
    CHECK(Read(app, device, name, rgba));
    const auto state = app.Snapshot();
    const auto stats = app.LastVfxRenderStats();
    // The center uses tex/sprite with a yellow tint. A missing draw cannot pass by
    // exposing the same sprite texture rendered immediately underneath it.
    const uint8_t center[] = {inner[0], inner[1], 0u, 255u};
    CHECK(memcmp(center, inner, 4u) != 0 && memcmp(outer, inner, 4u) != 0);
    uint32_t bad = 0u;
    uint32_t changed = 0u;
    for (uint32_t y = 0u; y < kHeight; ++y) {
        for (uint32_t x = 0u; x < kWidth; ++x) {
            const uint32_t offset = (y * kWidth + x) * 4u;
            const uint8_t* expected = background + offset;
            if (x >= 288u && x < 352u && y >= 160u && y < 224u) expected = outer;
            if (x >= 300u && x < 340u && y >= 172u && y < 212u) expected = inner;
            if (x >= 312u && x < 328u && y >= 184u && y < 200u) expected = center;
            if (memcmp(rgba + offset, background + offset, 4u) != 0) ++changed;
            if (memcmp(rgba + offset, expected, 4u) == 0) continue;
            if (bad++ == 0u) {
                printf("first mismatch x=%u y=%u observed=%02x%02x%02x%02x expected=%02x%02x%02x%02x\n",
                       x, y, rgba[offset], rgba[offset + 1u], rgba[offset + 2u], rgba[offset + 3u],
                       expected[0], expected[1], expected[2], expected[3]);
            }
        }
    }
    printf("%s epoch=%u tick=%llu alive=%u visited=%llu bindings=%u changed=%u mismatches=%u/%u\n",
           name, device.GetEpoch(), state.vfxStepCount, state.vfxAliveParticles, stats.particlesTraversed,
           stats.bindingCount, changed, bad, kWidth * kHeight);
    CHECK(!bad && changed == 4096u);
    CHECK(state.vfxStepCount == step && state.vfxAliveParticles == 6u && app.ActiveVfxEmitterHash() == hash);
    CHECK(stats.particlesTraversed == 6u && stats.bindingCount == 3u && stats.emitterCount == 3u);
    return true;
}

bool Run(AllocatorContext alloc, Unique<D3D12Device>& device, D3D12Device& replacement,
         D3D12Surface& surface, D3D12Diagnostics& diag, const char* dir, const char* buildId) noexcept {
    Array<uint8_t> manifest, package;
    CHECK(Load(alloc, dir, "pso_prewarm.json", manifest) && Load(alloc, dir, "shaders.nvsh", package));
    Host host;
    retry_test::BindingFailureAllocator fault(alloc);
    Runtime2DApp app;
    char borrowedPath[sizeof(kKey)]{};
    memcpy(borrowedPath, kKey, sizeof(kKey));
    InitialProjectTexturePng image{kProject, 1u, 1u, false, {kPng, sizeof(kPng)}, StringView(borrowedPath)};
    ProjectConfig cfg{};
    cfg.allocator = MakeAllocatorContext(fault);
    cfg.device = device.Get();
    cfg.scriptHost = &host;
    cfg.gameId = "vfx_atlas";
    cfg.width = kWidth;
    cfg.height = kHeight;
    cfg.enableUi = false;
    cfg.workerThreadCount = 0u;
    cfg.simulationMode = SimulationMode::ScriptDriven;
    cfg.simulationModeExplicit = true;
    cfg.driverPolicy = DriverSelectionPolicy::ExplicitRequired;
    cfg.inputMappingPolicy = RuntimeInputMappingPolicy::ExplicitNoBindings;
    cfg.initialProjectTextures = {&image, 1u};
    cfg.shaderManifestV2 = manifest.AsSpan();
    cfg.builtinNvsh = package.AsSpan();
    cfg.buildId = StringView(buildId);
    cfg.sessionId = 1u;
    OK(app.Initialize(cfg));
    memset(borrowedPath, 0, sizeof(borrowedPath));
    OK(app.LoadExternalSpriteTextureRGBA8(1u, 1u, {kCyan, 4u}));
    CHECK(Read(app, *device, "00-empty.rgba", background));
    OK(app.LoadVfxEffectJson(kEffect));
    OK(app.StepFixedTicks(2u));
    const auto hash = app.ActiveVfxEmitterHash();
    CHECK(hash != 0u);
    CHECK(Verify(app, *device, "01-first.rgba", kRed, kCyan, hash, 2u));
    CHECK(app.LoadVfxEmitterJson(kMiss).Code() == ErrorCode::InvalidHandle);
    char invalid[sizeof(kEffect)]{};
    memcpy(invalid, kEffect, sizeof(kEffect));
    char* key = strstr(invalid, "tex/sprite");
    CHECK(key);
    key[0] = 'X';
    CHECK(app.LoadVfxEffectJson(StringView(invalid)).Code() == ErrorCode::InvalidHandle);
    CHECK(app.UnregisterProjectTexture(kProject).Code() == ErrorCode::InvalidState);
    CHECK(app.RegisterProjectTextureRGBA8(kProject, 2u, 1u, {kYellow, 4u}).IsErr());
    CHECK(app.LoadExternalSpriteTextureRGBA8(2u, 1u, {kBlue, 4u}).IsErr());
    CHECK(Verify(app, *device, "02-rejected.rgba", kRed, kCyan, hash, 2u));
    OK(app.RegisterProjectTextureRGBA8(kProject, 1u, 1u, {kYellow, 4u}));
    CHECK(Verify(app, *device, "03-project.rgba", kYellow, kCyan, hash, 2u));
    OK(app.LoadExternalSpriteTextureRGBA8(1u, 1u, {kBlue, 4u}));
    CHECK(Verify(app, *device, "04-sync.rgba", kYellow, kBlue, hash, 2u));
    auto stale = app.StageExternalSpriteUploadRGBA8(1u, 1u, {kGreen, 4u});
    CHECK(stale);
    auto next = app.StageExternalSpriteUploadRGBA8(1u, 1u, {kMagenta, 4u});
    CHECK(next);
    OK(device->WaitIdle());
    CHECK(app.FinishStagedSpriteUpload(stale.Value()).Code() == ErrorCode::StaleLease);
    CHECK(Verify(app, *device, "05-stale.rgba", kYellow, kBlue, hash, 2u));
    OK(app.FinishStagedSpriteUpload(next.Value()));
    CHECK(Verify(app, *device, "06-finish.rgba", kYellow, kMagenta, hash, 2u));
    OK(app.RegisterProjectTextureRGBA8(kProject, 1u, 1u, {kCyan, 4u}));
    CHECK(Verify(app, *device, "07-replaced.rgba", kCyan, kMagenta, hash, 2u));

    const auto firstEpoch = device->GetEpoch();
    app.OnDeviceLost();
    CHECK(app.IsDeviceLost());
    device.Reset();
    OK(replacement.Open(surface, diag, true));
    CHECK(replacement.GetEpoch() != firstEpoch);
    OK(app.RebindDevice(&replacement));
    CHECK(!app.IsDeviceLost());
    CHECK(Verify(app, replacement, "08-rebound.rgba", kCyan, kMagenta, hash, 2u));
    CHECK(app.UnregisterProjectTexture(kProject).Code() == ErrorCode::InvalidState);
    OK(app.LoadExternalSpriteTextureRGBA8(1u, 1u, {kCyan, 4u}));
    OK(app.RegisterProjectTextureRGBA8(kProject, 1u, 1u, {kBlue, 4u}));
    CHECK(Verify(app, replacement, "09-retry.rgba", kBlue, kCyan, hash, 2u));
    OK(app.StepFixedTicks(1u));
    CHECK(Verify(app, replacement, "10-resume.rgba", kBlue, kCyan, hash, 3u));
    static uint8_t retained[kBytes]{};
    const auto checkPixels = [&](unsigned mode, unsigned phase) noexcept {
        char path[80]{};
        const int n = snprintf(path, sizeof(path), "11-retry-%u-%u.rgba", mode, phase);
        CHECK(n > 0 && static_cast<size_t>(n) < sizeof(path));
        if (!phase) return Read(app, replacement, path, retained);
        CHECK(Read(app, replacement, path, rgba));
        CHECK(memcmp(retained, rgba, kBytes) == 0);
        return true;
    };
    CHECK(retry_test::CheckBindingRetry(app, fault, kEffect, 3u, 6u, checkPixels));
    app.Shutdown();
    return true;
}
} // namespace

int main(int argc, char** argv) {
    dumpFrames = argc == 4 && strcmp(argv[3], "--dump-rgba") == 0;
    if (argc != 3 && !dumpFrames) {
        puts("usage: nova_vfx_texture_d3d12 <shader-directory> <build-id> [--dump-rgba]");
        return 2;
    }
    setvbuf(stdout, nullptr, _IONBF, 0);
    HeapAllocator heap;
    HWND window = CreateWindowExW(0, L"STATIC", L"VFX", WS_POPUP, 0, 0, kWidth, kHeight,
                                  nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    if (!window) return 1;
    HWND second = CreateWindowExW(0, L"STATIC", L"VFX rebound", WS_POPUP, 0, 0, kWidth, kHeight,
                                  nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    if (!second) {
        DestroyWindow(window);
        return 1;
    }
    D3D12Diagnostics checks[2]{};
    bool ok = false;
    {
        D3D12Surface surface(window), nextSurface(second);
        auto device = MakeUnique<D3D12Device>(heap.Context(), heap.Context());
        D3D12Device replacement(heap.Context());
        ok = device && device->Open(surface, checks[0], true).IsOk() &&
             Run(heap.Context(), device, replacement, nextSurface, checks[1], argv[1], argv[2]);
    }
    DestroyWindow(second);
    DestroyWindow(window);
    for (const auto& diag : checks) {
        printf("adapter=%s vendor=%x device=%x validation=%u errors=%u warnings=%u leaks=%u\n", diag.adapter,
               diag.vendorId, diag.deviceId, diag.validation ? 1u : 0u, diag.errors, diag.warnings, diag.liveLeaks);
        ok = ok && diag.validation && !diag.errors && !diag.warnings && !diag.liveLeaks;
    }
    ok = ok && !heap.ActiveCount() && !heap.ActiveBytes() && !heap.InvalidDeallocationCount();
    puts(ok ? "PASS live VFX D3D12 textures" : "FAIL live VFX D3D12 textures");
    return ok ? 0 : 1;
}

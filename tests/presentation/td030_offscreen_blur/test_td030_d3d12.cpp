// TD-030. Run with a cooked D3D12 shader directory and its build ID.
// Real texture readback intentionally synchronizes outside the frame under test.
#include <stdio.h>
#include <string.h>

#include "d3d12_device.hpp"
#include "memory/allocator.hpp"
#include "memory/ownership.hpp"
#include "presentation/assembly/runtime_presentation_bridge.hpp"
#include "renderer_2d.hpp"
#include "runtime_app.hpp"
#include "script_world_api.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

namespace {
using namespace nova;
using namespace nova::rhi;
using namespace nova::runtime2d;
using namespace nova::runtime2d::presentation;

#define VERIFY(test) do { if (!(test)) { printf("FAIL line %d %s\n", __LINE__, #test); return false; } } while (0)
#define REQUIRE_OK(call) do { auto res = (call); if (res.IsErr()) { \
    printf("FAIL line %d %s error=%u %s\n", __LINE__, #call, static_cast<unsigned>(res.Code()), \
           res.GetError().message.Data()); return false; } } while (0)

class EmptyWorld final : public IScriptHost2D {
public:
    Result<void> LoadSource(StringView, StringView) noexcept override { return Result<void>::Success(); }
    Result<void> TryReload(StringView, StringView) noexcept override { return Result<void>::Success(); }
    Result<void> Step(const ScriptTickInput&, ScriptTickOutput&) noexcept override { return Result<void>::Success(); }
    Result<void> ExportState(Span<ScriptFieldKV>, uint32_t& count) const noexcept override {
        count = 0u;
        return Result<void>::Success();
    }
    Result<void> ImportState(Span<const ScriptFieldKV>) noexcept override { return Result<void>::Success(); }
    Result<void> Reset() noexcept override { return Result<void>::Success(); }
    uint32_t CurrentVersion() const noexcept override { return 1u; }
    uint32_t BindingFailureCount() const noexcept override { return 0u; }
    uint64_t BoundTypeGuid() const noexcept override { return UINT64_C(0x5444303330000003); }
    bool SupportsWorldContext() const noexcept override { return true; }
    bool stripes = false;
    Result<void> ResetWorld(IScriptWorldContext& world) noexcept override {
        if (!stripes) return Result<void>::Success();
        // High-contrast vertical stripes in world space for clear camera motion & real blur edge energy measurement.
        for (uint32_t i = 0u; i < 6u; ++i) {
            ScriptSpawnEntityDesc s{};
            s.uuid = ScriptEntityUuid{1u, static_cast<uint64_t>(i) + 1u};
            s.kind = 1u;
            s.local.x = 24.0f + static_cast<float>(i) * 24.0f;
            s.local.y = 48.0f;
            s.width = 10.0f;
            s.height = 80.0f;
            Result<void> r = world.QueueSpawnEntity(s);
            if (r.IsErr()) {
                return r;
            }
            ScriptSpriteVisualDesc v{};
            v.shape = ScriptShapeKind::SdfRect;
            v.colorRgba = (i & 1u) == 0u ? 0xFFFFFFFFu : 0xFF2020FFu;
            v.blend = ScriptBlendMode::Opaque;
            r = world.StageSpriteVisualByUuid(s.uuid, v);
            if (r.IsErr()) {
                return r;
            }
        }
        return Result<void>::Success();
    }
    Result<void> StepWorld(IScriptWorldContext&) noexcept override { return Result<void>::Success(); }
};

class Pixels final : public IReadbackProvider {
public:
    explicit Pixels(D3D12Device& device) noexcept : m_device(device) {}
    Result<void> ReadTextureRGBA8(TextureHandle texture, uint32_t, uint32_t, Span<uint8_t> out) noexcept override {
        // Renderer2D synchronizes the explicit readback before invoking this provider.
        return m_device.Readback(texture, out);
    }
private:
    D3D12Device& m_device;
};

bool Load(const char* directory, const char* name, Array<uint8_t>& bytes) noexcept {
    char path[1024]{};
    const int n = snprintf(path, sizeof(path), "%s/%s", directory, name);
    VERIFY(n > 0 && static_cast<size_t>(n) < sizeof(path));
    FILE* file = nullptr;
    VERIFY(fopen_s(&file, path, "rb") == 0 && file);
    const long size = fseek(file, 0, SEEK_END) == 0 ? ftell(file) : -1L;
    rewind(file);
    bool ok = size > 0 && size <= 256 * 1024 * 1024 && bytes.Reserve(static_cast<size_t>(size));
    for (long i = 0; ok && i < size; ++i)
        ok = bytes.TryPushBack(0u);
    if (ok)
        ok = fread(bytes.Data(), 1u, bytes.Size(), file) == bytes.Size();
    return fclose(file) == 0 && ok;
}

constexpr uint32_t kDim = 64u;
constexpr uint8_t kRed[] = {255, 0, 0, 255}, kGreen[] = {0, 255, 0, 255};
constexpr uint8_t kBlue[] = {0, 0, 255, 255}, kYellow[] = {255, 255, 0, 255};

bool CheckTarget(Runtime2DApp& app, uint32_t slot, uint64_t version, const uint8_t* expected) noexcept {
    auto status = QueryRuntimeOffscreenTargetStatus(app, slot);
    VERIFY(status.IsOk() && status.Value().contentVersion == version);
    uint8_t rgba[kDim * kDim * 4u]{};
    REQUIRE_OK(ReadbackRuntimeOffscreenTargetRGBA8(app, slot, {rgba, sizeof(rgba)}));
    uint32_t mismatches = 0u;
    for (uint32_t i = 0; i < kDim * kDim; ++i)
        mismatches += memcmp(rgba + 4u * i, expected, 4u) == 0 ? 0u : 1u;
    printf("slot=%u version=%llu rgba=%02x%02x%02x%02x mismatches=%u/%u\n", slot,
           static_cast<unsigned long long>(version), rgba[0], rgba[1], rgba[2], rgba[3], mismatches, kDim * kDim);
    return mismatches == 0u;
}

bool CheckViews(Runtime2DApp& app, const uint8_t* a, const uint8_t* b) noexcept {
    static uint8_t screen[192u * 96u * 4u]{};
    REQUIRE_OK(app.ReadbackRGBA8({screen, sizeof(screen)}));
    for (uint32_t j = 0u; j < 2u; ++j) {
        const auto* expected = j == 0u ? a : b;
        const auto* center = screen + (48u * 192u + 48u + 96u * j) * 4u;
        uint32_t count = 0u;
        for (uint32_t i = 0; i < 192u * 96u; ++i)
            count += memcmp(screen + i * 4u, expected, 4u) == 0 ? 1u : 0u;
        printf("view=%u center=%02x%02x%02x%02x matches=%u\n", j, center[0], center[1], center[2], center[3], count);
        VERIFY(count == kDim * kDim);
    }
    VERIFY(memcmp(screen + (48u * 192u + 48u) * 4u, a, 4u) == 0);
    VERIFY(memcmp(screen + (48u * 192u + 144u) * 4u, b, 4u) == 0);
    return true;
}

bool CheckPostAndCapacity(Runtime2DApp& app) noexcept {
    auto snap = app.TryExportWorldSnapshot();
    VERIFY(snap.IsOk());
    snap.Value().cameraX = 96.0f;
    snap.Value().cameraY = 48.0f;
    snap.Value().cameraZoom = 1.0f;
    REQUIRE_OK(app.ApplyWorldSnapshot(snap.Value()));
    constexpr uint32_t w = 192u, h = 96u;
    constexpr char modal[] =
        "<rml><head><title>Modal</title></head><body style=\"width:192px;height:96px;\">"
        "<div style=\"display:block;position:absolute;left:152px;top:64px;width:32px;height:24px;"
        "background-color:#ff00ff;\"></div></body></rml>";
    static uint8_t sharp[w * h * 4u]{}, blurred[w * h * 4u]{}, restored[w * h * 4u]{};
    const auto edge = [](const uint8_t* data) noexcept {
        uint64_t energy = 0u;
        for (size_t y = 22u; y < 60u; ++y) {
            for (size_t x = 12u; x < 148u; ++x) {
                const auto* p = data + (y * w + x) * 4u;
                for (size_t c = 0u; c < 3u; ++c) {
                    const int delta = static_cast<int>(p[c]) - p[c + 4u];
                    energy += static_cast<uint64_t>(delta * delta);
                }
            }
        }
        return energy;
    };
    const auto magenta = [](const uint8_t* data) noexcept {
        uint32_t n = 0u;
        for (size_t y = 64u; y < 88u; ++y) {
            for (size_t x = 152u; x < 184u; ++x) {
                const auto* p = data + (y * w + x) * 4u;
                if (p[0] > 210u && p[1] < 40u && p[2] > 210u) ++n;
            }
        }
        return n;
    };

    REQUIRE_OK(SetRuntimeModalBackdropBlurEnabled(app, true));
    REQUIRE_OK(app.RenderFrame());
    REQUIRE_OK(app.ReadbackRGBA8({sharp, sizeof(sharp)}));
    const auto closed = QueryRuntimeFramePathTelemetry(app);
    VERIFY(closed.physicalPassCount == 1u && closed.blurPassesCulled == 2u);
    REQUIRE_OK(app.PushUiWindow(StringView("modal"), StringView(modal), UiLayerMode::Modal));
    REQUIRE_OK(app.RenderFrame());
    REQUIRE_OK(app.ReadbackRGBA8({blurred, sizeof(blurred)}));
    const auto open = QueryRuntimeFramePathTelemetry(app);
    REQUIRE_OK(app.PopUiWindow());
    REQUIRE_OK(app.RenderFrame());
    REQUIRE_OK(app.ReadbackRGBA8({restored, sizeof(restored)}));
    const auto after = QueryRuntimeFramePathTelemetry(app);
    uint32_t changed = 0u, restoredDiff = 0u;
    for (size_t i = 0u; i < sizeof(sharp); i += 4u) {
        if (memcmp(sharp + i, blurred + i, 4u)) ++changed;
        if (memcmp(sharp + i, restored + i, 4u)) ++restoredDiff;
    }
    const auto sharpEnergy = edge(sharp), blurEnergy = edge(blurred);
    printf("modal passes=%u/%u/%u sharpEnergy=%llu blurEnergy=%llu changed=%u restoredDiff=%u resident=%llu\n",
           closed.physicalPassCount, open.physicalPassCount, after.physicalPassCount,
           static_cast<unsigned long long>(sharpEnergy), static_cast<unsigned long long>(blurEnergy),
           changed, restoredDiff, static_cast<unsigned long long>(open.blurResidentBytes));
    VERIFY(open.modalBackdropBlurActive && open.physicalPassCount == 4u && open.blurPassesExecuted == 2u);
    VERIFY(after.physicalPassCount == 1u && after.blurPassesCulled == 2u);
    VERIFY(blurEnergy > 0u && blurEnergy < sharpEnergy && changed > 1000u && restoredDiff == 0u);

    REQUIRE_OK(SetRuntimeModalBackdropBlurEnabled(app, false));
    REQUIRE_OK(app.PushUiWindow(StringView("banner"), StringView(modal), UiLayerMode::Overlay));
    REQUIRE_OK(RequestRuntimeWorldCapture(app));
    REQUIRE_OK(RequestRuntimeFullFrameCapture(app));
    REQUIRE_OK(app.RenderFrame());
    REQUIRE_OK(ReadbackRuntimeWorldCaptureRGBA8(app, {sharp, sizeof(sharp)}));
    REQUIRE_OK(ReadbackRuntimeFullFrameCaptureRGBA8(app, {blurred, sizeof(blurred)}));
    REQUIRE_OK(app.ReadbackRGBA8({restored, sizeof(restored)}));
    const auto worldMarker = magenta(sharp), fullMarker = magenta(blurred);
    printf("banner world=%u full=%u final=%u\n", worldMarker, fullMarker, magenta(restored));
    VERIFY(worldMarker == 0u && fullMarker > 700u && memcmp(blurred, restored, sizeof(blurred)) == 0);
    REQUIRE_OK(app.PopUiWindow());

    uint32_t slots[16]{};
    OffscreenCameraConfig camera{};
    camera.kindMask = 1u << 31u;
    uint8_t colors[16][4]{};
    for (uint32_t i = 0u; i < 16u; ++i) {
        const auto made = CreateRuntimeOffscreenTarget(app, kDim, kDim);
        VERIFY(made.IsOk());
        slots[i] = made.Value();
        colors[i][0] = static_cast<uint8_t>((i % 4u) * 85u);
        colors[i][1] = static_cast<uint8_t>((i / 4u) * 85u);
        colors[i][2] = 255u;
        colors[i][3] = 255u;
        camera.clearColor = ColorF{colors[i][0] / 255.0f, colors[i][1] / 255.0f, 1.0f, 1.0f};
        REQUIRE_OK(SetRuntimeOffscreenTargetCamera(app, slots[i], camera));
    }
    VERIFY(CreateRuntimeOffscreenTarget(app, kDim, kDim).Code() == ErrorCode::OutOfCapacity);
    REQUIRE_OK(app.RenderFrame());
    const auto batch = QueryRuntimeFramePathTelemetry(app);
    printf("batch rendered=%u submits=%u\n", batch.offscreenTargetsRendered, batch.offscreenSubmitCount);
    VERIFY(batch.offscreenTargetsRendered == 16u && batch.offscreenSubmitCount == 16u);
    for (uint32_t i = 0u; i < 16u; ++i) {
        VERIFY(CheckTarget(app, slots[i], 2u, colors[i]));
    }
    REQUIRE_OK(app.RenderFrame());
    VERIFY(QueryRuntimeFramePathTelemetry(app).offscreenTargetsRendered == 0u);
    return true;
}

bool Run(AllocatorContext alloc, Unique<D3D12Device>& device, D3D12Device& replacement,
         D3D12Surface& nextSurface, D3D12Diagnostics& nextDiagnostics, const char* path, const char* id) noexcept {
    Array<uint8_t> manifest(alloc), shaders(alloc);
    VERIFY(Load(path, "pso_prewarm.json", manifest) && Load(path, "shaders.nvsh", shaders));
    Pixels pixels(*device);
    Pixels rebound(replacement);
    EmptyWorld host;
    Runtime2DApp app;
    ProjectConfig cfg{};
    cfg.allocator = alloc;
    cfg.device = device.Get();
    cfg.readbackProvider = &pixels;
    cfg.width = 192u;
    cfg.height = 96u;
    cfg.enableUi = true;
    cfg.headless = false;
    cfg.simulationMode = SimulationMode::ScriptDriven;
    cfg.simulationModeExplicit = true;
    cfg.scriptHost = &host;
    cfg.buildId = StringView(id);
    cfg.sessionId = 3098u;
    cfg.shaderManifestV2 = manifest.AsSpan();
    cfg.builtinNvsh = shaders.AsSpan();
    REQUIRE_OK(app.Initialize(cfg));

    const auto a = CreateRuntimeOffscreenTarget(app, kDim, kDim);
    const auto b = CreateRuntimeOffscreenTarget(app, kDim, kDim);
    VERIFY(a.IsOk() && b.IsOk());
    UiSlotMountDesc slots[2]{};
    for (auto& slot : slots) {
        slot.worldSpaceSource = true;
        slot.ownedByDocument = false;
        slot.sourceWidth = 64.0f;
        slot.sourceHeight = 64.0f;
    }
    slots[0].viewKey = StringView("left");
    slots[0].targetSlot = a.Value();
    slots[1].viewKey = StringView("right");
    slots[1].targetSlot = b.Value();
    constexpr char rml[] =
        "<rml><head><title>TD030</title></head><body style=\"width:192px;height:96px;\">"
        "<nova-view id=\"a\" view-key=\"left\" input-mode=\"box\" "
        "style=\"display:block;position:absolute;left:16px;top:16px;width:64px;height:64px;\"/>"
        "<nova-view id=\"b\" view-key=\"right\" input-mode=\"box\" "
        "style=\"display:block;position:absolute;left:112px;top:16px;width:64px;height:64px;\"/>"
        "</body></rml>";
    REQUIRE_OK(MountRuntimeUiPresentationDocumentForWindow(app, 1u, StringView("pair"), {slots, 2u}));
    REQUIRE_OK(app.PushUiWindow(StringView("pair"), StringView(rml), UiLayerMode::Overlay));
    OffscreenCameraConfig camA{}, camB{};
    camA.clearColor = ColorF{1, 0, 0, 1};
    camB.clearColor = ColorF{0, 1, 0, 1};
    REQUIRE_OK(SetRuntimeOffscreenTargetCamera(app, a.Value(), camA));
    REQUIRE_OK(SetRuntimeOffscreenTargetCamera(app, b.Value(), camB));
    REQUIRE_OK(app.RenderFrame());
    auto priorA = QueryRuntimeOffscreenTargetStatus(app, a.Value());
    auto priorB = QueryRuntimeOffscreenTargetStatus(app, b.Value());
    VERIFY(priorA.IsOk() && priorB.IsOk());
    const auto va = priorA.Value().contentVersion, vb = priorB.Value().contentVersion;
    const auto frame = app.PresentFrameId();
    const auto initialToken = app.Renderer()->LastSubmissionToken();
    VERIFY(initialToken.IsValid());
    const Vec2 left{48.0f, 48.0f}, right{144.0f, 48.0f};
    const auto hitA = HitTestRuntimeNovaViewLogical(app, left);
    const auto hitB = HitTestRuntimeNovaViewLogical(app, right);
    VERIFY(hitA.IsOk() && hitA.Value().hit && hitA.Value().targetSlot == a.Value());
    VERIFY(hitB.IsOk() && hitB.Value().hit && hitB.Value().targetSlot == b.Value());
    const auto retained = [&]() noexcept {
        const auto currentA = HitTestRuntimeNovaViewLogical(app, left);
        const auto currentB = HitTestRuntimeNovaViewLogical(app, right);
        VERIFY(currentA.IsOk() && currentA.Value().hit && currentA.Value().targetSlot == a.Value() &&
               currentA.Value().presentationToken == hitA.Value().presentationToken);
        VERIFY(currentB.IsOk() && currentB.Value().hit && currentB.Value().targetSlot == b.Value() &&
               currentB.Value().presentationToken == hitB.Value().presentationToken);
        return app.PresentFrameId() == frame && CheckTarget(app, a.Value(), va, kRed) &&
               CheckTarget(app, b.Value(), vb, kGreen);
    };
    puts("initial");
    VERIFY(retained());
    bool viewsOk = CheckViews(app, kRed, kGreen);

    camA.clearColor = ColorF{0, 0, 1, 1};
    camB.clearColor = ColorF{1, 1, 0, 1};
    REQUIRE_OK(SetRuntimeOffscreenTargetCamera(app, a.Value(), camA));
    REQUIRE_OK(SetRuntimeOffscreenTargetCamera(app, b.Value(), camB));
    SetRuntimeOffscreenUploadFaultForTest(app, b.Value(), true);
    const auto targetFault = app.RenderFrame();
    VERIFY(targetFault.Code() == ErrorCode::IOError && targetFault.GetError().position == b.Value());
    app.ClearLastError();
    puts("B upload rejected");
    VERIFY(retained());
    viewsOk = CheckViews(app, kRed, kGreen) && viewsOk;

    app.SetRenderGraphFaultModeForTest(RenderGraphFaultMode::FailSecondSegmentPreSubmit);
    const auto mainFault = app.RenderFrame();
    app.SetRenderGraphFaultModeForTest(RenderGraphFaultMode::None);
    VERIFY(mainFault.Code() == ErrorCode::InternalError && mainFault.GetError().position == 61u);
    const auto partial = app.Renderer()->LastSubmissionToken();
    VERIFY(partial.IsValid() && partial.value > initialToken.value);
    printf("main tokens first=%llu partial=%llu\n", static_cast<unsigned long long>(initialToken.value),
           static_cast<unsigned long long>(partial.value));
    app.ClearLastError();
    puts("main segment 2 rejected after offscreen submits");
    VERIFY(retained());

    // The main target may already contain new pixels. Only the published offscreen
    // targets, hit snapshots and presentation ID are transactional at this point.
    app.SetOffscreenPublishOrdinalFaultForTest(1u);
    const auto publishFault = app.RenderFrame();
    VERIFY(publishFault.Code() == ErrorCode::StaleLease);
    const auto submitted = app.Renderer()->LastSubmissionToken();
    VERIFY(submitted.IsValid() && submitted.value > partial.value);
    app.ClearLastError();
    printf("second publication rejected after main token=%llu\n", static_cast<unsigned long long>(submitted.value));
    VERIFY(retained());

    REQUIRE_OK(app.RenderFrame());
    puts("retry");
    VERIFY(app.PresentFrameId() == frame + 1u);
    // The pool burns one version for each failed candidate, even before upload.
    VERIFY(CheckTarget(app, a.Value(), va + 4u, kBlue) && CheckTarget(app, b.Value(), vb + 4u, kYellow));
    VERIFY(CheckViews(app, kBlue, kYellow) && viewsOk);

    // Four different consecutive clears force an allocation that was red, green
    // or initialization blue to be reused for another color.
    constexpr uint8_t kCyan[] = {0, 255, 255, 255}, kMagenta[] = {255, 0, 255, 255};
    camA.clearColor = ColorF{0, 1, 1, 1};
    camB.clearColor = ColorF{1, 0, 1, 1};
    const auto renderPair = [&]() noexcept {
        REQUIRE_OK(SetRuntimeOffscreenTargetCamera(app, a.Value(), camA));
        REQUIRE_OK(SetRuntimeOffscreenTargetCamera(app, b.Value(), camB));
        REQUIRE_OK(app.RenderFrame());
        return true;
    };
    puts("reuse after color change");
    VERIFY(renderPair());
    VERIFY(CheckTarget(app, a.Value(), va + 5u, kCyan) && CheckTarget(app, b.Value(), vb + 5u, kMagenta));
    VERIFY(CheckViews(app, kCyan, kMagenta));

    puts("device replacement");
    const auto initialGeneration = app.Renderer()->DeviceGeneration();
    app.OnDeviceLost();
    VERIFY(app.IsDeviceLost());
    // D3D12 shares a native device per adapter. Close the detached wrapper before
    // opening its successor so each live-object audit observes only its own resources.
    device.Reset();
    REQUIRE_OK(replacement.Open(nextSurface, nextDiagnostics, true));
    REQUIRE_OK(app.RebindDevice(&replacement, &rebound));
    VERIFY(!app.IsDeviceLost() && app.Renderer()->DeviceGeneration() != initialGeneration);
    const auto recovery = QueryRuntimeOffscreenRecoveryReport(app);
    VERIFY(recovery.allRecovered && recovery.recoveredTargetCount == 2u && recovery.failedTargetCount == 0u);
    camA.clearColor = ColorF{0, 1, 0, 1};
    camB.clearColor = ColorF{1, 0, 0, 1};
    VERIFY(renderPair());
    const auto afterA = QueryRuntimeOffscreenTargetStatus(app, a.Value());
    const auto afterB = QueryRuntimeOffscreenTargetStatus(app, b.Value());
    VERIFY(afterA.IsOk() && afterB.IsOk());
    VERIFY(CheckTarget(app, a.Value(), afterA.Value().contentVersion, kGreen));
    VERIFY(CheckTarget(app, b.Value(), afterB.Value().contentVersion, kRed));
    VERIFY(CheckViews(app, kGreen, kRed));
    const auto reboundHit = HitTestRuntimeNovaViewLogical(app, Vec2(48, 48));
    VERIFY(reboundHit.IsOk() && reboundHit.Value().hit && reboundHit.Value().targetSlot == a.Value());

    // Do not synchronize this frame with a readback before retiring the world.
    puts("world replacement");
    const auto previousWorld = app.ActiveWorldKey();
    const auto snapshot = app.TryExportWorldSnapshot();
    VERIFY(snapshot.IsOk());
    VERIFY(renderPair());
    REQUIRE_OK(app.ApplyWorldSnapshot(snapshot.Value()));
    VERIFY(app.ActiveWorldKey() != previousWorld);
    VERIFY(QueryRuntimeOffscreenTargetStatus(app, a.Value()).IsErr());
    VERIFY(QueryRuntimeOffscreenTargetStatus(app, b.Value()).IsErr());
    const auto retiredHit = HitTestRuntimeNovaViewLogical(app, Vec2(48, 48));
    VERIFY(retiredHit.IsOk() && !retiredHit.Value().hit);
    const auto fresh = CreateRuntimeOffscreenTarget(app, kDim, kDim);
    VERIFY(fresh.IsOk());
    camA.clearColor = ColorF{0, 0, 1, 1};
    REQUIRE_OK(SetRuntimeOffscreenTargetCamera(app, fresh.Value(), camA));
    REQUIRE_OK(app.RenderFrame());
    const auto finalStatus = QueryRuntimeOffscreenTargetStatus(app, fresh.Value());
    VERIFY(finalStatus.IsOk());
    const auto newWorldHit = HitTestRuntimeNovaViewLogical(app, Vec2(48, 48));
    VERIFY(newWorldHit.IsOk() && !newWorldHit.Value().hit);
    VERIFY(CheckTarget(app, fresh.Value(), finalStatus.Value().contentVersion, kBlue));
    app.Shutdown();
    host.stripes = true;
    cfg.device = &replacement;
    cfg.readbackProvider = &rebound;
    cfg.sessionId = 3099u;
    Runtime2DApp post;
    REQUIRE_OK(post.Initialize(cfg));
    return CheckPostAndCapacity(post);
}
} // namespace

int main(int argc, char** argv) {
    if (argc != 3) {
        puts("usage: nova_td030_d3d12_tests <shader-directory> <build-id>");
        return 2;
    }
    HeapAllocator heap;
    HWND window = CreateWindowExW(0, L"STATIC", L"TD030", WS_POPUP, 0, 0, 192, 96, nullptr, nullptr,
                                  GetModuleHandleW(nullptr), nullptr);
    if (!window)
        return 1;
    HWND second = CreateWindowExW(0, L"STATIC", L"TD030 rebound", WS_POPUP, 0, 0, 192, 96, nullptr, nullptr,
                                  GetModuleHandleW(nullptr), nullptr);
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
    ok = ok && heap.ActiveCount() == 0u && heap.ActiveBytes() == 0u;
    puts(ok ? "PASS TD030 D3D12" : "FAIL TD030 D3D12");
    return ok ? 0 : 1;
}

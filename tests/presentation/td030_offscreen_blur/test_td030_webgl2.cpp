// Wave 2 Real GPU Pixel Verification (Emscripten + WebGL2 + Headless Chrome):
// Proves real GPU pixel output for:
//   - TD-030 2-window camera isolation (moving camA changes rtA pixels, 0 pixel diff on rtB)
//   - TD-030 257x129 non-aligned offscreen RT real pixel readback
//   - TD-020 Path B real 2-pass separable Gaussian modal backdrop blur softening + dead-pass culling on close
//   - TD-020 Path C world-only capture (excludes UI) vs full-frame capture (includes UI) + presentation parity
//   - Real WebGL2 frame timing, zero steady WaitIdle, zero GL errors, zero CPU/GPU leaks.
//
// Strictly zero-STL (ADR-0012).

#include <inttypes.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "memory/allocator.hpp"
#include "presentation/assembly/runtime_presentation_bridge.hpp"
#include "renderer_2d.hpp"
#include "runtime_app.hpp"
#include "script_world_api.hpp"
#include "webgl2_device.hpp"

#ifdef __EMSCRIPTEN__
#include <emscripten/emscripten.h>
#endif

namespace {

using namespace nova;
using namespace nova::rhi;
using namespace nova::rhi::webgl2;
using namespace nova::runtime2d;
using namespace nova::runtime2d::presentation;

constexpr uint32_t kW = 320u;
constexpr uint32_t kH = 192u;
constexpr size_t kMainBytes = static_cast<size_t>(kW) * static_cast<size_t>(kH) * 4u;
constexpr uint32_t kRtDim = 96u;
constexpr size_t kRtBytes = static_cast<size_t>(kRtDim) * static_cast<size_t>(kRtDim) * 4u;
constexpr uint32_t kOddW = 257u;
constexpr uint32_t kOddH = 129u;
constexpr size_t kOddBytes = static_cast<size_t>(kOddW) * static_cast<size_t>(kOddH) * 4u;

uint8_t gRtA1[kRtBytes]{};
uint8_t gRtA2[kRtBytes]{};
uint8_t gRtB1[kRtBytes]{};
uint8_t gRtB2[kRtBytes]{};
uint8_t gOddBuf[kOddBytes]{};
uint8_t gSharpMain[kMainBytes]{};
uint8_t gBlurMain[kMainBytes]{};
uint8_t gAfterCloseMain[kMainBytes]{};
uint8_t gWorldCap[kMainBytes]{};
uint8_t gFullCap[kMainBytes]{};
uint8_t gMainAfterCap[kMainBytes]{};
char gReport[2048]{};

constexpr char kCharWinRml[] =
    "<rml><head><title>CharWin</title></head>"
    "<body style=\"width: 320px; height: 192px;\">"
    "<nova-view id=\"nv_char\" view-key=\"preview\" input-mode=\"box\" "
    "style=\"display: block; position: absolute; left: 8px; top: 8px; width: 96px; height: 96px; pointer-events: auto;\"/>"
    "</body></rml>";

constexpr char kShopWinRml[] =
    "<rml><head><title>ShopWin</title></head>"
    "<body style=\"width: 320px; height: 192px;\">"
    "<nova-view id=\"nv_shop\" view-key=\"preview\" input-mode=\"box\" "
    "style=\"display: block; position: absolute; left: 200px; top: 8px; width: 96px; height: 96px; pointer-events: auto;\"/>"
    "</body></rml>";

constexpr char kUiBannerRml[] =
    "<rml><head><title>Banner</title></head>"
    "<body style=\"width: 320px; height: 192px;\">"
    "<div id=\"banner\" style=\"display: block; position: absolute; left: 8px; top: 8px; width: 140px; height: 32px; background-color: #ff00ff;\"></div>"
    "</body></rml>";

constexpr char kModalSmallRml[] =
    "<rml><head><title>Modal</title></head>"
    "<body style=\"width: 320px; height: 192px;\">"
    "<div id=\"m\" style=\"display: block; position: absolute; left: 240px; top: 140px; width: 60px; height: 40px; background-color: #203060;\"></div>"
    "</body></rml>";

UiSlotMountDesc MakeSampleSlot(const char* viewKey, uint32_t targetSlot, float w, float h) noexcept {
    UiSlotMountDesc d{};
    d.viewKey = StringView(viewKey);
    d.targetSlot = targetSlot;
    d.worldSpaceSource = true;
    d.ownedByDocument = false;
    d.interactive = true;
    d.sourceWidth = w;
    d.sourceHeight = h;
    return d;
}

class GpuPixelScriptHost final : public IScriptHost2D {
public:
    Result<void> LoadSource(StringView, StringView) noexcept override { return Result<void>::Success(); }
    Result<void> TryReload(StringView, StringView) noexcept override { return Result<void>::Success(); }
    Result<void> Step(const ScriptTickInput&, ScriptTickOutput&) noexcept override { return Result<void>::Success(); }
    Result<void> ExportState(Span<ScriptFieldKV>, uint32_t& outCount) const noexcept override {
        outCount = 0u;
        return Result<void>::Success();
    }
    Result<void> ImportState(Span<const ScriptFieldKV>) noexcept override { return Result<void>::Success(); }
    Result<void> Reset() noexcept override { return Result<void>::Success(); }
    uint32_t CurrentVersion() const noexcept override { return 1u; }
    uint32_t BindingFailureCount() const noexcept override { return 0u; }
    uint64_t BoundTypeGuid() const noexcept override { return UINT64_C(0x5444303330000002); }
    bool SupportsWorldContext() const noexcept override { return true; }

    Result<void> ResetWorld(IScriptWorldContext& world) noexcept override {
        // High-contrast vertical stripes in world space for clear camera motion & real blur edge energy measurement.
        for (uint32_t i = 0u; i < 6u; ++i) {
            ScriptSpawnEntityDesc s{};
            s.uuid = ScriptEntityUuid{1u, static_cast<uint64_t>(i) + 1u};
            s.kind = 1u;
            s.local.x = 60.0f + static_cast<float>(i) * 40.0f;
            s.local.y = 96.0f;
            s.width = 16.0f;
            s.height = 120.0f;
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
        // Distinct green marker for window B at (500, 100).
        ScriptSpawnEntityDesc b{};
        b.uuid = ScriptEntityUuid{1u, 100u};
        b.kind = 2u;
        b.local.x = 500.0f;
        b.local.y = 100.0f;
        b.width = 32.0f;
        b.height = 32.0f;
        Result<void> rb = world.QueueSpawnEntity(b);
        if (rb.IsOk()) {
            ScriptSpriteVisualDesc vb{};
            vb.shape = ScriptShapeKind::SdfRect;
            vb.colorRgba = 0xFF30F040u;
            vb.blend = ScriptBlendMode::Opaque;
            rb = world.StageSpriteVisualByUuid(b.uuid, vb);
        }
        return rb;
    }

    Result<void> StepWorld(IScriptWorldContext&) noexcept override { return Result<void>::Success(); }
};

class WebGL2Readback final : public IReadbackProvider {
public:
    explicit WebGL2Readback(WebGL2Device& dev) noexcept : m_dev(dev) {}
    Result<void> ReadTextureRGBA8(TextureHandle texture, uint32_t, uint32_t, Span<uint8_t> outRgba) noexcept override {
        lastRead = texture;
        return m_dev.ReadTextureRGBA8TopLeft(texture, 0u, outRgba);
    }

    TextureHandle lastRead{};

private:
    WebGL2Device& m_dev;
};

size_t CountDiffPx(const uint8_t* a, const uint8_t* b, size_t byteLen) noexcept {
    size_t diff = 0u;
    for (size_t i = 0u; i + 3u < byteLen; i += 4u) {
        if (a[i] != b[i] || a[i + 1u] != b[i + 1u] || a[i + 2u] != b[i + 2u] || a[i + 3u] != b[i + 3u]) {
            ++diff;
        }
    }
    return diff;
}

size_t CountNonColorPx(const uint8_t* img, size_t byteLen, uint8_t r0, uint8_t g0, uint8_t b0) noexcept {
    size_t count = 0u;
    for (size_t i = 0u; i + 3u < byteLen; i += 4u) {
        const int dr = static_cast<int>(img[i]) - static_cast<int>(r0);
        const int dg = static_cast<int>(img[i + 1u]) - static_cast<int>(g0);
        const int db = static_cast<int>(img[i + 2u]) - static_cast<int>(b0);
        if (dr * dr + dg * dg + db * db > 64) {
            ++count;
        }
    }
    return count;
}

// Sum of |R(x+1,y) - R(x,y)| across the world stripe region [x: 20..220, y: 50..130] (strictly outside modal box).
uint64_t MeasureHorizontalEdgeEnergy(const uint8_t* img, uint32_t w, uint32_t h) noexcept {
    uint64_t energy = 0u;
    for (uint32_t y = 50u; y < 130u && y < h; ++y) {
        for (uint32_t x = 20u; x + 1u < 220u && x + 1u < w; ++x) {
            const size_t i0 = (static_cast<size_t>(y) * w + x) * 4u;
            const size_t i1 = i0 + 4u;
            const int d0 = static_cast<int>(img[i1]) - static_cast<int>(img[i0]);
            const int d1 = static_cast<int>(img[i1 + 1u]) - static_cast<int>(img[i0 + 1u]);
            const int d2 = static_cast<int>(img[i1 + 2u]) - static_cast<int>(img[i0 + 2u]);
            energy += static_cast<uint64_t>(d0 < 0 ? -d0 : d0) + static_cast<uint64_t>(d1 < 0 ? -d1 : d1) +
                      static_cast<uint64_t>(d2 < 0 ? -d2 : d2);
        }
    }
    return energy;
}

size_t CountMagentaBannerPx(const uint8_t* img, uint32_t w, uint32_t h) noexcept {
    size_t hits = 0u;
    for (uint32_t y = 10u; y < 38u && y < h; ++y) {
        for (uint32_t x = 10u; x < 144u && x < w; ++x) {
            const size_t idx = (static_cast<size_t>(y) * w + x) * 4u;
            if (img[idx] > 200u && img[idx + 1u] < 40u && img[idx + 2u] > 200u) {
                ++hits;
            }
        }
    }
    return hits;
}

// Exercise a borrowed image and both backpressure paths on the real WebGL2
// device. Run outside the measured burst. Only fence polling is delayed.
bool CheckAttachmentRetry(Runtime2DApp& app, WebGL2Device& dev, WebGL2Readback& rb, uint32_t target,
                          const char*& stage, uint32_t& checks) noexcept {
    stage = "borrow_previous";
    if (!ReadbackRuntimeOffscreenTargetRGBA8(app, target, {gOddBuf, kOddBytes})) return false;
    const auto previous = rb.lastRead;
    const auto borrowed = dev.CreateTextureView(previous, {});
    if (!borrowed) return false;
    OffscreenCameraConfig camera{};
    camera.kindMask = 1u << 31u;
    camera.clearColor = ColorF{1, 0, 0, 1};
    if (!SetRuntimeOffscreenTargetCamera(app, target, camera) || !app.RenderFrame() ||
        !ReadbackRuntimeOffscreenTargetRGBA8(app, target, {gOddBuf, kOddBytes})) return false;
    const auto current = rb.lastRead;
    if (current == previous || CountNonColorPx(gOddBuf, kOddBytes, 255u, 0u, 0u) != 0u) return false;
    ++checks;

    stage = "deletion_queue_full";
    if (!app.RenderFrame()) return false;
    dev.SimulateNextFenceTimeoutsForTest(64u);
    const auto token = dev.LastSubmittedToken();
    if (dev.IsComplete(token)) return false;
    for (size_t i = dev.PendingDeferredCount(); i < 256u; ++i) {
        const auto view = dev.CreateTextureView(current, {});
        if (!view || !dev.DestroyTextureView(view.Value())) return false;
    }
    if (dev.PendingDeferredCount() != 256u || dev.IsComplete(token)) return false;
    ++checks;

    // Exhaust view records to fail the initial attachment clear before submit.
    // Unlike a failed native fence, this leaves the GL device operational.
    stage = "init_view_exhaustion";
    TextureViewHandle holds[DeviceBase::kDefaultResourceTableBudget]{};
    size_t count = 0u;
    while (count < DeviceBase::kDefaultResourceTableBudget) {
        const auto view = dev.CreateTextureView(current, {});
        if (!view) {
            if (view.Code() != ErrorCode::OutOfCapacity) return false;
            break;
        }
        holds[count++] = view.Value();
    }
    if (!count || dev.LiveTextureViewCount() != DeviceBase::kDefaultResourceTableBudget) return false;
    const auto version = QueryRuntimeOffscreenTargetStatus(app, target);
    const auto frame = app.PresentFrameId();
    const auto textures = dev.LiveTextureCount();
    const auto pending = dev.TextureRetirements().pendingTextures;
    const auto reject = [&]() {
        const auto denied = CreateRuntimeOffscreenTarget(app, kOddW, kOddH);
        return denied.Code() == ErrorCode::OutOfCapacity && dev.LastSubmittedToken().value == token.value &&
               dev.LiveTextureCount() == textures && app.PresentFrameId() == frame &&
               dev.TextureRetirements().pendingTextures == pending + 1u && dev.GetTextureDesc(previous).IsOk();
    };
    if (!version || !reject() || dev.DestroyTextureView(borrowed.Value()).Code() != ErrorCode::OutOfCapacity ||
        dev.IsComplete(token)) return false;
    ++checks;
    stage = "pinned_creation_retry";
    if (!dev.WaitIdle()) return false;
    while (count) {
        if (!dev.DestroyTextureView(holds[--count])) return false;
    }
    if (!reject() || !dev.DestroyTextureView(borrowed.Value())) return false;
    dev.Poll();
    dev.CollectGarbage();
    if (dev.TextureRetirements().pendingTextures != pending || dev.GetTextureDesc(previous).IsOk()) return false;
    ++checks;

    stage = "same_size_reinitialized";
    const auto added = CreateRuntimeOffscreenTarget(app, kOddW, kOddH);
    if (!added || !ReadbackRuntimeOffscreenTargetRGBA8(app, added.Value(), {gWorldCap, kOddBytes}) ||
        rb.lastRead == current || rb.lastRead == previous || dev.LiveTextureCount() != textures ||
        CountNonColorPx(gWorldCap, kOddBytes, 26u, 56u, 92u) != 0u) return false;
    const auto after = QueryRuntimeOffscreenTargetStatus(app, target);
    if (!after || after.Value().contentVersion != version.Value().contentVersion ||
        !ReadbackRuntimeOffscreenTargetRGBA8(app, target, {gWorldCap, kOddBytes}) || rb.lastRead != current ||
        CountDiffPx(gOddBuf, gWorldCap, kOddBytes) != 0u || app.PresentFrameId() != frame) return false;
    ++checks;
    return true;
}

} // namespace

extern "C" {

#ifdef __EMSCRIPTEN__
EMSCRIPTEN_KEEPALIVE
#endif
const char* nova_td030_webgl2_run() {
    HeapAllocator heap;
    AllocatorContext alloc = heap.Context();
    bool ok = true;
    const char* stage = "init";

    size_t diffRtA = 0u;
    size_t diffRtB = 0u;
    size_t oddNonClear = 0u;
    uint64_t sharpEdge = 0u;
    uint64_t blurEdge = 0u;
    size_t diffSharpBlur = 0u;
    size_t diffAfterClose = 0u;
    size_t worldCapMagenta = 0u;
    size_t fullCapMagenta = 0u;
    size_t diffWorldVsFull = 0u;
    size_t diffMainVsFull = 0u;
    uint32_t blurPhysPasses = 0u;
    uint32_t closedPhysPasses = 0u;
    uint32_t steadyWaitIdle = 0u;
    uint32_t glErr = 0u;
    uint32_t retryChecks = 0u;
    double perfAvgMs = 0.0;
    uint32_t errCode = 0u;
    uint32_t errPos = 0u;
    char errMsg[128]{};

    {
        WebGL2DeviceDesc wdesc{};
        wdesc.canvasSelector = "#canvas";
        wdesc.uploadRingBytes = 4u * 1024u * 1024u;
        Result<Unique<WebGL2Device>> devRes = WebGL2Device::Create(alloc, wdesc);
        if (devRes.IsErr() || !devRes.Value()) {
            snprintf(gReport, sizeof(gReport), "FAIL stage=create_device code=%u",
                     static_cast<unsigned>(devRes.Code()));
            return gReport;
        }
        Unique<WebGL2Device> dev = std::move(devRes.Value());
        WebGL2Readback rb(*dev);
        GpuPixelScriptHost host{};
        Runtime2DApp app{};

        ProjectConfig cfg{};
        cfg.allocator = alloc;
        cfg.device = dev.Get();
        cfg.readbackProvider = &rb;
        cfg.width = kW;
        cfg.height = kH;
        cfg.dpr = 1.0f;
        cfg.fixedDeltaSeconds = 1.0 / 60.0;
        cfg.enableUi = true;
        cfg.headless = false;
        cfg.simulationMode = SimulationMode::ScriptDriven;
        cfg.simulationModeExplicit = true;
        cfg.scriptHost = &host;
        cfg.buildId = StringView("td030_webgl2");
        cfg.sessionId = 3099u;

        if (app.Initialize(cfg).IsErr()) {
            stage = "app_init";
            ok = false;
        }
        if (ok) {
            // Position main camera over the world stripes BEFORE creating offscreen targets
            // so all offscreen RTs belong to the same world epoch.
            WorldSnapshotData snap = app.ExportWorldSnapshot();
            snap.cameraX = 160.0f;
            snap.cameraY = 96.0f;
            snap.cameraZoom = 1.0f;
            if (app.ApplyWorldSnapshot(snap).IsErr()) {
                stage = "app_init_cam";
                ok = false;
            }
        }

        // 1. TD-030 2-window camera isolation + 257x129 non-aligned RT real pixel readback.
        uint32_t rtA = 0u, rtB = 0u, rtOdd = 0u;
        if (ok) {
            stage = "offscreen_setup";
            Result<uint32_t> rA = CreateRuntimeOffscreenTarget(app, kRtDim, kRtDim);
            Result<uint32_t> rB = CreateRuntimeOffscreenTarget(app, kRtDim, kRtDim);
            Result<uint32_t> rOdd = CreateRuntimeOffscreenTarget(app, kOddW, kOddH);
            if (rA.IsErr() || rB.IsErr() || rOdd.IsErr()) {
                ok = false;
            } else {
                rtA = rA.Value();
                rtB = rB.Value();
                rtOdd = rOdd.Value();
            }
        }
        if (ok) {
            UiSlotMountDesc sA = MakeSampleSlot("preview", rtA, static_cast<float>(kRtDim), static_cast<float>(kRtDim));
            UiSlotMountDesc sB = MakeSampleSlot("preview", rtB, static_cast<float>(kRtDim), static_cast<float>(kRtDim));
            ok = MountRuntimeUiPresentationDocumentForWindow(app, 1u, StringView("char_win"),
                                                             Span<const UiSlotMountDesc>(&sA, 1u))
                     .IsOk() &&
                 MountRuntimeUiPresentationDocumentForWindow(app, 2u, StringView("shop_win"),
                                                             Span<const UiSlotMountDesc>(&sB, 1u))
                     .IsOk() &&
                 app.PushUiWindow(StringView("char_win"), StringView(kCharWinRml), UiLayerMode::Overlay).IsOk() &&
                 app.PushUiWindow(StringView("shop_win"), StringView(kShopWinRml), UiLayerMode::Overlay).IsOk();
        }
        if (ok) {
            stage = "offscreen_render_1";
            OffscreenCameraConfig camA{};
            camA.position = Vec2(100.0f, 96.0f);
            camA.zoom = 1.0f;
            camA.clearColor = ColorF{0.05f, 0.05f, 0.12f, 1.0f};
            camA.kindMask = (1u << 1u);

            OffscreenCameraConfig camB{};
            camB.position = Vec2(500.0f, 100.0f);
            camB.zoom = 1.0f;
            camB.clearColor = ColorF{0.05f, 0.12f, 0.05f, 1.0f};
            camB.kindMask = (1u << 2u);

            OffscreenCameraConfig camOdd{};
            camOdd.position = Vec2(140.0f, 96.0f);
            camOdd.zoom = 1.0f;
            camOdd.clearColor = ColorF{0.08f, 0.04f, 0.10f, 1.0f};
            camOdd.kindMask = (1u << 1u);

            ok = SetRuntimeOffscreenTargetCamera(app, rtA, camA).IsOk() &&
                 SetRuntimeOffscreenTargetCamera(app, rtB, camB).IsOk() &&
                 SetRuntimeOffscreenTargetCamera(app, rtOdd, camOdd).IsOk() && app.RenderFrame().IsOk() &&
                 ReadbackRuntimeOffscreenTargetRGBA8(app, rtA, Span<uint8_t>(gRtA1, kRtBytes)).IsOk() &&
                 ReadbackRuntimeOffscreenTargetRGBA8(app, rtB, Span<uint8_t>(gRtB1, kRtBytes)).IsOk() &&
                 ReadbackRuntimeOffscreenTargetRGBA8(app, rtOdd, Span<uint8_t>(gOddBuf, kOddBytes)).IsOk();

            if (ok) {
                stage = "offscreen_preserve_published_pixels";
                const auto priorA = QueryRuntimeOffscreenTargetStatus(app, rtA);
                const uint64_t presented = app.PresentFrameId();
                OffscreenCameraConfig rejected = camA;
                rejected.clearColor = ColorF{1.0f, 0.0f, 0.0f, 1.0f};
                rejected.position = Vec2(900.0f, 900.0f);
                app.SetRenderGraphFaultModeForTest(RenderGraphFaultMode::FailSecondSegmentPreSubmit);
                ok = SetRuntimeOffscreenTargetCamera(app, rtA, rejected).IsOk() && app.RenderFrame().IsErr();
                app.SetRenderGraphFaultModeForTest(RenderGraphFaultMode::None);
                app.ClearLastError();
                const auto after = QueryRuntimeOffscreenTargetStatus(app, rtA);
                ok = ok && app.PresentFrameId() == presented && priorA.IsOk() && after.IsOk() &&
                     priorA.Value().contentVersion == after.Value().contentVersion &&
                     ReadbackRuntimeOffscreenTargetRGBA8(app, rtA, Span<uint8_t>(gRtA2, kRtBytes)).IsOk() &&
                     CountDiffPx(gRtA1, gRtA2, kRtBytes) == 0u;
            }
            if (ok) {
                stage = "offscreen_move_camA";
                oddNonClear = CountNonColorPx(gOddBuf, kOddBytes, 20u, 10u, 26u);
                camA.position = Vec2(124.0f, 96.0f); // Shift camera A by +24px
                ok = SetRuntimeOffscreenTargetCamera(app, rtA, camA).IsOk() && app.RenderFrame().IsOk() &&
                     ReadbackRuntimeOffscreenTargetRGBA8(app, rtA, Span<uint8_t>(gRtA2, kRtBytes)).IsOk() &&
                     ReadbackRuntimeOffscreenTargetRGBA8(app, rtB, Span<uint8_t>(gRtB2, kRtBytes)).IsOk();
                if (ok) {
                    diffRtA = CountDiffPx(gRtA1, gRtA2, kRtBytes);
                    diffRtB = CountDiffPx(gRtB1, gRtB2, kRtBytes);
                    if (diffRtA == 0u || diffRtB != 0u || oddNonClear < 100u) {
                        ok = false;
                    }
                }
            }
        }

        // Close char_win & shop_win so main world stripes are clearly visible for Path B blur & Path C capture!
        if (ok) {
            stage = "path_b_blur";
            (void)app.PopUiWindow();
            (void)app.PopUiWindow();
            (void)CloseRuntimeUiPresentationDocument(app, 2u, 1u);
            (void)CloseRuntimeUiPresentationDocument(app, 1u, 1u);

            ok = SetRuntimeModalBackdropBlurEnabled(app, true).IsOk() && app.RenderFrame().IsOk() &&
                 app.ReadbackRGBA8(Span<uint8_t>(gSharpMain, kMainBytes)).IsOk();
            if (ok) {
                const FramePathTelemetry telClosed = QueryRuntimeFramePathTelemetry(app);
                closedPhysPasses = telClosed.physicalPassCount;
                sharpEdge = MeasureHorizontalEdgeEnergy(gSharpMain, kW, kH);

                // Push modal -> Path B real 2-pass blur executes!
                ok = app.PushUiWindow(StringView("modal_s"), StringView(kModalSmallRml), UiLayerMode::Modal).IsOk() &&
                     app.RenderFrame().IsOk() && app.ReadbackRGBA8(Span<uint8_t>(gBlurMain, kMainBytes)).IsOk();
                if (ok) {
                    const FramePathTelemetry telOpen = QueryRuntimeFramePathTelemetry(app);
                    blurPhysPasses = telOpen.physicalPassCount;
                    blurEdge = MeasureHorizontalEdgeEnergy(gBlurMain, kW, kH);
                    diffSharpBlur = CountDiffPx(gSharpMain, gBlurMain, kMainBytes);

                    // Pop modal -> blur culled, scene returns identically to sharp!
                    ok = app.PopUiWindow().IsOk() && app.RenderFrame().IsOk() &&
                         app.ReadbackRGBA8(Span<uint8_t>(gAfterCloseMain, kMainBytes)).IsOk();
                    if (ok) {
                        diffAfterClose = CountDiffPx(gSharpMain, gAfterCloseMain, kMainBytes);
                    }
                    if (closedPhysPasses != 1u || blurPhysPasses != 4u || !telOpen.modalBackdropBlurActive ||
                        telOpen.blurPassesExecuted != 2u || diffSharpBlur < 500u || blurEdge >= sharpEdge ||
                        diffAfterClose != 0u) {
                        ok = false;
                    }
                }
            }
        }

        // 3. TD-020 Path C: World-only capture (excludes UI banner) vs Full-frame capture (includes UI banner).
        if (ok) {
            stage = "path_c_capture";
            ok = SetRuntimeModalBackdropBlurEnabled(app, false).IsOk() &&
                 app.PushUiWindow(StringView("banner"), StringView(kUiBannerRml), UiLayerMode::Overlay).IsOk() &&
                 RequestRuntimeWorldCapture(app).IsOk() && RequestRuntimeFullFrameCapture(app).IsOk() &&
                 app.RenderFrame().IsOk() &&
                 ReadbackRuntimeWorldCaptureRGBA8(app, Span<uint8_t>(gWorldCap, kMainBytes)).IsOk() &&
                 ReadbackRuntimeFullFrameCaptureRGBA8(app, Span<uint8_t>(gFullCap, kMainBytes)).IsOk() &&
                 app.ReadbackRGBA8(Span<uint8_t>(gMainAfterCap, kMainBytes)).IsOk();
            if (ok) {
                worldCapMagenta = CountMagentaBannerPx(gWorldCap, kW, kH);
                fullCapMagenta = CountMagentaBannerPx(gFullCap, kW, kH);
                diffWorldVsFull = CountDiffPx(gWorldCap, gFullCap, kMainBytes);
                diffMainVsFull = CountDiffPx(gMainAfterCap, gFullCap, kMainBytes);
                if (worldCapMagenta != 0u || fullCapMagenta < 1000u || diffWorldVsFull < 1000u ||
                    diffMainVsFull != 0u) {
                    ok = false;
                }
            }
        }

        // 4. Real WebGL2 steady-state perf (3 frames in-flight synchronously with 0 WaitIdle;
        //    WebGL2 glFenceSync spec §3.7.14 requires JS event loop yields between ring wrap).
        if (ok) {
            stage = "webgl2_perf";
            Result<void> step = SetRuntimeModalBackdropBlurEnabled(app, true);
            if (step.IsOk()) {
                step = app.PushUiWindow(StringView("modal_p"), StringView(kModalSmallRml), UiLayerMode::Modal);
                if (step.IsErr()) {
                    stage = "webgl2_perf_push";
                }
            }
            OffscreenCameraConfig pCamA{};
            OffscreenCameraConfig pCamB{};
            pCamA.kindMask = (1u << 1u);
            pCamB.kindMask = (1u << 2u);
            pCamB.position = Vec2(500.0f, 100.0f);
            // Warmup frame + explicit drain before measuring steady 3-frame pipelined burst.
            if (step.IsOk()) {
                step = SetRuntimeOffscreenTargetCamera(app, rtA, pCamA);
                if (step.IsErr()) {
                    stage = "webgl2_perf_camA";
                }
            }
            if (step.IsOk()) {
                step = SetRuntimeOffscreenTargetCamera(app, rtB, pCamB);
                if (step.IsErr()) {
                    stage = "webgl2_perf_camB";
                }
            }
            if (step.IsOk()) {
                step = app.RenderFrame();
                if (step.IsErr()) {
                    stage = "webgl2_perf_warmup_render";
                    errCode = static_cast<uint32_t>(step.Code());
                    errPos = step.GetError().position;
                    snprintf(errMsg, sizeof(errMsg), "%.*s", static_cast<int>(step.GetError().message.Size()),
                             step.GetError().message.Data() != nullptr ? step.GetError().message.Data() : "");
                }
            }
            if (step.IsOk()) {
                step = dev->WaitIdle();
                if (step.IsErr()) {
                    stage = "webgl2_perf_wait";
                }
            }
            ok = step.IsOk();
            const uint32_t wiStart = app.Renderer()->WaitIdleCallCount();
#ifdef __EMSCRIPTEN__
            const double t0 = emscripten_get_now();
#else
            const double t0 = 0.0;
#endif
            for (uint32_t f = 0u; f < 3u && ok; ++f) {
                pCamA.position = Vec2(80.0f + static_cast<float>(f) * 8.0f, 96.0f);
                pCamB.position = Vec2(490.0f + static_cast<float>(f) * 4.0f, 100.0f);
                Result<void> fs = SetRuntimeOffscreenTargetCamera(app, rtA, pCamA);
                if (fs.IsOk()) {
                    fs = SetRuntimeOffscreenTargetCamera(app, rtB, pCamB);
                }
                if (fs.IsOk()) {
                    fs = app.RenderFrame();
                    if (fs.IsErr()) {
                        stage = (f == 0u) ? "webgl2_perf_f0" : (f == 1u ? "webgl2_perf_f1" : "webgl2_perf_f2");
                        errCode = static_cast<uint32_t>(fs.Code());
                        errPos = fs.GetError().position;
                        snprintf(errMsg, sizeof(errMsg), "%.*s", static_cast<int>(fs.GetError().message.Size()),
                                 fs.GetError().message.Data() != nullptr ? fs.GetError().message.Data() : "");
                    }
                }
                ok = fs.IsOk();
            }
#ifdef __EMSCRIPTEN__
            const double t1 = emscripten_get_now();
#else
            const double t1 = 0.0;
#endif
            steadyWaitIdle = app.Renderer()->WaitIdleCallCount() - wiStart;
            perfAvgMs = (t1 - t0) / 3.0;
            if (ok && steadyWaitIdle != 0u) {
                stage = "webgl2_perf_waitidle";
                ok = false;
            }
        }

        if (ok) ok = CheckAttachmentRetry(app, *dev, rb, rtOdd, stage, retryChecks);
        glErr = dev->PollGlError();
        if (glErr != 0u) {
            ok = false;
        }
        app.Shutdown();
        dev.Reset();
    }

    const size_t leakBytes = heap.ActiveBytes();
    if (leakBytes != 0u) {
        ok = false;
    }

    snprintf(gReport, sizeof(gReport),
             "%s stage=%s err=%u@%u(%s) diffRtA=%zu diffRtB=%zu oddNonClear=%zu sharpEdge=%" PRIu64 " blurEdge=%" PRIu64
             " diffSharpBlur=%zu diffAfterClose=%zu blurPhys=%u closedPhys=%u worldMagenta=%zu fullMagenta=%zu"
             " diffWorldFull=%zu diffMainFull=%zu steadyWaitIdle=%u glErr=%u avgMs=%.3f leaks=%zu attachmentRetry=%u",
             ok ? "PASS" : "FAIL", stage, errCode, errPos, errMsg, diffRtA, diffRtB, oddNonClear, sharpEdge, blurEdge,
             diffSharpBlur, diffAfterClose, blurPhysPasses, closedPhysPasses, worldCapMagenta, fullCapMagenta,
             diffWorldVsFull, diffMainVsFull, steadyWaitIdle, glErr, perfAvgMs, leakBytes, retryChecks);
    return gReport;
}

} // extern "C"

#include <inttypes.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "memory/allocator.hpp"
#include "runtime_app.hpp"
#include "arena_simulation.hpp"
#include "webgl2_device.hpp"

#ifdef __EMSCRIPTEN__
#include <emscripten/emscripten.h>
#endif

namespace {

using namespace nova;
using namespace nova::rhi;
using namespace nova::rhi::webgl2;
using namespace nova::runtime2d;

constexpr uint32_t kW = 640u;
constexpr uint32_t kH = 384u;
constexpr size_t kFrameBytes = static_cast<size_t>(kW) * static_cast<size_t>(kH) * 4u;

uint8_t gFrameZh[kFrameBytes]{};
uint8_t gFrameEn[kFrameBytes]{};
uint8_t gFramePngA[kFrameBytes]{};
uint8_t gFramePngC[kFrameBytes]{};
uint8_t gFramePngBad[kFrameBytes]{};
uint8_t gFrameRecovered[kFrameBytes]{};
char gReport[1024]{};

#define R2D_HIERARCHY_WEBGL 1
#include "hierarchy_visibility.inc"
#undef R2D_HIERARCHY_WEBGL
#include "camera_projection.inc"

uint32_t GlTestCrc32(const uint8_t* data, size_t len) noexcept {
    uint32_t crc = 0xFFFFFFFFu;
    for (size_t i = 0u; i < len; ++i) {
        crc ^= data[i];
        for (uint32_t b = 0u; b < 8u; ++b) {
            crc = (crc >> 1u) ^ ((crc & 1u) != 0u ? 0xEDB88320u : 0u);
        }
    }
    return ~crc;
}

bool PushBE32(Array<uint8_t>& out, uint32_t v) noexcept {
    return out.TryPushBack(static_cast<uint8_t>((v >> 24u) & 0xFFu)) &&
           out.TryPushBack(static_cast<uint8_t>((v >> 16u) & 0xFFu)) &&
           out.TryPushBack(static_cast<uint8_t>((v >> 8u) & 0xFFu)) &&
           out.TryPushBack(static_cast<uint8_t>(v & 0xFFu));
}

bool BuildSolidPng(AllocatorContext alloc, uint32_t w, uint32_t h, uint8_t r, uint8_t g, uint8_t b, uint8_t a,
                   Array<uint8_t>& out) noexcept {
    const uint32_t stride = w * 4u + 1u;
    const uint32_t rawLen = stride * h;
    const uint32_t blocks = (rawLen + 65534u) / 65535u;
    const uint32_t idatLen = 6u + rawLen + blocks * 5u;
    out = Array<uint8_t>(alloc);
    if (!out.Reserve(64u + idatLen)) {
        return false;
    }
    static constexpr uint8_t kSig[8] = {0x89u, 0x50u, 0x4Eu, 0x47u, 0x0Du, 0x0Au, 0x1Au, 0x0Au};
    for (uint32_t i = 0u; i < 8u; ++i) {
        if (!out.TryPushBack(kSig[i])) return false;
    }
    auto beginChunk = [&](uint32_t len, const char tag[4]) -> bool {
        return PushBE32(out, len) && out.TryPushBack(static_cast<uint8_t>(tag[0])) &&
               out.TryPushBack(static_cast<uint8_t>(tag[1])) && out.TryPushBack(static_cast<uint8_t>(tag[2])) &&
               out.TryPushBack(static_cast<uint8_t>(tag[3]));
    };
    auto endChunk = [&](uint32_t len) -> bool {
        return PushBE32(out, GlTestCrc32(out.Data() + out.Size() - len - 4u, static_cast<size_t>(len) + 4u));
    };
    if (!beginChunk(13u, "IHDR") || !PushBE32(out, w) || !PushBE32(out, h) || !out.TryPushBack(8u) ||
        !out.TryPushBack(6u) || !out.TryPushBack(0u) || !out.TryPushBack(0u) || !out.TryPushBack(0u) ||
        !endChunk(13u)) {
        return false;
    }
    if (!beginChunk(idatLen, "IDAT") || !out.TryPushBack(0x78u) || !out.TryPushBack(0x01u)) {
        return false;
    }
    uint32_t s1 = 1u;
    uint32_t s2 = 0u;
    uint32_t at = 0u;
    const uint8_t px[4] = {r, g, b, a};
    while (at < rawLen) {
        const uint32_t n = (rawLen - at < 65535u) ? (rawLen - at) : 65535u;
        const uint16_t n16 = static_cast<uint16_t>(n);
        const uint16_t nn16 = static_cast<uint16_t>(~n16);
        if (!out.TryPushBack((at + n == rawLen) ? 1u : 0u) || !out.TryPushBack(static_cast<uint8_t>(n16 & 0xFFu)) ||
            !out.TryPushBack(static_cast<uint8_t>(n16 >> 8u)) || !out.TryPushBack(static_cast<uint8_t>(nn16 & 0xFFu)) ||
            !out.TryPushBack(static_cast<uint8_t>(nn16 >> 8u))) {
            return false;
        }
        for (uint32_t j = 0u; j < n; ++j, ++at) {
            const uint32_t col = at % stride;
            const uint8_t v = (col == 0u) ? 0u : px[(col - 1u) & 3u];
            if (!out.TryPushBack(v)) return false;
            s1 = (s1 + v) % 65521u;
            s2 = (s2 + s1) % 65521u;
        }
    }
    return PushBE32(out, (s2 << 16u) | s1) && endChunk(idatLen) && beginChunk(0u, "IEND") && endChunk(0u);
}

class WebGL2ReadbackProvider final : public IReadbackProvider {
public:
    explicit WebGL2ReadbackProvider(WebGL2Device& dev) noexcept : m_dev(dev) {}
    Result<void> ReadTextureRGBA8(TextureHandle texture, uint32_t, uint32_t, Span<uint8_t> outRgba) noexcept override {
        return m_dev.ReadTextureRGBA8TopLeft(texture, 0u, outRgba);
    }

private:
    WebGL2Device& m_dev;
};

size_t CountDiffPixels(const uint8_t* a, const uint8_t* b) noexcept {
    size_t diff = 0u;
    for (size_t i = 0u; i < kFrameBytes; i += 4u) {
        if (a[i] != b[i] || a[i + 1u] != b[i + 1u] || a[i + 2u] != b[i + 2u] || a[i + 3u] != b[i + 3u]) {
            ++diff;
        }
    }
    return diff;
}

struct WebGL2VerifySession {
    HeapAllocator heap;
    AllocatorContext alloc{};
    Unique<WebGL2Device> dev;
    Unique<WebGL2ReadbackProvider> rbProvider;
    Unique<Runtime2DApp> app;
    bool ok = false;
    bool done = false;
    uint32_t phase = 0u;
    uint32_t frameIdx = 0u;
    uint32_t waitPolls = 0u;
    uint32_t glErr = 0u;
    uint32_t normalWaitIdle = 999u;
    uint32_t draws = 0u;
    uint64_t glyphs = 0u;
    size_t diffZhEn = 0u;
    size_t diffPngAB = 0u;
    size_t diffAfterUploadFailure = kFrameBytes;
    uint64_t versionA = 0u;
    uint64_t versionC = 0u;
    size_t diffPngBad = 999u;
    size_t diffRecover = 999999u;
    uint64_t planHits = 0u;
    uint64_t bgHits = 0u;
    uint64_t pipeHits = 0u;
    uint32_t workers = 99u;
    uint64_t jobs = 0u;
    int32_t score = 0;
    int32_t scoreBeforeRebind = 0;
    uint64_t tickBeforeRebind = 0u;
    uint64_t observationBeforeReset = 0u;
    uint32_t asyncCallbacks = 0u;
    char failTag[128]{};

    WebGL2VerifySession() noexcept : alloc(heap.Context()) {}
};

WebGL2VerifySession* gSession = nullptr;

void SetFailTag(WebGL2VerifySession& s, const char* tag, ErrorCode code = ErrorCode::Ok) noexcept {
    s.ok = false;
    s.done = true;
    if (s.failTag[0] == '\0') {
        snprintf(s.failTag, sizeof(s.failTag), "%s(code=%u)", tag, static_cast<unsigned>(code));
    }
}

bool PollUntilDeviceCanAdvance(WebGL2VerifySession& s) noexcept {
    if (!s.dev) {
        return true;
    }
    s.dev->Poll();
    const uint64_t lastSub = s.dev->LastSubmittedToken().value;
    const uint64_t completed = s.dev->CompletedSubmissionValue();
    // Allow at most 2 in-flight submissions before yielding to Chrome's event loop so
    // WebGL2 glFenceSync (spec §3.7.14) can transition to GL_SIGNALED with 0 WaitIdle().
    if (lastSub > completed + 1u) {
        ++s.waitPolls;
        if (s.waitPolls > 240u) {
            SetFailTag(s, "fence_timeout", ErrorCode::InternalError);
            return false;
        }
        return false;
    }
    s.waitPolls = 0u;
    return true;
}

// C22-05 requires a hardware capture source. Run these checks on the rendered
// WebGL2 session and retain the negative software-source checks in the Node suite.
bool CheckObservationFaults(WebGL2VerifySession& s) noexcept {
    Runtime2DApp& app = *s.app;
    const auto tick = app.Snapshot().simTick;
    const auto commits = app.CommittedStepCount();
    const auto hash = app.ComputeWorldStateHash();
    const auto unchanged = [&]() noexcept {
        return app.Snapshot().simTick == tick && app.CommittedStepCount() == commits &&
               app.ComputeWorldStateHash() == hash;
    };
    app.SetDevObservationFaultForTest(DevObservationFaultMode::FailSubmit);
    if (app.BeginDevGpuObservation(kW).IsOk() || !unchanged()) {
        SetFailTag(s, "dev_obs_fail_submit");
        return false;
    }
    const auto poll = app.BeginDevGpuObservation(kW);
    app.SetDevObservationFaultForTest(DevObservationFaultMode::FailReadbackOnPoll);
    if (poll.IsErr() || app.CompleteDevGpuObservation(poll.Value()).IsOk() || !unchanged()) {
        SetFailTag(s, "dev_obs_fail_poll");
        return false;
    }
    const auto stale = app.BeginDevGpuObservation(kW);
    app.SetDevObservationFaultForTest(DevObservationFaultMode::StaleFrameIdOnPoll);
    if (stale.IsErr() || app.CompleteDevGpuObservation(stale.Value()).Code() != ErrorCode::VersionMismatch ||
        !unchanged()) {
        SetFailTag(s, "dev_obs_stale_frame");
        return false;
    }
    // A rejected ticket must not drain another request's valid pending readback.
    const auto genuine = app.BeginDevGpuObservation(kW);
    if (genuine.IsErr()) {
        SetFailTag(s, "dev_obs_ticket_submit", genuine.Code());
        return false;
    }
    auto wrongFrame = genuine.Value();
    auto wrongDevice = genuine.Value();
    ++wrongFrame.submittedFrameId;
    ++wrongDevice.deviceEpoch;
    if (app.CompleteDevGpuObservation(wrongFrame).Code() != ErrorCode::StaleLease ||
        app.CompleteDevGpuObservation(wrongDevice).Code() != ErrorCode::StaleLease ||
        app.CompleteDevGpuObservation(genuine.Value()).IsErr() || !unchanged()) {
        SetFailTag(s, "dev_obs_ticket_consumed");
        return false;
    }
    // A second read of this presentation needs a new task, never a new frame number.
    const auto repeated = app.BeginDevGpuObservation(kW);
    if (repeated.IsErr() || repeated.Value().requestId == genuine.Value().requestId ||
        repeated.Value().submittedFrameId != genuine.Value().submittedFrameId ||
        repeated.Value().submittedFrameId != app.PresentFrameId() ||
        app.CompleteDevGpuObservation(genuine.Value()).IsOk()) {
        SetFailTag(s, "dev_obs_repeat_ticket");
        return false;
    }
    const auto copied = app.CompleteDevGpuObservation(repeated.Value());
    if (copied.IsErr() || copied.Value().frameId != app.PresentFrameId() || !unchanged()) {
        SetFailTag(s, "dev_obs_repeat_present");
        return false;
    }
    // Reopening the adapter twice on the same presentation cannot revive the first ticket.
    if (app.EnableDevObservation(UINT64_C(0xC2205612)).IsErr()) {
        SetFailTag(s, "dev_obs_reopen_first");
        return false;
    }
    const auto closed = app.BeginDevGpuObservation(kW);
    app.DisableDevObservation();
    if (closed.IsErr() || app.CompleteDevGpuObservation(closed.Value()).IsOk() ||
        app.EnableDevObservation(UINT64_C(0xC2205612)).IsErr()) {
        SetFailTag(s, "dev_obs_closed_ticket");
        return false;
    }
    const auto reopened = app.BeginDevGpuObservation(kW);
    if (reopened.IsErr() || reopened.Value().submittedFrameId != closed.Value().submittedFrameId ||
        reopened.Value().requestId == closed.Value().requestId ||
        app.CompleteDevGpuObservation(closed.Value()).Code() != ErrorCode::StaleLease) {
        SetFailTag(s, "dev_obs_reopen_alias");
        return false;
    }
    auto wrongOwner = reopened.Value();
    auto wrongWorld = reopened.Value();
    auto wrongEpoch = reopened.Value();
    ++wrongOwner.sessionId;
    ++wrongWorld.worldKey;
    ++wrongEpoch.worldEpoch;
    if (app.CompleteDevGpuObservation(wrongOwner).Code() != ErrorCode::StaleLease ||
        app.CompleteDevGpuObservation(wrongWorld).Code() != ErrorCode::StaleLease ||
        app.CompleteDevGpuObservation(wrongEpoch).Code() != ErrorCode::StaleLease) {
        SetFailTag(s, "dev_obs_reopen_wrong_identity");
        return false;
    }
    const auto matching = app.CompleteDevGpuObservation(reopened.Value());
    if (matching.IsErr() || matching.Value().taskId != reopened.Value().requestId ||
        matching.Value().sessionId != reopened.Value().sessionId ||
        matching.Value().worldKey != reopened.Value().worldKey ||
        matching.Value().worldEpoch != reopened.Value().worldEpoch ||
        matching.Value().frameId != reopened.Value().submittedFrameId || !unchanged()) {
        SetFailTag(s, "dev_obs_reopen_consumed");
        return false;
    }
    const auto prior = app.BeginDevGpuObservation(kW);
    if (prior.IsErr() || app.Restart().IsErr() || app.RenderFrame().IsErr() ||
        app.CompleteDevGpuObservation(prior.Value()).Code() != ErrorCode::StaleLease) {
        SetFailTag(s, "dev_obs_cross_reset");
        return false;
    }
    return true;
}

} // namespace

extern "C" {

#ifdef __EMSCRIPTEN__
EMSCRIPTEN_KEEPALIVE
#endif
int32_t nova_r2d_webgl2_begin() {
    gReport[0] = '\0';
    delete gSession;
    gSession = new WebGL2VerifySession();
    WebGL2VerifySession& s = *gSession;

    WebGL2DeviceDesc wdesc{};
    wdesc.canvasSelector = StringView("#nova-r2d-canvas");
    wdesc.width = kW;
    wdesc.height = kH;
    wdesc.uploadRingBytes = 4u * 1024u * 1024u;
    String diag(s.alloc);
    Result<Unique<WebGL2Device>> devRes = WebGL2Device::Create(s.alloc, wdesc, &diag);
    if (devRes.IsErr()) {
        snprintf(gReport, sizeof(gReport), "FAIL:WebGL2Device::Create:%.*s",
                 static_cast<int>(diag.View().Size()), diag.View().Data());
        s.done = true;
        return 0;
    }
    s.dev = static_cast<Unique<WebGL2Device>&&>(devRes.Value());
    s.rbProvider = MakeUnique<WebGL2ReadbackProvider>(s.alloc, *s.dev);
    s.app = MakeUnique<Runtime2DApp>(s.alloc);
    if (!s.rbProvider || !s.app) {
        SetFailTag(s, "alloc_session", ErrorCode::OutOfMemory);
        return 0;
    }

    Runtime2DConfig cfg{};
    cfg.allocator = s.alloc;
    cfg.device = s.dev.Get();
    cfg.readbackProvider = s.rbProvider.Get();
    cfg.gameId = StringView("webgl2_gpu_probe");
    test::UseArena(cfg);
    cfg.initialLocale = StringView("zh-Hans");
    cfg.width = kW;
    cfg.height = kH;
    cfg.dpr = 1.0f;
    cfg.enableUi = true;
    cfg.headless = false;
    cfg.buildId = StringView("webgl2-c22-03-probe");
    cfg.sessionId = UINT64_C(0x1002003004005006);
    cfg.requireExplicitSessionIdentity = true;

    const Result<void> initRes = s.app->Initialize(cfg);
    if (initRes.IsErr()) {
        SetFailTag(s, "initialize", initRes.Code());
        return 0;
    }
    s.ok = true;
    s.phase = 0u;
    s.frameIdx = 0u;
    return 1;
}

#ifdef __EMSCRIPTEN__
EMSCRIPTEN_KEEPALIVE
#endif
int32_t nova_r2d_webgl2_step() {
    if (gSession == nullptr || gSession->done) {
        return 0;
    }
    WebGL2VerifySession& s = *gSession;
    if (!PollUntilDeviceCanAdvance(s)) {
        return s.done ? 0 : 1;
    }

    if (s.phase == 0u) {
        const Result<void> adv = s.app->AdvanceFrame(1.0 / 60.0);
        if (adv.IsErr()) {
            SetFailTag(s, "advance_8frames", adv.Code());
            return 0;
        }
        ++s.frameIdx;
        if (s.frameIdx >= 8u) {
            const RuntimeSnapshot snap = s.app->Snapshot();
            s.normalWaitIdle = snap.lastRenderStats.waitIdleCalls;
            s.draws = snap.lastRenderStats.drawCalls;
            s.glyphs = snap.uiGlyphsRasterized;
            s.workers = snap.workerThreadCount;
            s.jobs = snap.jobsDispatched;
            const UiRenderCostStats uiCost = s.app->LastUiRenderCostStats();
            const ExtractedFrameSnapshotInfo extSnap = s.app->LastExtractedSnapshot();
            const RenderGraphTelemetry rgTel = s.app->LastRenderGraphTelemetry();
            const ShaderWarmupStats warmStats = s.app->LastShaderWarmupStats();
            s.planHits = rgTel.planCacheHits;
            s.bgHits = rgTel.bindGroupCacheHits;
            s.pipeHits = warmStats.pipelineIndexHits;
            const bool frameOk = snap.simTick == 8u && s.normalWaitIdle == 0u && s.draws >= 2u && s.workers == 0u &&
                                 s.jobs >= 8u && snap.lastRenderStats.jobCulledSprites >= 1u &&
                                 snap.lastRenderStats.visibilityHash != 0u && snap.memory.globalActiveBytes > 0u &&
                                 uiCost.uiScratchCopyBytes == 0u && uiCost.uiScratchCopyDraws == 0u &&
                                 uiCost.uiBatchNotifications > 0u &&
                                 s.app->ActiveSessionId() == UINT64_C(0x1002003004005006) &&
                                 s.app->ActiveBuildId() == StringView("webgl2-c22-03-probe") &&
                                 extSnap.valid && extSnap.worldKey == s.app->ActiveWorldKey() &&
                                 extSnap.simTick == 8u && extSnap.surfaceVersion == s.app->SurfaceVersion() &&
                                 extSnap.deviceGeneration == s.app->ActiveDeviceGeneration() &&
                                 extSnap.fixedVisibility.tag == VisibilityPassTag::FixedStepGameplay &&
                                 extSnap.visualVisibility.tag == VisibilityPassTag::VisualInterpolated &&
                                 rgTel.enabledPassCount == 2u && rgTel.planCacheHits > 0u &&
                                 rgTel.bindGroupCacheHits > 0u && warmStats.builtinPipelinesCreated == 4u &&
                                 warmStats.pipelineIndexHits > 0u;
            if (!frameOk) {
                SetFailTag(s, rgTel.planCacheHits == 0u ? "initial_plan_miss" : "initial_8frame_metrics");
                return 0;
            }
            s.phase = 1u;
        }
        return 1;
    }

    if (s.phase == 1u) {
        // P1-01 Atomic Resize recovery on real WebGL2 GPU + zh-Hans readback
        const uint32_t maxDim = s.dev->GetCaps().limits.maxTextureDimension2D;
        const uint32_t badWidth = (maxDim > 0u ? maxDim : 16384u) + 1u;
        const TextureHandle origColor = s.app->ColorTexture();
        if (s.app->Resize(badWidth, kH).IsOk() || s.app->ColorTexture() != origColor) {
            SetFailTag(s, "resize_oversized");
            return 0;
        }
        // §2.3 Path C: Actual dimension resize must invalidate any pending old-size readback request.
        s.app->RequestReadback();
        if (s.app->Resize(kW - 16u, kH - 16u).IsErr()) {
            SetFailTag(s, "resize_shrink");
            return 0;
        }
        const Result<bool> staleRb = s.app->ConsumePendingReadback(Span<uint8_t>(gFrameZh, kFrameBytes));
        if (staleRb.IsErr() || staleRb.Value()) {
            SetFailTag(s, "resize_readback_not_invalidated");
            return 0;
        }
        const Result<void> okResize = s.app->Resize(kW, kH);
        if (okResize.IsErr()) {
            SetFailTag(s, "resize_restore", okResize.Code());
            return 0;
        }
        const Result<void> ren = s.app->RenderFrame();
        if (ren.IsErr()) {
            SetFailTag(s, "render_after_resize", ren.Code());
            return 0;
        }
        s.app->RequestReadback();
        const Result<bool> rb0 = s.app->ConsumePendingReadback(Span<uint8_t>(gFrameZh, kFrameBytes));
        if (rb0.IsErr() || !rb0.Value()) {
            SetFailTag(s, "readback_zh", rb0.IsErr() ? rb0.Code() : ErrorCode::InvalidState);
            return 0;
        }
        s.phase = 2u;
        s.frameIdx = 0u;
        return 1;
    }

    if (s.phase == 2u) {
        if (s.frameIdx == 0u) {
            const Result<void> locRes = s.app->SetLocale(StringView("en-US"));
            const Result<void> k1 = s.app->FeedKey(KeyD, true, false, 20000u);
            const Result<void> k2 = s.app->FeedKey(KeyJ, true, false, 20100u);
            if (locRes.IsErr() || k1.IsErr() || k2.IsErr()) {
                SetFailTag(s, "locale_or_key");
                return 0;
            }
        }
        const Result<void> adv = s.app->AdvanceFrame(1.0 / 60.0);
        if (adv.IsErr()) {
            SetFailTag(s, "advance_en", adv.Code());
            return 0;
        }
        ++s.frameIdx;
        if (s.frameIdx >= 2u) {
            s.app->RequestReadback();
            const Result<bool> rb1 = s.app->ConsumePendingReadback(Span<uint8_t>(gFrameEn, kFrameBytes));
            if (rb1.IsErr() || !rb1.Value()) {
                SetFailTag(s, "readback_en", rb1.IsErr() ? rb1.Code() : ErrorCode::InvalidState);
                return 0;
            }
            s.diffZhEn = CountDiffPixels(gFrameZh, gFrameEn);
            s.score = s.app->Snapshot().score;
            if (s.diffZhEn < 100u || s.score < 10) {
                SetFailTag(s, "diff_zh_en");
                return 0;
            }
            s.phase = 3u;
        }
        return 1;
    }

    if (s.phase == 3u) {
        // A -> B (CPU published, GPU upload rejected) -> C, then corrupt fallback.
        // B is a valid PNG within the decoder and asset limits. Its decoded pixels
        // exceed this device's 4 MiB staging ring by precisely one row.
        Array<uint8_t> pngA(s.alloc);
        Array<uint8_t> pngB(s.alloc);
        Array<uint8_t> pngC(s.alloc);
        if (!BuildSolidPng(s.alloc, 64u, 64u, 255u, 16u, 240u, 255u, pngA) ||
            !BuildSolidPng(s.alloc, 1024u, 1025u, 240u, 16u, 16u, 255u, pngB) ||
            !BuildSolidPng(s.alloc, 64u, 64u, 16u, 255u, 240u, 255u, pngC)) {
            SetFailTag(s, "build_png");
            return 0;
        }
        if (s.app->LoadExternalSpriteTextureFromPngBytes(pngA.AsSpan()).IsErr() || s.app->RenderFrame().IsErr()) {
            SetFailTag(s, "png_a");
            return 0;
        }
        s.app->RequestReadback();
        const Result<bool> rbA = s.app->ConsumePendingReadback(Span<uint8_t>(gFramePngA, kFrameBytes));
        if (rbA.IsErr() || !rbA.Value()) {
            SetFailTag(s, "readback_png_a");
            return 0;
        }
        const AssetTextureStateInfo a = s.app->AssetTextureState();
        s.versionA = a.publishedVersion;
        const Result<void> failed = s.app->LoadExternalSpriteTextureFromPngBytes(pngB.AsSpan());
        const AssetTextureStateInfo b = s.app->AssetTextureState();
        if (failed.Code() != ErrorCode::OutOfCapacity || failed.GetError().sourceTag != StringView("Hydration") ||
            failed.GetError().message != StringView("ring full") || a.sourceKind != SpriteAssetSourceKind::DirectPng ||
            b.sourceKind != a.sourceKind || b.publishedVersion != a.publishedVersion ||
            b.leaseSequence != a.leaseSequence || b.hydratedGpuBytes != a.hydratedGpuBytes ||
            s.app->RenderFrame().IsErr()) {
            SetFailTag(s, "png_b_upload_failure", failed.Code());
            return 0;
        }
        s.app->RequestReadback();
        const Result<bool> rbAfterB = s.app->ConsumePendingReadback(Span<uint8_t>(gFramePngBad, kFrameBytes));
        s.diffAfterUploadFailure = CountDiffPixels(gFramePngA, gFramePngBad);
        if (rbAfterB.IsErr() || !rbAfterB.Value() || s.diffAfterUploadFailure != 0u) {
            SetFailTag(s, "png_a_changed_after_b");
            return 0;
        }
        s.app->AcquireSpriteReaderLease();
        const AssetTextureStateInfo held = s.app->AssetTextureState();
        const Result<void> loaded = s.app->LoadExternalSpriteTextureFromPngBytes(pngC.AsSpan());
        const AssetTextureStateInfo c = s.app->AssetTextureState();
        s.app->ReleaseSpriteReaderLease();
        const AssetTextureStateInfo released = s.app->AssetTextureState();
        s.versionC = c.publishedVersion;
        if (loaded.IsErr()) {
            SetFailTag(s, "png_c_after_gpu_failure", loaded.Code());
            return 0;
        }
        if (c.publishedVersion != a.publishedVersion + 2u || c.leaseSequence != a.leaseSequence + 2u ||
            c.activeReaderCount != 1u || c.pendingRetiredTextures != held.pendingRetiredTextures + 1u ||
            c.reclaimedRetiredTextures != held.reclaimedRetiredTextures || released.activeReaderCount != 0u ||
            released.pendingRetiredTextures != 0u ||
            released.reclaimedRetiredTextures != c.reclaimedRetiredTextures + c.pendingRetiredTextures) {
            SetFailTag(s, "png_c_version_or_retirement");
            return 0;
        }
        if (s.app->RenderFrame().IsErr()) {
            SetFailTag(s, "render_png_c");
            return 0;
        }
        s.app->RequestReadback();
        const Result<bool> rbC = s.app->ConsumePendingReadback(Span<uint8_t>(gFramePngC, kFrameBytes));
        if (rbC.IsErr() || !rbC.Value()) {
            SetFailTag(s, "readback_png_c");
            return 0;
        }
        const uint8_t junk[] = {'B', 'A', 'D', '_', 'P', 'N', 'G'};
        if (s.app->LoadExternalSpriteTextureFromPngBytes(Span<const uint8_t>(junk, sizeof(junk))).IsOk() ||
            s.app->RenderFrame().IsErr()) {
            SetFailTag(s, "png_bad");
            return 0;
        }
        s.app->RequestReadback();
        const Result<bool> rbBad = s.app->ConsumePendingReadback(Span<uint8_t>(gFramePngBad, kFrameBytes));
        if (rbBad.IsErr() || !rbBad.Value()) {
            SetFailTag(s, "readback_png_bad");
            return 0;
        }
        // Preserve the existing diffPngAB metric for the two *successful* PNGs.
        s.diffPngAB = CountDiffPixels(gFramePngA, gFramePngC);
        s.diffPngBad = CountDiffPixels(gFramePngC, gFramePngBad);
        size_t switched = 0u;
        constexpr uint8_t kColorA[] = {255u, 16u, 240u, 255u};
        constexpr uint8_t kColorC[] = {16u, 255u, 240u, 255u};
        for (size_t i = 0u; i < kFrameBytes; i += 4u) {
            if (memcmp(gFramePngA + i, kColorA, 4u) == 0 && memcmp(gFramePngC + i, kColorC, 4u) == 0) {
                ++switched;
            }
        }
        if (s.diffPngAB < 100u || s.diffPngBad != 0u || switched < 100u) {
            SetFailTag(s, "diff_png");
            return 0;
        }
        s.phase = 4u;
        return 1;
    }

    if (s.phase == 4u) {
        // WorldSnapshot v2 & OnDeviceLost() / RebindDevice() recovery check on WebGL2
        const WorldSnapshotData ws = s.app->ExportWorldSnapshot();
        s.scoreBeforeRebind = s.app->Snapshot().score;
        s.tickBeforeRebind = s.app->Snapshot().simTick;
        if (ws.schemaVersion != kWorldSnapshotSchemaVersion || s.app->IsDeviceLost()) {
            SetFailTag(s, "pre_rebind");
            return 0;
        }
        if (s.app->EnableDevObservation(UINT64_C(0xC2205612)).IsErr()) {
            SetFailTag(s, "dev_obs_enable");
            return 0;
        }
        const auto beforeLoss = s.app->BeginDevGpuObservation(kW);
        if (beforeLoss.IsErr()) {
            SetFailTag(s, "dev_obs_before_loss", beforeLoss.Code());
            return 0;
        }
        s.app->OnDeviceLost();
        if (s.app->CompleteDevGpuObservation(beforeLoss.Value()).Code() != ErrorCode::DeviceLost) {
            SetFailTag(s, "dev_obs_lost");
            return 0;
        }
        if (!s.app->IsDeviceLost() || s.app->RenderFrame().Code() != ErrorCode::DeviceLost ||
            s.app->LastVfxRenderStats().outputState != VfxOutputState::DeviceLost) {
            SetFailTag(s, "device_lost");
            return 0;
        }
        // C22-04 counterexample: failed RebindDevice keeps safe retryable DeviceLost state with 0 duplicate sim ticks.
        s.app->SetVfxRebuildFaultForTest(true);
        const Result<void> badReb = s.app->RebindDevice(s.dev.Get(), s.rbProvider.Get());
        if (badReb.IsOk() || !s.app->IsDeviceLost() || s.app->Snapshot().simTick != s.tickBeforeRebind ||
            s.app->Snapshot().score != s.scoreBeforeRebind) {
            SetFailTag(s, "rebind_fail_counterexample");
            return 0;
        }
        const Result<void> reb = s.app->RebindDevice(s.dev.Get(), s.rbProvider.Get());
        if (reb.IsErr() || s.app->IsDeviceLost() ||
            s.app->LastVfxRenderStats().outputState != VfxOutputState::Ready) {
            SetFailTag(s, "rebind_device", reb.Code());
            return 0;
        }
        const Result<void> ren = s.app->RenderFrame();
        if (ren.IsErr()) {
            SetFailTag(s, "render_after_rebind", ren.Code());
            return 0;
        }
        // Read back first recovered WebGL2 frame and verify visible pixels match pre-loss frame with 0 duplicate ticks!
        s.app->RequestReadback();
        const Result<bool> rbRec = s.app->ConsumePendingReadback(Span<uint8_t>(gFrameRecovered, kFrameBytes));
        if (rbRec.IsErr() || !rbRec.Value()) {
            SetFailTag(s, "readback_recovered");
            return 0;
        }
        s.diffRecover = CountDiffPixels(gFramePngC, gFrameRecovered);
        if (s.diffRecover != 0u || s.app->Snapshot().simTick != s.tickBeforeRebind) {
            SetFailTag(s, "recovered_pixel_mismatch");
            return 0;
        }
        s.phase = 5u;
        s.frameIdx = 0u;
        return 1;
    }

    if (s.phase == 5u) {
        // C05-01: first realtime AdvanceFrame after DeviceLost recovery resets clock baseline (0 steps),
        // second AdvanceFrame steps cleanly to tickBeforeRebind + 1.
        const Result<void> adv = s.app->AdvanceFrame(1.0 / 60.0);
        if (adv.IsErr()) {
            SetFailTag(s, "advance_after_rebind", adv.Code());
            return 0;
        }
        ++s.frameIdx;
        if (s.frameIdx < 2u) {
            if (s.app->Snapshot().simTick != s.tickBeforeRebind) {
                SetFailTag(s, "post_rebind_baseline");
                return 0;
            }
            return 1;
        }
        const RuntimeSnapshot afterRebind = s.app->Snapshot();
        if (afterRebind.score != s.scoreBeforeRebind || afterRebind.simTick != s.tickBeforeRebind + 1u ||
            !afterRebind.externalSpriteLoaded) {
            SetFailTag(s, "post_rebind_state");
            return 0;
        }
        // C22-05: Hardware WebGL2 C24-01 AI Probe observation + idempotent Shutdown + same-process re-Initialize!
        const uint64_t tickBeforeProbe = afterRebind.simTick;
        const auto commits = s.app->CommittedStepCount();
        const auto hash = s.app->ComputeWorldStateHash();
        Result<DevObservationTicket> obsTk = s.app->BeginDevGpuObservation(kW);
        if (obsTk.IsErr() || !obsTk.Value().IsValid()) {
            SetFailTag(s, "dev_obs_begin", obsTk.Code());
            return 0;
        }
        Result<DevObservationFrameSummary> obsFr = s.app->CompleteDevGpuObservation(obsTk.Value());
        if (obsFr.IsOk() && obsFr.Value().frozenElementCount < 2u) {
            SetFailTag(s, "dev_obs_missing_elements");
            return 0;
        }
        if (obsFr.IsErr() || !obsFr.Value().valid || !obsFr.Value().gpuReadback || obsFr.Value().pngBytes == 0u ||
            obsTk.Value().submittedFrameId != s.app->PresentFrameId() ||
            obsFr.Value().frameId != s.app->PresentFrameId() ||
            s.app->Snapshot().simTick != tickBeforeProbe ||
            obsFr.Value().stateHash == 0u || obsFr.Value().runtimeWorldStateHash != hash ||
            obsFr.Value().worldKey != s.app->ActiveWorldKey() ||
            obsFr.Value().deviceEpoch != s.app->ActiveDeviceGeneration() ||
            obsFr.Value().sessionId != UINT64_C(0x1002003004005006) ||
            StringView(obsFr.Value().buildId) != StringView("webgl2-c22-03-probe") ||
            s.app->CommittedStepCount() != commits || s.app->ComputeWorldStateHash() != hash) {
            SetFailTag(s, "dev_obs_complete", obsFr.IsErr() ? obsFr.Code() : ErrorCode::InvalidState);
            return 0;
        }
        s.observationBeforeReset = obsFr.Value().frameId;
        if (!CheckObservationFaults(s)) {
            return 0;
        }
        s.phase = 6u;
        return 1;
    }
    if (s.phase == 6u) {
        const auto afterReset = s.app->BeginDevGpuObservation(kW);
        if (afterReset.IsErr()) {
            SetFailTag(s, "dev_obs_after_reset", afterReset.Code());
            return 0;
        }
        const auto frame = s.app->CompleteDevGpuObservation(afterReset.Value());
        if (frame.IsErr() || frame.Value().frameId <= s.observationBeforeReset) {
            SetFailTag(s, "dev_obs_reset_frame_id");
            return 0;
        }

        // In-flight observation, readback, async request and world ticket at shutdown.
        const auto pending = s.app->BeginDevGpuObservation(kW);
        const auto job = s.app->BeginWorldJobTicket();
        const auto read = s.app->SubmitAsyncRead("res://assets/inflight_s1.bin", 64u, &s.asyncCallbacks,
            [](void* raw, RuntimeAsyncReadTicket, ErrorCode, Span<const uint8_t>) noexcept {
                ++*static_cast<uint32_t*>(raw);
            });
        if (pending.IsErr() || job.IsErr() || read.IsErr()) {
            SetFailTag(s, "dev_obs_inflight");
            return 0;
        }
        s.app->RequestReadback();
        s.app->Shutdown();
        s.app->Shutdown();

        Runtime2DConfig reCfg{};
        reCfg.allocator = s.alloc;
        reCfg.device = s.dev.Get();
        reCfg.readbackProvider = s.rbProvider.Get();
        reCfg.gameId = StringView("webgl2_gpu_probe");
        test::UseArena(reCfg);
        reCfg.initialLocale = StringView("zh-Hans");
        reCfg.width = kW;
        reCfg.height = kH;
        reCfg.dpr = 1.0f;
        reCfg.enableUi = true;
        reCfg.headless = false;
        reCfg.buildId = StringView("webgl2-c22-05-reinit");
        reCfg.sessionId = UINT64_C(0x1002003004005007);
        reCfg.requireExplicitSessionIdentity = true;
        const Result<void> reInit = s.app->Initialize(reCfg);
        if (reInit.IsErr() || s.app->ActiveSessionId() != reCfg.sessionId || s.app->Snapshot().simTick != 0u) {
            SetFailTag(s, "reinit_after_shutdown", reInit.Code());
            return 0;
        }
        const uint8_t stale[] = {1u, 2u, 3u, 4u};
        if (s.app->CompleteDevGpuObservation(pending.Value()).IsOk() ||
            s.app->CompleteWorldJobTicket(job.Value()).IsOk() ||
            s.app->CompleteAsyncReadProducerForTest(read.Value(), ErrorCode::Ok, {stale, sizeof(stale)}) ||
            s.asyncCallbacks != 0u) {
            SetFailTag(s, "dev_obs_cross_session");
            return 0;
        }
        if (s.app->StepFixedTicks(1u).IsErr() || s.app->RenderFrame().IsErr()) {
            SetFailTag(s, "step_render_after_reinit");
            return 0;
        }
        // default_hud.rcss uses 16px text in backing pixels. At the same physical
        // size, a new 2.75 DPR session must render the same glyphs, not 44px.
        // Resize alone would retain the rasterizer built during initialization.
        if (s.app->Snapshot().uiGlyphsRasterized == 0u ||
            s.app->ReadbackRGBA8({gFrameZh, kFrameBytes}).IsErr()) {
            SetFailTag(s, "px_glyph_reference");
            return 0;
        }
        // Reading the earlier image after another simulation step must preserve its original identity.
        const auto tick = s.app->Snapshot().simTick;
        const auto hash = s.app->ComputeWorldStateHash();
        if (s.app->EnableDevObservation(UINT64_C(0xC2205613)).IsErr()) {
            SetFailTag(s, "dev_obs_delayed_enable");
            return 0;
        }
        const uint64_t frozenFrame = s.app->PresentFrameId();
        const auto delayed = s.app->BeginDevGpuObservation(kW);
        if (delayed.IsErr() || s.app->StepFixedTicks(1u).IsErr() || s.app->Snapshot().simTick == tick) {
            SetFailTag(s, "dev_obs_delayed_step");
            return 0;
        }
        const auto frozen = s.app->CompleteDevGpuObservation(delayed.Value());
        if (frozen.IsErr() || frozen.Value().frameId != frozenFrame ||
            delayed.Value().submittedFrameId != frozenFrame ||
            frozen.Value().simTick != tick || frozen.Value().stateHash != hash ||
            frozen.Value().runtimeWorldStateHash != hash) {
            SetFailTag(s, "dev_obs_frozen_identity");
            return 0;
        }
        // A successful explicit step can itself present. Fail extraction on
        // the next step so the new simulation really has no matching image.
        const uint64_t renderedStep = s.app->Snapshot().simTick;
        const uint64_t renderedFrame = s.app->PresentFrameId();
        if (renderedFrame <= frozenFrame) {
            SetFailTag(s, "dev_obs_delayed_present");
            return 0;
        }
        s.app->SetExtractFaultForTest(true);
        if (s.app->StepFixedTicks(1u).IsOk() || s.app->Snapshot().simTick != renderedStep + 1u ||
            s.app->PresentFrameId() != renderedFrame ||
            s.app->BeginDevGpuObservation(kW).Code() != ErrorCode::StaleLease) {
            SetFailTag(s, "dev_obs_unpresented_step");
            return 0;
        }
        s.app->ClearLastError();
        s.app->SetPaused(true);
        if (!s.app->IsPaused() || s.app->RenderFrame().IsErr()) {
            SetFailTag(s, "dev_obs_paused_redraw");
            return 0;
        }
        const auto paused = s.app->BeginDevGpuObservation(kW);
        if (paused.IsErr() || paused.Value().submittedFrameId != s.app->PresentFrameId() ||
            s.app->CompleteDevGpuObservation(paused.Value()).IsErr()) {
            SetFailTag(s, "dev_obs_paused_baseline");
            return 0;
        }
        // Only the private modal changes between these two observations.
        const auto beforeModal = s.app->Snapshot().simTick;
        const auto oldFrame = s.app->PresentFrameId();
        const auto oldLayout = s.app->LastSubmittedUiLayout();
        constexpr auto modal = "<rml><head><title>Pause</title></head>"
                               "<body><button id=\"resume\">Resume</button></body></rml>";
        if (!s.app->IsPaused() || !s.app->LastSubmissionToken().IsValid() ||
            s.app->PushUiWindow("pause_modal", modal, UiLayerMode::Modal).IsErr() ||
            s.app->Snapshot().simTick != beforeModal || s.app->PresentFrameId() != oldFrame ||
            s.app->BeginDevGpuObservation(kW).Code() != ErrorCode::StaleLease) {
            SetFailTag(s, "dev_obs_stale_modal");
            return 0;
        }
        if (s.app->RenderFrame().IsErr() || s.app->LastSubmittedUiLayout().documentVersion == oldLayout.documentVersion) {
            SetFailTag(s, "dev_obs_modal_redraw");
            return 0;
        }
        const auto current = s.app->BeginDevGpuObservation(kW);
        if (current.IsErr() || current.Value().submittedFrameId != s.app->PresentFrameId() ||
            current.Value().submittedFrameId <= oldFrame ||
            s.app->CompleteDevGpuObservation(current.Value()).IsErr() ||
            s.app->Snapshot().simTick != beforeModal) {
            SetFailTag(s, "dev_obs_modal_retry");
            return 0;
        }
        s.app->SetPaused(false);
        if (s.app->Restart().IsErr() || s.app->BeginDevGpuObservation(kW).Code() != ErrorCode::StaleLease) {
            SetFailTag(s, "dev_obs_world_changed");
            return 0;
        }
        s.app->Shutdown();
        reCfg.dpr = 2.75f;
        reCfg.sessionId = UINT64_C(0x1002003004005008);
        if (s.app->Initialize(reCfg).IsErr() || s.app->StepFixedTicks(1u).IsErr() ||
            s.app->RenderFrame().IsErr() || s.app->Snapshot().uiGlyphsRasterized == 0u ||
            s.app->ReadbackRGBA8({gFrameRecovered, kFrameBytes}).IsErr()) {
            SetFailTag(s, "px_glyph_high_dpr");
            return 0;
        }
        if (CountDiffPixels(gFrameZh, gFrameRecovered) != 0u) {
            SetFailTag(s, "px_glyph_dpr_mismatch");
            return 0;
        }
        s.app->Shutdown();
        const auto hierarchy = CheckHierarchyPixels(s.alloc, *s.dev, *s.rbProvider, {gFrameZh, kFrameBytes});
        if (hierarchy.IsErr()) {
            const Error& e = hierarchy.GetError();
            char reason[96]{};
            snprintf(reason, sizeof(reason), "hierarchy_pixels_%u_%.*s", e.position,
                     static_cast<int>(e.message.Size()), e.message.Data());
            SetFailTag(s, reason, e.code);
            return 0;
        }
        const auto projection = CheckCameraProjection(s.alloc, *s.dev, s.rbProvider.Get(), {gFrameZh, kFrameBytes});
        if (projection.IsErr()) {
            const Error& e = projection.GetError();
            char reason[96]{};
            snprintf(reason, sizeof(reason), "projection_%u_%.*s", e.position,
                     static_cast<int>(e.message.Size()), e.message.Data());
            SetFailTag(s, reason, e.code);
            return 0;
        }
        s.done = true;
        return 0;
    }

    s.done = true;
    return 0;
}

#ifdef __EMSCRIPTEN__
EMSCRIPTEN_KEEPALIVE
#endif
const char* nova_r2d_webgl2_finish() {
    if (gSession == nullptr) {
        snprintf(gReport, sizeof(gReport), "FAIL:no_session");
        return gReport;
    }
    WebGL2VerifySession& s = *gSession;
    if (gReport[0] != '\0' && !s.ok && s.failTag[0] == '\0') {
        delete gSession;
        gSession = nullptr;
        return gReport;
    }
    if (s.app) {
        s.app->Shutdown();
        s.app.Reset();
    }
    if (s.rbProvider) {
        s.rbProvider.Reset();
    }
    if (s.dev) {
        s.glErr = s.dev->PollGlError();
        s.dev.Reset();
    }
    const uint64_t leaks = s.heap.ActiveCount();
    const bool pass = s.done && s.ok && s.glErr == 0u && leaks == 0u && s.normalWaitIdle == 0u;
    if (pass) {
        snprintf(gReport, sizeof(gReport),
                 "PASS|draws=%u|normalWaitIdle=%u|glyphs=%llu|diffZhEn=%llu|diffPngAB=%llu|diffPngBad=%llu|"
                 "diffRecover=%llu|planHits=%llu|bgHits=%llu|pipeHits=%llu|"
                 "workers=%u|jobs=%llu|score=%d|glErr=%u|leaks=%llu|spriteABC=PASS|diffAfterUploadFailure=%llu|"
                 "versionA=%llu|versionC=%llu|hierarchyPixels=PASS|gpuLifecycle=PASS|pxGlyphDpr=PASS",
                 s.draws, s.normalWaitIdle, static_cast<unsigned long long>(s.glyphs),
                 static_cast<unsigned long long>(s.diffZhEn), static_cast<unsigned long long>(s.diffPngAB),
                 static_cast<unsigned long long>(s.diffPngBad), static_cast<unsigned long long>(s.diffRecover),
                 static_cast<unsigned long long>(s.planHits), static_cast<unsigned long long>(s.bgHits),
                 static_cast<unsigned long long>(s.pipeHits), s.workers, static_cast<unsigned long long>(s.jobs),
                 s.score, s.glErr, static_cast<unsigned long long>(leaks),
                 static_cast<unsigned long long>(s.diffAfterUploadFailure),
                 static_cast<unsigned long long>(s.versionA), static_cast<unsigned long long>(s.versionC));
    } else {
        snprintf(gReport, sizeof(gReport),
                 "FAIL|tag=%s|draws=%u|normalWaitIdle=%u|glyphs=%llu|diffZhEn=%llu|diffPngAB=%llu|diffPngBad=%llu|"
                 "workers=%u|jobs=%llu|score=%d|glErr=%u|leaks=%llu|diffAfterUploadFailure=%llu|"
                 "versionA=%llu|versionC=%llu",
                 s.failTag[0] != '\0' ? s.failTag : "unknown", s.draws, s.normalWaitIdle,
                 static_cast<unsigned long long>(s.glyphs), static_cast<unsigned long long>(s.diffZhEn),
                 static_cast<unsigned long long>(s.diffPngAB), static_cast<unsigned long long>(s.diffPngBad),
                 s.workers, static_cast<unsigned long long>(s.jobs), s.score, s.glErr,
                 static_cast<unsigned long long>(leaks), static_cast<unsigned long long>(s.diffAfterUploadFailure),
                 static_cast<unsigned long long>(s.versionA), static_cast<unsigned long long>(s.versionC));
    }
    delete gSession;
    gSession = nullptr;
    return gReport;
}

#ifdef __EMSCRIPTEN__
EMSCRIPTEN_KEEPALIVE
#endif
const char* nova_r2d_webgl2_run() {
    gReport[0] = '\0';
    int32_t pending = nova_r2d_webgl2_begin();
    while (pending == 1) {
        pending = nova_r2d_webgl2_step();
    }
    return nova_r2d_webgl2_finish();
}

} // extern "C"

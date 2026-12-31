#include <atomic>
#include <inttypes.h>
#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "backends/null/null_device.hpp"
#include "commands/command_encoder.hpp"
#include "core/render_pipeline.hpp"
#include "jobs.hpp"
#include "memory/allocator.hpp"
#include "nova_extension_reload.h"
#include "runtime_app.hpp"
#include "script_world_api.hpp"
#include "arena_simulation.hpp"
#include "presentation/assembly/runtime_presentation_bridge.hpp"
#include "shader/shader_digest.hpp"

#if defined(NOVA_RUNTIME2D_HAS_UI) && NOVA_RUNTIME2D_HAS_UI
#include "glyph_atlas.hpp"
#endif

#if defined(NOVA_RUNTIME2D_HAS_DASCRIPT) && (NOVA_RUNTIME2D_HAS_DASCRIPT == 1)
#include "script_host_2d.hpp"
#endif

namespace {

using namespace nova;
using namespace nova::rhi;
using namespace nova::runtime2d;

int gFailures = 0;
#if defined(NOVA_RUNTIME2D_HAS_UI) && NOVA_RUNTIME2D_HAS_UI
constexpr bool kTestUiBuilt = true;
#else
constexpr bool kTestUiBuilt = false;
#endif
#if defined(NOVA_RUNTIME2D_HAS_DASCRIPT) && (NOVA_RUNTIME2D_HAS_DASCRIPT == 1)
constexpr bool kTestDaScriptBuilt = true;
#else
constexpr bool kTestDaScriptBuilt = false;
#endif
// An input tap is delivered in both builds. Only the HUD awards its bonus.
constexpr int32_t kHudTapBonus = kTestUiBuilt ? 10 : 0;


void CheckImpl(bool cond, const char* expr, int line) noexcept {
    if (!cond) {
        printf("FAIL [line %d]: %s\n", line, expr);
        ++gFailures;
    }
}

#define R2D_CHECK(expr) CheckImpl(static_cast<bool>(expr), #expr, __LINE__)

Result<Unique<NullDevice>> MakeNullDevice(AllocatorContext alloc) noexcept {
    DeviceDesc desc{};
    desc.backend = BackendType::Null;
    desc.uploadRingBytes = 4u * 1024u * 1024u;
    return NullDevice::Create(alloc, desc);
}

// Real 8x8 RGBA8 PNG compressed with zlib level-9 DEFLATE + PNG filter type 4 (Paeth).
constexpr uint8_t kZlibPaethPng8x8[] = {
    0x89u, 0x50u, 0x4Eu, 0x47u, 0x0Du, 0x0Au, 0x1Au, 0x0Au, 0x00u, 0x00u, 0x00u, 0x0Du, 0x49u, 0x48u, 0x44u,
    0x52u, 0x00u, 0x00u, 0x00u, 0x08u, 0x00u, 0x00u, 0x00u, 0x08u, 0x08u, 0x06u, 0x00u, 0x00u, 0x00u, 0xC4u,
    0x0Fu, 0xBEu, 0x8Bu, 0x00u, 0x00u, 0x00u, 0x1Eu, 0x49u, 0x44u, 0x41u, 0x54u, 0x78u, 0xDAu, 0x63u, 0xE1u,
    0x12u, 0x61u, 0xF8u, 0x2Fu, 0xCFu, 0x20u, 0xC8u, 0x80u, 0x0Bu, 0xB3u, 0x30u, 0xC8u, 0x0Au, 0x32u, 0x30u,
    0x30u, 0xE0u, 0xC6u, 0xC3u, 0x43u, 0x01u, 0x00u, 0x8Bu, 0x8Eu, 0x07u, 0x11u, 0xBDu, 0x19u, 0x73u, 0xD4u,
    0x00u, 0x00u, 0x00u, 0x00u, 0x49u, 0x45u, 0x4Eu, 0x44u, 0xAEu, 0x42u, 0x60u, 0x82u};

uint32_t TestCrc32(const uint8_t* data, size_t len) noexcept {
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

bool BuildValidPngRGBA8(AllocatorContext alloc, uint32_t w, uint32_t h, uint8_t r, uint8_t g, uint8_t b, uint8_t a,
                        Array<uint8_t>& out) noexcept {
    const uint32_t stride = w * 4u + 1u;
    const uint32_t rawLen = stride * h;
    const uint32_t blockCount = (rawLen + 65534u) / 65535u;
    const uint32_t idatLen = 6u + rawLen + blockCount * 5u;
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
        const uint32_t crc = TestCrc32(out.Data() + out.Size() - len - 4u, static_cast<size_t>(len) + 4u);
        return PushBE32(out, crc);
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
        const uint8_t bfinal = (at + n == rawLen) ? 1u : 0u;
        const uint16_t n16 = static_cast<uint16_t>(n);
        const uint16_t nn16 = static_cast<uint16_t>(~n16);
        if (!out.TryPushBack(bfinal) || !out.TryPushBack(static_cast<uint8_t>(n16 & 0xFFu)) ||
            !out.TryPushBack(static_cast<uint8_t>(n16 >> 8u)) ||
            !out.TryPushBack(static_cast<uint8_t>(nn16 & 0xFFu)) ||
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
    if (!PushBE32(out, (s2 << 16u) | s1) || !endChunk(idatLen)) {
        return false;
    }
    return beginChunk(0u, "IEND") && endChunk(0u);
}

bool WriteBinaryFile(const char* path, Span<const uint8_t> bytes) noexcept {
#if defined(_MSC_VER)
    FILE* f = nullptr;
    if (fopen_s(&f, path, "wb") != 0) {
        return false;
    }
#else
    FILE* f = fopen(path, "wb");
#endif
    if (f == nullptr) {
        return false;
    }
    const size_t written = fwrite(bytes.Data(), 1u, bytes.Size(), f);
    fclose(f);
    return written == bytes.Size();
}

// ============================================================================
// Test 1: Unified Kernel Fixed-Step Determinism across 30 / 60 / 120 / 144 Hz
//         + Catchup Clamp + Pause / Resume Lifecycle (P0-3)
// ============================================================================
void TestKernelFixedStepDeterminism() noexcept {
    printf("[Test 1] Kernel fixed-step determinism (30/60/120/144 Hz) + catchup clamp + pause/resume...\n");
    const uint32_t rates[4] = {30u, 60u, 120u, 144u};
    uint64_t hashes[4]{};
    uint64_t ticks[4]{};
    int32_t scores[4]{};
    float actorXs[4]{};

    for (uint32_t ri = 0u; ri < 4u; ++ri) {
        HeapAllocator heap;
        AllocatorContext alloc = heap.Context();
        {
            auto devRes = MakeNullDevice(alloc);
            R2D_CHECK(devRes.IsOk());
            if (devRes.IsErr()) {
                return;
            }
            NullDevice& dev = *devRes.Value();

            Runtime2DApp app;
            Runtime2DConfig cfg{};
            cfg.allocator = alloc;
            cfg.device = &dev;
            cfg.gameId = StringView("det_hz_test");
            test::UseArena(cfg);
            cfg.initialSceneName = StringView("arena_hz");
            cfg.initialLevelId = 1u;
            cfg.initialLocale = StringView("zh-Hans");
            cfg.headless = false;
            cfg.enableUi = true;
            cfg.workerThreadCount = 2u;

            Result<void> initRes = app.Initialize(cfg);
            if (initRes.IsErr()) {
                printf("  init error code=%u pos=%u msg=%.*s\n", static_cast<unsigned>(initRes.GetError().code),
                       initRes.GetError().position, static_cast<int>(initRes.GetError().message.Size()),
                       initRes.GetError().message.Data());
            }
            R2D_CHECK(initRes.IsOk());
            if (initRes.IsErr()) {
                return;
            }

            const uint32_t hz = rates[ri];
            const uint32_t totalFrames = hz * 2u; // Exact 2.0s window -> 120 fixed ticks at 60 Hz
            bool dDown = false;
            bool jumpSent = false;
            bool primarySent = false;

            for (uint32_t f = 0u; f < totalFrames; ++f) {
                const double t0 = static_cast<double>(f) / static_cast<double>(hz);
                const double t1 = static_cast<double>(f + 1u) / static_cast<double>(hz);
                const uint64_t hostUs = static_cast<uint64_t>(t0 * 1000000.0) + 2000u;

                if (!dDown && t0 >= 0.0 && t0 < 1.0) {
                    R2D_CHECK(app.FeedKey(KeyD, true, false, hostUs).IsOk());
                    dDown = true;
                } else if (dDown && t0 >= 1.0) {
                    R2D_CHECK(app.FeedKey(KeyD, false, false, hostUs).IsOk());
                    dDown = false;
                }
                if (!jumpSent && t0 >= 0.5) {
                    R2D_CHECK(app.FeedKey(KeySpace, true, false, hostUs + 10u).IsOk());
                    R2D_CHECK(app.FeedKey(KeySpace, false, false, hostUs + 20u).IsOk());
                    jumpSent = true;
                }
                if (!primarySent && t0 >= 1.5) {
                    R2D_CHECK(app.FeedKey(KeyJ, true, false, hostUs + 10u).IsOk());
                    R2D_CHECK(app.FeedKey(KeyJ, false, false, hostUs + 20u).IsOk());
                    primarySent = true;
                }

                R2D_CHECK(app.AdvanceFrame(t1 - t0).IsOk());
                dev.CompleteSubmissionsUpTo(dev.LastSubmittedToken().value);
            }

            const RuntimeSnapshot snap = app.Snapshot();
            hashes[ri] = snap.worldStateHash;
            ticks[ri] = snap.simTick;
            scores[ri] = snap.score;
            actorXs[ri] = snap.primaryActorX;

            printf("  hz=%u ticks=%llu kernelTick=%llu score=%d x=%.3f hash=%016" PRIx64
                   " waitIdle=%u culled=%u workers=%u jobs=%llu/%llu\n",
                   hz, static_cast<unsigned long long>(snap.simTick),
                   static_cast<unsigned long long>(snap.kernelTick), snap.score, snap.primaryActorX,
                   snap.worldStateHash, snap.lastRenderStats.waitIdleCalls, snap.lastRenderStats.culledSprites,
                   snap.workerThreadCount, static_cast<unsigned long long>(snap.jobsDispatched),
                   static_cast<unsigned long long>(snap.jobsCompleted));

            R2D_CHECK(snap.simTick == 120u);
            R2D_CHECK(snap.kernelTick == 120u);
            R2D_CHECK(snap.lastRenderStats.waitIdleCalls == 0u);
            R2D_CHECK(snap.lastRenderStats.culledSprites >= 1u);
            R2D_CHECK(snap.jobsDispatched >= 120u);
            R2D_CHECK(snap.jobsCompleted == snap.jobsDispatched);
#if defined(__EMSCRIPTEN__)
            R2D_CHECK(snap.workerThreadCount == 0u);
#else
            R2D_CHECK(snap.workerThreadCount == 2u);
#endif

            // Catchup Clamp: 5.0s hitch -> clamped to maxSubSteps (4), DroppedBacklogSeconds > 0
            const uint64_t tickBeforeHitch = snap.simTick;
            R2D_CHECK(app.AdvanceFrame(5.0).IsOk());
            dev.CompleteSubmissionsUpTo(dev.LastSubmittedToken().value);
            const RuntimeSnapshot afterHitch = app.Snapshot();
            R2D_CHECK(afterHitch.simTick == tickBeforeHitch + kDefaultMaxSubSteps);
            R2D_CHECK(afterHitch.droppedBacklogSeconds > 4.5);

            // Pause / Resume (Scene §4.2 IsPausedOrJustResumed): paused advances 0 fixed ticks,
            // resume first realtime frame resets time baseline (0 steps, 0 drop), next frame steps cleanly.
            app.SetPaused(true);
            R2D_CHECK(app.IsPaused());
            R2D_CHECK(app.AdvanceFrame(0.5).IsOk());
            dev.CompleteSubmissionsUpTo(dev.LastSubmittedToken().value);
            R2D_CHECK(app.Snapshot().simTick == afterHitch.simTick);
            app.SetPaused(false);
            R2D_CHECK(!app.IsPaused());
            R2D_CHECK(app.AdvanceFrame(1.0 / 60.0).IsOk());
            dev.CompleteSubmissionsUpTo(dev.LastSubmittedToken().value);
            R2D_CHECK(app.Snapshot().simTick == afterHitch.simTick);
            R2D_CHECK(app.AdvanceFrame(1.0 / 60.0).IsOk());
            dev.CompleteSubmissionsUpTo(dev.LastSubmittedToken().value);
            R2D_CHECK(app.Snapshot().simTick == afterHitch.simTick + 1u);

            app.Shutdown();
        }
        R2D_CHECK(heap.ActiveCount() == 0u && heap.ActiveBytes() == 0u && heap.InvalidDeallocationCount() == 0u);
    }

    for (uint32_t ri = 1u; ri < 4u; ++ri) {
        R2D_CHECK(ticks[ri] == ticks[0]);
        R2D_CHECK(scores[ri] == scores[0]);
        R2D_CHECK(fabsf(actorXs[ri] - actorXs[0]) < 1e-6f);
        R2D_CHECK(hashes[ri] == hashes[0]);
    }
}

// ============================================================================
// G13: packaged locales must be registered before the fallback graph is sealed.
void TestInitialLocaleTables() noexcept {
    HeapAllocator heap;
    {
        auto device = MakeNullDevice(heap.Context());
        R2D_CHECK(device.IsOk());
        if (device.IsErr()) {
            return;
        }
        Runtime2DApp app;
        ProjectConfig cfg{};
        cfg.allocator = heap.Context();
        cfg.device = device.Value().Get();
        test::UseArena(cfg);
        cfg.enableUi = false;
        cfg.initialLocale = StringView("fr-FR");
        const StringView csv("key,text,args,note\nfixture.name,Bonjour,,\n");
        InitialLocaleCsv tables[14]{};
        cfg.initialLocaleTables = Span<const InitialLocaleCsv>(tables, 1u);
        R2D_CHECK(!app.WantsTextInput() && app.ImeSetComposition(StringView("ni")).IsErr());
        R2D_CHECK(app.Initialize(cfg).IsErr() && !app.IsInitialized());
        tables[0].tag = cfg.initialLocale;
        R2D_CHECK(app.Initialize(cfg).IsErr() && !app.IsInitialized());
        tables[0] = InitialLocaleCsv{StringView("en-US"), csv};
        R2D_CHECK(app.Initialize(cfg).IsErr() && !app.IsInitialized());
        tables[0] = InitialLocaleCsv{cfg.initialLocale, csv};
        tables[1] = tables[0];
        cfg.initialLocaleTables = Span<const InitialLocaleCsv>(tables, 2u);
        R2D_CHECK(app.Initialize(cfg).IsErr() && !app.IsInitialized());
        cfg.initialLocaleTables = Span<const InitialLocaleCsv>(tables, 14u);
        R2D_CHECK(app.Initialize(cfg).Code() == ErrorCode::OutOfCapacity && !app.IsInitialized());
        cfg.initialLocaleTables = Span<const InitialLocaleCsv>(tables, 1u);
        R2D_CHECK(app.Initialize(cfg).IsOk());
        R2D_CHECK(!app.WantsTextInput() && app.ImeCommitComposition(StringView("A")).IsErr());
        R2D_CHECK(app.GetLocalizedText(StringView("fixture.name")) == StringView("Bonjour"));
        R2D_CHECK(app.GetLocalizedText(StringView("hud.fallback_tag")) == StringView("EN_FALLBACK_OK"));
        app.Shutdown();
        const ProjectLocaleFallback cyclic[] = {{"fr-FR", "en-US"}, {"en-US", "fr-FR"}};
        cfg.localeFallbacks = {cyclic, 2u};
        R2D_CHECK(app.Initialize(cfg).Code() == ErrorCode::CyclicDependency && !app.IsInitialized());
        const ProjectLocaleFallback custom[] = {{"fr-FR", "en-US"}};
        cfg.localeFallbacks = {custom, 1u};
        R2D_CHECK(app.Initialize(cfg).IsOk());
        R2D_CHECK(app.GetLocalizedText(StringView("hud.fallback_tag")) == StringView("EN_FALLBACK_OK"));
        app.Shutdown();
    }
    R2D_CHECK(heap.ActiveCount() == 0u && heap.InvalidDeallocationCount() == 0u);
}

// Test 2: Unified Input ActionMap + Anti-Sticky-Key FocusLost Synthesis (P0-3)
// ============================================================================
void TestInputActionsAndAntiStickyFocusLost() noexcept {
    printf("[Test 2] Input ActionMap (WASD/Jump/Primary/Pointer) + FocusLost anti-sticky-keys...\n");
    HeapAllocator heap;
    AllocatorContext alloc = heap.Context();
    {
        auto devRes = MakeNullDevice(alloc);
        R2D_CHECK(devRes.IsOk());
        NullDevice& dev = *devRes.Value();

        Runtime2DApp app;
        ProjectConfig cfg{};
        cfg.allocator = alloc;
        cfg.device = &dev;
        cfg.gameId = StringView("input_test_game");
        test::UseArena(cfg);
        R2D_CHECK(app.Initialize(cfg).IsOk());

        const float startX = app.Snapshot().primaryActorX;
        R2D_CHECK(app.FeedKey(KeyD, true, false, 10000u).IsOk());
        R2D_CHECK(app.FeedKey(KeyJ, true, false, 10100u).IsOk());
        R2D_CHECK(app.FeedPointerButton(MouseLeft, true, 240.0f, 200.0f, 1u, 10200u).IsOk());
        R2D_CHECK(app.StepFixedTicks(5u).IsOk());
        dev.CompleteSubmissionsUpTo(dev.LastSubmittedToken().value);

        const RuntimeSnapshot mid = app.Snapshot();
        R2D_CHECK(mid.primaryActorX > startX + 10.0f);
        R2D_CHECK(mid.score >= 10);
        R2D_CHECK(app.Input()->AnyActionHeld());

        R2D_CHECK(app.OnFocusLost(20000u).IsOk());
        R2D_CHECK(!app.IsFocused());
        R2D_CHECK(app.IsHostBlocked());
        R2D_CHECK(app.Input()->FocusLostCount() == 1u);
        // C05-01: while host-blocked, fixed stepping is suppressed (0 background sim ticks!).
        R2D_CHECK(app.StepFixedTicks(1u).IsOk());
        dev.CompleteSubmissionsUpTo(dev.LastSubmittedToken().value);
        R2D_CHECK(app.Snapshot().simTick == mid.simTick);
        R2D_CHECK(app.LastFrameReport().suppressed);

        const float frozenX = app.Snapshot().primaryActorX;
        R2D_CHECK(app.OnFocusGained(30000u).IsOk());
        R2D_CHECK(app.IsFocused());
        R2D_CHECK(!app.IsHostBlocked());
        R2D_CHECK(app.StepFixedTicks(1u).IsOk());
        dev.CompleteSubmissionsUpTo(dev.LastSubmittedToken().value);
        R2D_CHECK(app.Snapshot().simTick == mid.simTick + 1u);
        R2D_CHECK(!app.Input()->AnyActionHeld());
        R2D_CHECK(app.Input()->SynthesizedCancelEdges() >= 1u);
        R2D_CHECK(app.StepFixedTicks(10u).IsOk());
        dev.CompleteSubmissionsUpTo(dev.LastSubmittedToken().value);
        R2D_CHECK(fabsf(app.Snapshot().primaryActorX - frozenX) < 1e-5f);
        R2D_CHECK(!app.Input()->AnyActionHeld());

        app.Shutdown();
    }
    R2D_CHECK(heap.ActiveCount() == 0u && heap.ActiveBytes() == 0u && heap.InvalidDeallocationCount() == 0u);
}

// ============================================================================
// Test 3: LocalizationServer LocKeys + Live Chinese/English Switch + RmlUi HUD
//         + On-Demand RequestReadback() + Real MemoryAccounting (P0-4)
// ============================================================================
void TestLocalizationUiReadbackAndMemory() noexcept {
    printf("[Test 3] LocalizationServer + RmlUi HUD + RequestReadback() + real MemoryAccounting...\n");
    HeapAllocator heap;
    AllocatorContext alloc = heap.Context();
    {
        auto devRes = MakeNullDevice(alloc);
        R2D_CHECK(devRes.IsOk());
        NullDevice& dev = *devRes.Value();

        Runtime2DApp app;
        ProjectConfig cfg{};
        cfg.allocator = alloc;
        cfg.device = &dev;
        cfg.gameId = StringView("loc_hud_game");
        test::UseArena(cfg);
        cfg.initialLocale = StringView("zh-Hans");
        cfg.enableUi = true;
        R2D_CHECK(app.Initialize(cfg).IsOk());

        R2D_CHECK(app.StepFixedTicks(3u).IsOk());
        const RuntimeSnapshot zhSnap = app.Snapshot();
        R2D_CHECK(strcmp(zhSnap.activeLocale, "zh-Hans") == 0);
        R2D_CHECK(strstr(zhSnap.hudTitleUtf8, "\xE6\x98\x9F\xE6\x9E\xA2") != nullptr);
        R2D_CHECK(strstr(zhSnap.hudScoreUtf8, "\xE5\xBE\x97\xE5\x88\x86") != nullptr);
        R2D_CHECK(app.GetLocalizedText(StringView("hud.fallback_tag")) == StringView("EN_FALLBACK_OK"));
        R2D_CHECK(zhSnap.lastRenderStats.waitIdleCalls == 0u);
        R2D_CHECK(zhSnap.lastRenderStats.readbackCount == 0u);

        R2D_CHECK(app.SetLocale(StringView("en-US")).IsOk());
        R2D_CHECK(app.RenderFrame().IsOk());
        const RuntimeSnapshot enSnap = app.Snapshot();
        R2D_CHECK(strcmp(enSnap.activeLocale, "en-US") == 0);
        R2D_CHECK(strstr(enSnap.hudTitleUtf8, "Nova2D Runtime") != nullptr);
        R2D_CHECK(strstr(enSnap.hudScoreUtf8, "Score:") != nullptr);
        R2D_CHECK(enSnap.lastRenderStats.waitIdleCalls == 0u);

        R2D_CHECK(app.SetLocale(StringView("zh-Hant")).IsOk());
        const RuntimeSnapshot hantSnap = app.Snapshot();
        R2D_CHECK(strcmp(hantSnap.activeLocale, "zh-Hant") == 0);
        R2D_CHECK(strstr(hantSnap.hudLevelUtf8, "\xE9\x97\x9C\xE5\x8D\xA1") != nullptr);

        app.RequestReadback();
        const size_t rbBytes = static_cast<size_t>(cfg.width) * cfg.height * 4u;
        void* rbMem = alloc.allocate(alloc.state, rbBytes, 16u);
        R2D_CHECK(rbMem != nullptr);
        Span<uint8_t> rgbaSpan(static_cast<uint8_t*>(rbMem), rbMem != nullptr ? rbBytes : 0u);
        Result<bool> consumed = app.ConsumePendingReadback(rgbaSpan);
        R2D_CHECK(consumed.IsOk() && consumed.Value());
        const RuntimeSnapshot afterRb = app.Snapshot();
        R2D_CHECK(afterRb.lastRenderStats.readbackCount == 1u);
        R2D_CHECK(afterRb.lastRenderStats.waitIdleCalls == 1u);
        Result<bool> consumedAgain = app.ConsumePendingReadback(rgbaSpan);
        R2D_CHECK(consumedAgain.IsOk() && !consumedAgain.Value());
        R2D_CHECK(app.Snapshot().lastRenderStats.waitIdleCalls == 1u);
        if (rbMem != nullptr) {
            alloc.deallocate(alloc.state, rbMem, rbBytes, 16u);
        }

        // Real per-domain MemoryAccounting assertions (zero fake constants; exact domain rollup)
        const RuntimeMemoryReport& m = afterRb.memory;
        const uint64_t domainSum = m.runtimeActiveBytes + m.renderActiveBytes + m.uiActiveBytes + m.jobsActiveBytes;
        printf("  mem_real global=%llu peak=%llu runtime=%llu render=%llu ui=%llu jobs=%llu gpu=%llu unmanaged=%u\n",
               static_cast<unsigned long long>(m.globalActiveBytes),
               static_cast<unsigned long long>(m.globalPeakActiveBytes),
               static_cast<unsigned long long>(m.runtimeActiveBytes),
               static_cast<unsigned long long>(m.renderActiveBytes),
               static_cast<unsigned long long>(m.uiActiveBytes),
               static_cast<unsigned long long>(m.jobsActiveBytes),
               static_cast<unsigned long long>(m.gpuResourceBytes),
               m.includesUnmanagedThirdParty ? 1u : 0u);
        R2D_CHECK(m.globalActiveBytes > 0u);
        R2D_CHECK(m.globalActiveBytes == domainSum);
        R2D_CHECK(m.globalPeakActiveBytes >= m.globalActiveBytes);
        R2D_CHECK(m.runtimeActiveBytes > sizeof(void*));
        R2D_CHECK(m.runtimePeakBytes >= m.runtimeActiveBytes);
        R2D_CHECK(m.renderActiveBytes > 0u);
        R2D_CHECK(m.renderPeakBytes >= m.renderActiveBytes);
        R2D_CHECK(m.jobsActiveBytes > 0u);
        R2D_CHECK(m.gpuResourceBytes > 0u);
        R2D_CHECK(m.globalFailureCount == 0u);
        R2D_CHECK(!m.includesUnmanagedThirdParty);
        // Active tracked heap bytes must never exceed the backing HeapAllocator's real live bytes!
        R2D_CHECK(m.globalActiveBytes <= heap.ActiveBytes());
        R2D_CHECK(afterRb.diagLogEmitted >= 3u);

        app.Shutdown();

        // REC-11: the last HUD binding cannot fit its terminating NUL. Reject the entire
        // candidate before publishing any of its strings, then accept a valid locale.
        cfg.zhHansCsvOverride = StringView(
            "key,text,args,note\n"
            "hud.title,Original title,,HUD\n"
            "hud.status.running,Original status,,HUD\n"
            "hud.status.focus_lost,123456789012345678901234567890123456789012345678"
            "123456789012345678901234567890123456789012345678,,HUD\n");
        cfg.zhHantCsvOverride = StringView(
            "key,text,args,note\n"
            "hud.title,Candidate title,,HUD\n"
            "hud.btn.restart,123456789012345678901234567890123456789012345678,,HUD\n");
        Runtime2DApp retry;
        R2D_CHECK(retry.Initialize(cfg).IsOk());
        R2D_CHECK(retry.StepFixedTicks(1u).IsOk());
        const RuntimeSnapshot before = retry.Snapshot();
#if defined(NOVA_RUNTIME2D_HAS_UI) && NOVA_RUNTIME2D_HAS_UI
        R2D_CHECK(retry.SetLocale(StringView("zh-Hant")).IsErr());
        const RuntimeSnapshot rejected = retry.Snapshot();
        R2D_CHECK(strcmp(before.activeLocale, rejected.activeLocale) == 0);
        R2D_CHECK(strcmp(before.hudTitleUtf8, rejected.hudTitleUtf8) == 0);
        R2D_CHECK(strcmp(before.hudScoreUtf8, rejected.hudScoreUtf8) == 0);
        R2D_CHECK(before.worldStateHash == rejected.worldStateHash);
        R2D_CHECK(retry.GetLocalizedText(StringView("hud.title")) == StringView(before.hudTitleUtf8));
#else
        // No button binding consumes the long caption in a text-only build.
        R2D_CHECK(retry.SetLocale("zh-Hant").IsOk());
        R2D_CHECK(StringView(retry.Snapshot().hudTitleUtf8) == "Candidate title");
        R2D_CHECK(retry.LastLocalePrepareBoundWrites() == 0u);
        R2D_CHECK(retry.SetLocale(before.activeLocale).IsOk());
        R2D_CHECK(retry.Snapshot().worldStateHash == before.worldStateHash);
#endif
        // A refresh in the current locale must not publish a truncated status, either.
        R2D_CHECK(retry.OnFocusLost(20000u).IsOk());
        R2D_CHECK(strcmp(retry.Snapshot().hudStatusUtf8, "Original status") == 0);
        R2D_CHECK(retry.OnFocusGained(30000u).IsOk());
        R2D_CHECK(retry.SetLocale(StringView("en-US")).IsOk());
        R2D_CHECK(retry.RenderFrame().IsOk());
        R2D_CHECK(strcmp(retry.Snapshot().activeLocale, "en-US") == 0);
        retry.Shutdown();
    }
    R2D_CHECK(heap.ActiveCount() == 0u && heap.ActiveBytes() == 0u && heap.InvalidDeallocationCount() == 0u);
}

// ============================================================================
// Test 4: P0-02 Transactional daScript Execution & Error Propagation
//         + Restart / Multi-Level Switch / In-Memory Snapshot Parity
// ============================================================================
void TestP002TransactionalScriptAndLevels() noexcept {
    puts(kTestDaScriptBuilt ? "[Test 4] P0-02 transactional daScript panic rollback + error propagation + Restart/LoadLevel..."
                            : "[Test 4] LoadLevel and Restart without daScript...");
    HeapAllocator heap;
    AllocatorContext alloc = heap.Context();
    {
        auto devRes = MakeNullDevice(alloc);
        R2D_CHECK(devRes.IsOk());
        NullDevice& dev = *devRes.Value();

#if defined(NOVA_RUNTIME2D_HAS_DASCRIPT) && (NOVA_RUNTIME2D_HAS_DASCRIPT == 1)
        const int failuresBefore = gFailures;
        static const char* kPanicAuditScript =
            "options gen2\n"
            "require nova_runtime2d\n"
            "[export]\n"
            "def on_reset(var ctx: Runtime2DStepCtx) {\n"
            "    set_field(ctx, 1l, 10l)\n"
            "}\n"
            "[export]\n"
            "def on_step(var ctx: Runtime2DStepCtx) {\n"
            "    var cur = get_field(ctx, 1l, 0l)\n"
            "    if (primary_pressed(ctx)) {\n"
            "        set_field(ctx, 1l, 9999l)\n"
            "        set_field(ctx, 2l, 7777l)\n"
            "        add_score(ctx, 500)\n"
            "        add_progress(ctx, 500)\n"
            "        request_next_level(ctx)\n"
            "        panic(\"boom_p0_02_audit\")\n"
            "    }\n"
            "    set_field(ctx, 1l, cur + 1l)\n"
            "    add_score(ctx, 5)\n"
            "}\n";

        static const char* kValidAdvanceScript =
            "options gen2\n"
            "require nova_runtime2d\n"
            "[export]\n"
            "def on_step(var ctx: Runtime2DStepCtx) {\n"
            "    var cur = get_field(ctx, 1l, 0l)\n"
            "    set_field(ctx, 1l, cur + 10l)\n"
            "    if (primary_pressed(ctx)) {\n"
            "        request_next_level(ctx)\n"
            "    }\n"
            "}\n";

        DasScriptHost2D scriptHost;
        R2D_CHECK(scriptHost.Initialize(alloc).IsOk());

        Runtime2DApp app;
        ProjectConfig cfg{};
        cfg.allocator = alloc;
        cfg.device = &dev;
        cfg.gameId = StringView("p002_script_audit");
        test::UseArena(cfg);
        cfg.initialLevelId = 1u;
        cfg.initialSceneName = StringView("stage_01");
        cfg.scriptHost = &scriptHost;
        cfg.dasScriptName = StringView("p002_audit.das");
        cfg.dasScriptSource = StringView(kPanicAuditScript);
        R2D_CHECK(app.Initialize(cfg).IsOk());

        // 1. Step 3 clean ticks -> field[1] becomes 10 + 3 = 13, score = 15, level = 1
        R2D_CHECK(app.StepFixedTicks(3u).IsOk());
        const RuntimeSnapshot beforePanic = app.Snapshot();
        R2D_CHECK(!beforePanic.hasFatalError);
        R2D_CHECK(beforePanic.levelId == 1u);
        R2D_CHECK(beforePanic.score == 15);
        ScriptFieldKV fieldsBefore[kMaxScriptFields]{};
        uint32_t fieldCountBefore = 0u;
        R2D_CHECK(scriptHost.ExportState(Span<ScriptFieldKV>(fieldsBefore, kMaxScriptFields), fieldCountBefore).IsOk());
        R2D_CHECK(fieldCountBefore == 1u && fieldsBefore[0].fieldId == 1u && fieldsBefore[0].value == 13);

        // 2. Trigger primary_pressed -> script mutates fields, calls request_next_level(ctx), then panic(...)!
        const uint64_t logsBefore = beforePanic.diagLogEmitted;
        R2D_CHECK(app.FeedKey(KeyJ, true, false, 10000u).IsOk());
        Result<void> panicStep = app.StepFixedTicks(1u);
        R2D_CHECK(panicStep.IsErr());

        const RuntimeSnapshot afterPanic = app.Snapshot();
        printf("  p0_02_panic ok=%u level=%u scene=%s score=%d fatal=%u err=\"%s\" diag=\"%.*s\"\n",
               panicStep.IsOk() ? 1u : 0u, afterPanic.levelId, afterPanic.sceneName, afterPanic.score,
               afterPanic.hasFatalError ? 1u : 0u, afterPanic.fatalError,
               static_cast<int>(scriptHost.LastDiagnostics().Size()), scriptHost.LastDiagnostics().Data());

        R2D_CHECK(afterPanic.hasFatalError);
        R2D_CHECK(strstr(afterPanic.fatalError, "boom_p0_02_audit") != nullptr);
        R2D_CHECK(strstr(scriptHost.LastDiagnostics().Data(), "boom_p0_02_audit") != nullptr);
        R2D_CHECK(!app.LastError().IsEmpty());
        // MUST NOT advance level or leak +500 score or pollute script fields!
        R2D_CHECK(afterPanic.levelId == 1u);
        R2D_CHECK(strcmp(afterPanic.sceneName, "stage_01") == 0);
        R2D_CHECK(afterPanic.score == beforePanic.score);
        R2D_CHECK(afterPanic.diagLogEmitted > logsBefore);

        ScriptFieldKV fieldsAfterPanic[kMaxScriptFields]{};
        uint32_t fieldCountAfterPanic = 0u;
        R2D_CHECK(
            scriptHost.ExportState(Span<ScriptFieldKV>(fieldsAfterPanic, kMaxScriptFields), fieldCountAfterPanic).IsOk());
        R2D_CHECK(fieldCountAfterPanic == 1u);
        R2D_CHECK(fieldsAfterPanic[0].fieldId == 1u && fieldsAfterPanic[0].value == 13);

        // 3. Direct DasScriptHost2D::Step panic check: out must be completely zeroed!
        ScriptTickInput directIn{};
        directIn.simTick = 99u;
        directIn.primaryPressed = true;
        ScriptTickOutput directOut{};
        directOut.requestLevelAdvance = true; // pre-seed garbage to verify forced zeroing
        directOut.scoreDelta = 123;
        Result<void> directPanic = scriptHost.Step(directIn, directOut);
        R2D_CHECK(directPanic.IsErr());
        R2D_CHECK(!directOut.requestLevelAdvance);
        R2D_CHECK(directOut.scoreDelta == 0 && directOut.progressDelta == 0);

        // 4. The failed step retries the frozen input even after a late release.
        // Explicit focus cancellation discards the candidate before recovery.
        R2D_CHECK(app.FeedKey(KeyJ, false, false, 20000u).IsOk());
        R2D_CHECK(app.AdvanceFrame(1.0 / 60.0).IsErr());
        R2D_CHECK(app.OnFocusLost(21000u).IsOk());
        R2D_CHECK(app.OnFocusGained(22000u).IsOk());
        R2D_CHECK(app.StepFixedTicks(1u).IsOk());
        const RuntimeSnapshot recovered = app.Snapshot();
        R2D_CHECK(!recovered.hasFatalError);
        R2D_CHECK(recovered.levelId == 1u);
        R2D_CHECK(strcmp(scriptHost.LastDiagnostics().Data(), "ok") == 0);
        R2D_CHECK(recovered.score == 20); // 15 + 5
        uint32_t fieldCountRec = 0u;
        R2D_CHECK(scriptHost.ExportState(Span<ScriptFieldKV>(fieldsAfterPanic, kMaxScriptFields), fieldCountRec).IsOk());
        R2D_CHECK(fieldCountRec == 1u && fieldsAfterPanic[0].fieldId == 1u && fieldsAfterPanic[0].value == 14);

        // 5. Hot-reload clean script that legitimately advances level WITHOUT panic -> levelId 1 -> 2!
        R2D_CHECK(scriptHost.TryReload(StringView("p002_valid.das"), StringView(kValidAdvanceScript)).IsOk());
        R2D_CHECK(app.FeedKey(KeyJ, true, false, 30000u).IsOk());
        R2D_CHECK(app.StepFixedTicks(1u).IsOk());
        R2D_CHECK(app.FeedKey(KeyJ, false, false, 31000u).IsOk());
        const RuntimeSnapshot advanced = app.Snapshot();
        R2D_CHECK(!advanced.hasFatalError);
        R2D_CHECK(advanced.levelId == 2u);
        R2D_CHECK(strcmp(advanced.sceneName, "stage_02") == 0);

        // 6. Verify Restart(), LoadLevel(), and in-memory WorldSnapshotData parity (zero save module!)
        const WorldSnapshotData snapMem = app.ExportWorldSnapshot();
        R2D_CHECK(app.LoadLevel(3u, StringView("citadel_03")).IsOk());
        R2D_CHECK(app.Snapshot().levelId == 3u && strcmp(app.Snapshot().sceneName, "citadel_03") == 0);
        R2D_CHECK(app.Restart().IsOk());
        R2D_CHECK(app.Snapshot().levelId == 3u && app.Snapshot().simTick == 0u);
        R2D_CHECK(app.ApplyWorldSnapshot(snapMem).IsOk());
        R2D_CHECK(app.Snapshot().levelId == 2u && strcmp(app.Snapshot().sceneName, "stage_02") == 0);

        app.Shutdown();
        // A backup round trip must not acknowledge a failed script invocation.
        R2D_CHECK(scriptHost.TryReload(StringView("p002_audit.das"), StringView(kPanicAuditScript)).IsOk());
        R2D_CHECK(scriptHost.Step(directIn, directOut).IsErr());
        R2D_CHECK(scriptHost.ImportState(Span<const ScriptFieldKV>(fieldsBefore, fieldCountBefore)).IsOk());
        R2D_CHECK(scriptHost.ExportState(Span<ScriptFieldKV>(fieldsAfterPanic, kMaxScriptFields), fieldCountRec).IsOk());
        R2D_CHECK(fieldCountRec == 1u && fieldsAfterPanic[0].value == 13);
        R2D_CHECK(strstr(scriptHost.LastDiagnostic().Data(), "boom_p0_02_audit") != nullptr);
        R2D_CHECK(scriptHost.Reset().IsOk());
        R2D_CHECK(strcmp(scriptHost.LastDiagnostic().Data(), "ok") == 0);

        // A failed restore reports its own error. A successful invocation clears it.
        ScriptFieldKV duplicate[2] = {fieldsBefore[0], fieldsBefore[0]};
        R2D_CHECK(scriptHost.ImportState(Span<const ScriptFieldKV>(duplicate, 2u)).IsErr());
        R2D_CHECK(strstr(scriptHost.LastDiagnostic().Data(), "duplicate script fieldId") != nullptr);
        directIn.primaryPressed = false;
        R2D_CHECK(scriptHost.Step(directIn, directOut).IsOk());
        R2D_CHECK(strcmp(scriptHost.LastDiagnostic().Data(), "ok") == 0);
        if (gFailures == failuresBefore) {
            printf("RUNTIME2D_ROLLBACK panic=boom_p0_02_audit level=%u score=%d recoveredScore=%d\n",
                   afterPanic.levelId, afterPanic.score, recovered.score);
        }
#else
        Runtime2DApp app;
        ProjectConfig cfg{};
        cfg.allocator = alloc;
        cfg.device = &dev;
        cfg.gameId = StringView("levels_no_script");
        test::UseArena(cfg);
        R2D_CHECK(app.Initialize(cfg).IsOk());
        R2D_CHECK(app.LoadLevel(2u, StringView("stage_02")).IsOk());
        R2D_CHECK(app.Snapshot().levelId == 2u);
        R2D_CHECK(app.Restart().IsOk());
        R2D_CHECK(app.Snapshot().simTick == 0u);
        app.Shutdown();
#endif
    }
    R2D_CHECK(heap.ActiveCount() == 0u && heap.ActiveBytes() == 0u && heap.InvalidDeallocationCount() == 0u);
}

// ============================================================================
// Test 5: External PNG Texture Loading (Zlib/Paeth + Disk File + Replace + Corrupt Fallback)
// ============================================================================
void TestExternalPngLoadingAndFallback(const char* tmpDir) noexcept {
    printf("[Test 5] External PNG loading (zlib+Paeth + disk load + replace + corrupt/truncated fallback)...\n");
    HeapAllocator heap;
    AllocatorContext alloc = heap.Context();
    {
        auto devRes = MakeNullDevice(alloc);
        R2D_CHECK(devRes.IsOk());
        NullDevice& dev = *devRes.Value();

        Runtime2DApp app;
        ProjectConfig cfg{};
        cfg.allocator = alloc;
        cfg.device = &dev;
        cfg.gameId = StringView("png_loader_test");
        test::UseArena(cfg);
        R2D_CHECK(app.Initialize(cfg).IsOk());

        // Default procedural 96x96 atlas out of the box
        const RuntimeSnapshot s0 = app.Snapshot();
        R2D_CHECK(!s0.externalSpriteLoaded);
        R2D_CHECK(s0.spriteTextureWidth == 96u && s0.spriteTextureHeight == 96u);

        // 1. Decode real zlib-compressed + Paeth-filtered 8x8 PNG from memory
        R2D_CHECK(app.LoadExternalSpriteTextureFromPngBytes(
                         Span<const uint8_t>(kZlibPaethPng8x8, sizeof(kZlibPaethPng8x8)))
                      .IsOk());
        const RuntimeSnapshot sZlib = app.Snapshot();
        R2D_CHECK(sZlib.externalSpriteLoaded);
        R2D_CHECK(sZlib.spriteTextureWidth == 8u && sZlib.spriteTextureHeight == 8u);

        // 2. Build 64x64 PNG A and 32x32 PNG B; load via disk path when tmpDir provided (else memory)
        Array<uint8_t> pngA(alloc);
        Array<uint8_t> pngB(alloc);
        R2D_CHECK(BuildValidPngRGBA8(alloc, 64u, 64u, 240u, 32u, 192u, 255u, pngA));
        R2D_CHECK(BuildValidPngRGBA8(alloc, 32u, 32u, 32u, 224u, 248u, 255u, pngB));

        char diskPath[512]{};
        const bool useDisk = (tmpDir != nullptr && tmpDir[0] != '\0');
        if (useDisk) {
            snprintf(diskPath, sizeof(diskPath), "%s/external_sprite.png", tmpDir);
            R2D_CHECK(WriteBinaryFile(diskPath, pngA.AsSpan()));
            R2D_CHECK(app.LoadExternalSpriteTexture(diskPath).IsOk());
        } else {
            R2D_CHECK(app.LoadExternalSpriteTextureFromPngBytes(pngA.AsSpan()).IsOk());
        }
        const RuntimeSnapshot sA = app.Snapshot();
        R2D_CHECK(sA.externalSpriteLoaded && sA.spriteTextureWidth == 64u && sA.spriteTextureHeight == 64u);
        const rhi::TextureHandle texHandleA = app.Renderer()->SpriteAtlasTexture();
        R2D_CHECK(texHandleA.IsValid());

        // Replace with PNG B (32x32)
        if (useDisk) {
            R2D_CHECK(WriteBinaryFile(diskPath, pngB.AsSpan()));
            R2D_CHECK(app.LoadExternalSpriteTexture(diskPath).IsOk());
        } else {
            R2D_CHECK(app.LoadExternalSpriteTextureFromPngBytes(pngB.AsSpan()).IsOk());
        }
        const RuntimeSnapshot sB = app.Snapshot();
        R2D_CHECK(sB.externalSpriteLoaded && sB.spriteTextureWidth == 32u && sB.spriteTextureHeight == 32u);
        const rhi::TextureHandle texHandleB = app.Renderer()->SpriteAtlasTexture();
        R2D_CHECK(texHandleB.IsValid());
        // GPU texture bytes must decrease cleanly when replacing 64x64 with 32x32
        R2D_CHECK(sB.memory.gpuResourceBytes < sA.memory.gpuResourceBytes);

        // 3. Corrupt / truncated / non-PNG / missing-file inputs MUST fail and preserve texHandleB (32x32)!
        const uint8_t notPng[] = {'N', 'O', 'T', '_', 'A', '_', 'P', 'N', 'G', '!'};
        R2D_CHECK(app.LoadExternalSpriteTextureFromPngBytes(Span<const uint8_t>(notPng, sizeof(notPng))).IsErr());
        R2D_CHECK(app.LoadExternalSpriteTextureFromPngBytes(Span<const uint8_t>(kZlibPaethPng8x8, 24u)).IsErr());

        // Flip a CRC byte inside valid compressed PNG -> must be rejected by CRC-32 check!
        uint8_t badCrc[sizeof(kZlibPaethPng8x8)]{};
        memcpy(badCrc, kZlibPaethPng8x8, sizeof(badCrc));
        badCrc[sizeof(badCrc) - 18u] ^= 0xFFu;
        R2D_CHECK(app.LoadExternalSpriteTextureFromPngBytes(Span<const uint8_t>(badCrc, sizeof(badCrc))).IsErr());

        // Missing file path -> must return Err
        R2D_CHECK(app.LoadExternalSpriteTexture("C:/nonexistent_nova_path/missing_sprite_9999.png").IsErr());

        if (useDisk) {
            R2D_CHECK(WriteBinaryFile(diskPath, Span<const uint8_t>(notPng, sizeof(notPng))));
            R2D_CHECK(app.LoadExternalSpriteTexture(diskPath).IsErr());
        }

        // Previous valid texture MUST remain intact & renderable after all failures!
        const RuntimeSnapshot sAfterBad = app.Snapshot();
        R2D_CHECK(sAfterBad.externalSpriteLoaded);
        R2D_CHECK(sAfterBad.spriteTextureWidth == 32u && sAfterBad.spriteTextureHeight == 32u);
        R2D_CHECK(app.Renderer()->SpriteAtlasTexture() == texHandleB);
        R2D_CHECK(app.RenderFrame().IsOk());

        app.Shutdown();
    }
    R2D_CHECK(heap.ActiveCount() == 0u && heap.ActiveBytes() == 0u && heap.InvalidDeallocationCount() == 0u);
}

// ============================================================================
// Test 6: Configurable JobSystem Worker Threads (workerThreadCount = 2 vs 0)
//         + Real Visibility Extraction Consumption Parity
// ============================================================================
void TestWorkerThreadConfigAndDrain() noexcept {
    printf("[Test 6] Configurable JobSystem worker threads (2 vs 0) visibility & render parity + clean drain...\n");
    uint64_t checksum0 = 0u;
    uint64_t checksum2 = 0u;
    uint64_t worldHash0 = 0u;
    uint64_t worldHash2 = 0u;
    uint64_t visHash0 = 0u;
    uint64_t visHash2 = 0u;
    uint64_t orderHash0 = 0u;
    uint64_t orderHash2 = 0u;
    uint32_t visCount0 = 0u;
    uint32_t visCount2 = 0u;
    uint32_t cullCount0 = 0u;
    uint32_t cullCount2 = 0u;

    for (uint32_t pass = 0u; pass < 2u; ++pass) {
        const uint32_t requestedWorkers = (pass == 0u) ? 0u : 2u;
        HeapAllocator heap;
        AllocatorContext alloc = heap.Context();
        {
            auto devRes = MakeNullDevice(alloc);
            R2D_CHECK(devRes.IsOk());
            NullDevice& dev = *devRes.Value();

            Runtime2DApp app;
            Runtime2DConfig cfg{};
            cfg.allocator = alloc;
            cfg.device = &dev;
            cfg.gameId = StringView("worker_job_test");
            test::UseArena(cfg);
            cfg.enableUi = false;
            cfg.workerThreadCount = requestedWorkers;
            R2D_CHECK(app.Initialize(cfg).IsOk());

#if defined(__EMSCRIPTEN__)
            R2D_CHECK(app.WorkerThreadCount() == 0u);
#else
            R2D_CHECK(app.WorkerThreadCount() == requestedWorkers);
#endif
            R2D_CHECK(app.FeedKey(KeyD, true, false, 10000u).IsOk());
            // The fixed and visual paths can share visibility work. Exercise sixteen
            // fixed ticks and check completion at the original eight-tick boundary too.
            const uint64_t jobsAtStart = app.Snapshot().jobsDispatched;
            R2D_CHECK(app.StepFixedTicks(8u).IsOk());
            const RuntimeSnapshot midpoint = app.Snapshot();
            R2D_CHECK(midpoint.simTick == 8u && midpoint.jobsDispatched >= jobsAtStart + 8u);
            R2D_CHECK(midpoint.jobsCompleted == midpoint.jobsDispatched);
            R2D_CHECK(app.StepFixedTicks(8u).IsOk());
            R2D_CHECK(app.RenderFrame().IsOk());
            Result<uint64_t> jobRes = app.RunWorkerJobPass(64u);
            R2D_CHECK(jobRes.IsOk());

            const Span<const ActorVisibilityResult> vis = app.LastActorVisibility();
            R2D_CHECK(vis.Size() == 6u);
            if (vis.Size() == 6u) {
                R2D_CHECK(vis[0].active && vis[0].visible);
                R2D_CHECK(vis[5].active && !vis[5].visible); // Offscreen landmark at (2400, 1800) culled by JobSystem!
            }

            const RuntimeSnapshot snap = app.Snapshot();
            R2D_CHECK(snap.simTick == 16u && snap.jobsDispatched >= jobsAtStart + 16u);
            R2D_CHECK(snap.jobsCompleted == snap.jobsDispatched);
            R2D_CHECK(snap.memory.jobsActiveBytes > 0u);
            R2D_CHECK(snap.lastRenderStats.jobVisibleSprites == 5u);
            R2D_CHECK(snap.lastRenderStats.jobCulledSprites == 1u);
            R2D_CHECK(snap.lastRenderStats.culledSprites == 1u);
            R2D_CHECK(snap.lastRenderStats.visibilityHash != 0u);
            R2D_CHECK(snap.lastRenderStats.orderHash != 0u);

            if (pass == 0u) {
                checksum0 = jobRes.Value();
                worldHash0 = snap.worldStateHash;
                visHash0 = snap.lastRenderStats.visibilityHash;
                orderHash0 = snap.lastRenderStats.orderHash;
                visCount0 = snap.lastRenderStats.jobVisibleSprites;
                cullCount0 = snap.lastRenderStats.jobCulledSprites;
            } else {
                checksum2 = jobRes.Value();
                worldHash2 = snap.worldStateHash;
                visHash2 = snap.lastRenderStats.visibilityHash;
                orderHash2 = snap.lastRenderStats.orderHash;
                visCount2 = snap.lastRenderStats.jobVisibleSprites;
                cullCount2 = snap.lastRenderStats.jobCulledSprites;
            }

            app.Shutdown();

            // A synchronous pass must reject before reserving scratch or
            // submitting its stack context. Exercise a fresh, cold session.
            ++cfg.sessionId;
            R2D_CHECK(app.Initialize(cfg).Code() == ErrorCode::InvalidArgument);
            R2D_CHECK(!app.IsInitialized());
            cfg.buildId = StringView("worker-retry");
            const uint64_t beforeStart = heap.TotalAllocationCount();
            {
                jobs::NoWaitScope guard;
                R2D_CHECK(app.Initialize(cfg).Code() == ErrorCode::InvalidState);
                R2D_CHECK(!app.IsInitialized() && heap.TotalAllocationCount() == beforeStart);
            }
            R2D_CHECK(app.Initialize(cfg).IsOk());
            const uint64_t initialJobs = app.Snapshot().jobsDispatched;
            const uint64_t initialAllocs = heap.TotalAllocationCount();
            {
                jobs::NoWaitScope outer;
                R2D_CHECK(!jobs::JobSystem::CanWait());
                R2D_CHECK(app.Initialize(cfg).Code() == ErrorCode::InvalidState);
                R2D_CHECK(app.IsInitialized());
                {
                    jobs::NoWaitScope inner;
                    R2D_CHECK(app.RunWorkerJobPassWithGrain(32u, 1u).Code() == ErrorCode::InvalidState);
                }
                R2D_CHECK(app.RunWorkerJobPass().Code() == ErrorCode::InvalidState);
                const auto empty = app.RunWorkerJobPass(0u);
                R2D_CHECK(empty.IsOk() && empty.Value() == 0u);
            }
            R2D_CHECK(jobs::JobSystem::CanWait());
            R2D_CHECK(heap.TotalAllocationCount() == initialAllocs);
            R2D_CHECK(app.Snapshot().jobsDispatched == initialJobs);
            R2D_CHECK(app.Snapshot().jobsCompleted == initialJobs);
            R2D_CHECK(app.RunWorkerJobPassWithGrain(32u, 1u).IsOk());
            R2D_CHECK(app.Snapshot().jobsDispatched == initialJobs + 32u);
            R2D_CHECK(app.Snapshot().jobsCompleted == initialJobs + 32u);
            R2D_CHECK(app.AdvanceFrame(kDefaultFixedDt).IsOk() && app.CommittedStepCount() == 1u);
            R2D_CHECK(dev.WaitIdle().IsOk());
            {
                jobs::NoWaitScope guard;
                app.Shutdown();
                R2D_CHECK(!app.IsInitialized());
            }
            app.Shutdown();
            R2D_CHECK(dev.Stats().liveResources == 0u);
        }
        R2D_CHECK(heap.ActiveCount() == 0u && heap.ActiveBytes() == 0u && heap.InvalidDeallocationCount() == 0u);
    }
    R2D_CHECK(checksum0 != 0u && checksum0 == checksum2);
    // Independent checksum of the 64 tick-16 records with zero reserved bytes.
    R2D_CHECK(checksum0 == UINT64_C(0x986a1075698fbd2e));
    R2D_CHECK(worldHash0 != 0u && worldHash0 == worldHash2);
    R2D_CHECK(visHash0 != 0u && visHash0 == visHash2);
    R2D_CHECK(orderHash0 != 0u && orderHash0 == orderHash2);
    R2D_CHECK(visCount0 == visCount2 && cullCount0 == cullCount2);
    printf("  worker_pass checksum0=%016" PRIx64 " checksum2=%016" PRIx64 " worldMatch=%u visMatch=%u orderMatch=%u\n",
           checksum0, checksum2, worldHash0 == worldHash2 ? 1u : 0u, visHash0 == visHash2 ? 1u : 0u,
           orderHash0 == orderHash2 ? 1u : 0u);
}

// ============================================================================
// Test 7: AuditRecovery (Permanent Regression Suite for All 5 Audited Defects)
// ============================================================================
void AuditRecovery() noexcept {
    printf("[Test 7] AuditRecovery (P0-01 snapshot, P0-02 reset, P0-03 tick parity, P1-01 resize, P1-02 pause)...\n");
    for (int scenario = 0; scenario < 5; ++scenario) {
#if !defined(NOVA_RUNTIME2D_HAS_DASCRIPT) || (NOVA_RUNTIME2D_HAS_DASCRIPT != 1)
        if (scenario >= 3) {
            continue;
        }
#endif
        HeapAllocator heap;
        AllocatorContext alloc = heap.Context();
        {
            auto dev = MakeNullDevice(alloc);
            R2D_CHECK(dev.IsOk());
            if (dev.IsErr()) {
                return;
            }
#if defined(NOVA_RUNTIME2D_HAS_DASCRIPT) && (NOVA_RUNTIME2D_HAS_DASCRIPT == 1)
            DasScriptHost2D host;
#endif
            Runtime2DApp app;
            ProjectConfig cfg{};
            cfg.gameId = StringView("audit");
            test::UseArena(cfg);
            cfg.allocator = alloc;
            cfg.device = &*dev.Value();
            cfg.width = 640u;
            cfg.height = 360u;
            cfg.createOffscreenTarget = true;
#if defined(NOVA_RUNTIME2D_HAS_DASCRIPT) && (NOVA_RUNTIME2D_HAS_DASCRIPT == 1)
            if (scenario >= 3) {
                R2D_CHECK(host.Initialize(alloc).IsOk());
                cfg.scriptHost = &host;
                cfg.dasScriptName = StringView("start.das");
                cfg.dasScriptSource = StringView(
                    "options gen2\nrequire nova_runtime2d\n[export]\ndef on_step(var ctx: Runtime2DStepCtx) {\n"
                    " add_score(ctx, 3)\n}\n");
            }
#endif
            auto init = app.Initialize(cfg);
            R2D_CHECK(init.IsOk());
            if (init.IsErr()) {
                continue;
            }
            R2D_CHECK(app.StepFixedTicks(2u).IsOk());
            if (scenario == 0) {
                // P1-01: Oversized Resize failure must leave existing 640x360 offscreen target intact.
                R2D_CHECK(app.RenderFrame().IsOk());
                const rhi::TextureHandle origColor = app.ColorTexture();
                R2D_CHECK(origColor.IsValid());
                auto bad = app.Resize(8192u, 360u);
                R2D_CHECK(bad.IsErr());
                R2D_CHECK(app.ColorTexture() == origColor);
                R2D_CHECK(app.Renderer()->Width() == 640u && app.Renderer()->Height() == 360u);
                auto retry = app.Resize(640u, 360u);
                auto render = app.RenderFrame();
                auto resizeNew = app.Resize(641u, 360u);
                auto next = app.RenderFrame();
                auto postStep = app.StepFixedTicks(2u);
                R2D_CHECK(bad.IsErr() && retry.IsOk() && render.IsOk() && resizeNew.IsOk() && next.IsOk() &&
                          postStep.IsOk());
                printf("  AUDIT resize oversized_ok=%d restore_ok=%d draw_ok=%d other_size_ok=%d next_draw_ok=%d\n",
                       bad.IsOk(), retry.IsOk(), render.IsOk(), resizeNew.IsOk(), next.IsOk());
            } else if (scenario == 1) {
                // P0-01: Transactional ApplyWorldSnapshot (legacy v1, duplicate UUID, bad camera, bad locale -> zero pollution).
                auto old = app.ExportWorldSnapshot();
                R2D_CHECK(old.schemaVersion == kWorldSnapshotSchemaVersion);
                const uint64_t hashBefore = app.ComputeWorldStateHash();

                // ADR-0020 Contract 2: legacy v1 snapshots MUST be rejected with VersionMismatch and zero pollution.
                auto legacyV1 = old;
                legacyV1.schemaVersion = 1u;
                legacyV1.score = 444;
                auto applyV1 = app.ApplyWorldSnapshot(legacyV1);
                R2D_CHECK(applyV1.IsErr() && applyV1.Code() == ErrorCode::VersionMismatch);
                R2D_CHECK(app.Snapshot().score == old.score);
                R2D_CHECK(app.ComputeWorldStateHash() == hashBefore);

                auto bad = old;
                bad.actorCount = 2u;
                bad.actors[1] = bad.actors[0];
                bad.score = 987;
                auto apply = app.ApplyWorldSnapshot(bad);
                auto after = app.ExportWorldSnapshot();
                R2D_CHECK(apply.IsErr());
                R2D_CHECK(after.score == old.score);
                R2D_CHECK(after.actorCount == old.actorCount);
                R2D_CHECK(app.ComputeWorldStateHash() == hashBefore);

                // Additional bad snapshot checks: invalid zoom & unknown locale must also leave world untouched.
                auto badCam = old;
                badCam.cameraZoom = -2.0f;
                badCam.score = 555;
                R2D_CHECK(app.ApplyWorldSnapshot(badCam).IsErr());
                R2D_CHECK(app.Snapshot().score == old.score);

                auto badLoc = old;
                memcpy(badLoc.activeLocale, "xx-INVALID", 11u);
                badLoc.score = 666;
                R2D_CHECK(app.ApplyWorldSnapshot(badLoc).IsErr());
                R2D_CHECK(app.Snapshot().score == old.score);
                R2D_CHECK(strcmp(app.Snapshot().activeLocale, old.activeLocale) == 0);

                // Post-failure recovery: valid re-apply, render, and stepping must succeed cleanly.
                auto recover = app.ApplyWorldSnapshot(old);
                R2D_CHECK(recover.IsOk());
                R2D_CHECK(app.RenderFrame().IsOk());
                R2D_CHECK(app.StepFixedTicks(2u).IsOk());
                R2D_CHECK(app.Snapshot().simTick == old.simTick + 2u);
                printf("  AUDIT snapshot before=%d apply_ok=%d after=%d old_reapply=%d final=%d\n", old.score,
                       apply.IsOk(), after.score, recover.IsOk(), app.Snapshot().score);
            } else if (scenario == 2) {
                // P1-02: Pause input isolation + Release Latch until physical release and fresh press.
                auto pumpNullGpu = [&]() noexcept {
                    dev.Value()->CompleteSubmissionsUpTo(dev.Value()->LastSubmittedToken().value);
                };
                pumpNullGpu();
                app.SetPaused(true);
                R2D_CHECK(app.AdvanceFrame(0.02).IsOk());
                pumpNullGpu();
                const float before = app.Snapshot().primaryActorX;
                auto key = app.FeedKey(KeyD, true, false, 50000u);
                R2D_CHECK(app.AdvanceFrame(0.02).IsOk());
                pumpNullGpu();
                const float during = app.Snapshot().primaryActorX;
                app.SetPaused(false);
                // First realtime frame after resume resets baseline (Scene §4.2); second frame steps while KeyD stays latched.
                R2D_CHECK(app.AdvanceFrame(0.05).IsOk());
                pumpNullGpu();
                R2D_CHECK(app.AdvanceFrame(0.05).IsOk());
                pumpNullGpu();
                const float afterResumeHeld = app.Snapshot().primaryActorX;
                R2D_CHECK(key.IsOk() && before == during && afterResumeHeld == before);

                // Release KeyD, then press freshly -> MUST now move cleanly!
                R2D_CHECK(app.FeedKey(KeyD, false, false, 60000u).IsOk());
                R2D_CHECK(app.AdvanceFrame(0.02).IsOk());
                pumpNullGpu();
                R2D_CHECK(app.Snapshot().primaryActorX == before);
                R2D_CHECK(app.FeedKey(KeyD, true, false, 70000u).IsOk());
                R2D_CHECK(app.AdvanceFrame(0.05).IsOk());
                pumpNullGpu();
                R2D_CHECK(app.Snapshot().primaryActorX > before + 2.0f);

                // Key held BEFORE pause must also be canceled and latched across pause/resume.
                const float beforePause2 = app.Snapshot().primaryActorX;
                app.SetPaused(true);
                R2D_CHECK(app.AdvanceFrame(0.02).IsOk());
                pumpNullGpu();
                app.SetPaused(false);
                R2D_CHECK(app.AdvanceFrame(0.05).IsOk());
                pumpNullGpu();
                R2D_CHECK(app.AdvanceFrame(0.05).IsOk());
                pumpNullGpu();
                R2D_CHECK(app.Snapshot().primaryActorX == beforePause2);
                printf("  AUDIT pause key_ok=%d before=%.2f during=%.2f after=%.2f repush=%.2f\n", key.IsOk(), before,
                       during, afterResumeHeld, beforePause2);
            } else if (scenario == 3) {
#if defined(NOVA_RUNTIME2D_HAS_DASCRIPT) && (NOVA_RUNTIME2D_HAS_DASCRIPT == 1)
                // P0-02: LoadLevel / Restart transactional rollback on scriptHost->Reset() error.
                auto load = host.TryReload(
                    StringView("badreset.das"),
                    StringView("options gen2\nrequire nova_runtime2d\n[export]\ndef on_reset(var ctx: Runtime2DStepCtx) {\n"
                               " panic(\"reset_failure\")\n}\n[export]\ndef on_step(var ctx: Runtime2DStepCtx) {\n"
                               " add_score(ctx, 3)\n}\n"));
                auto direct = host.Reset();
                auto before = app.Snapshot();
                auto ret = app.LoadLevel(3u, StringView("level3"));
                auto after = app.Snapshot();
                R2D_CHECK(load.IsOk() && direct.IsErr() && ret.IsErr());
                R2D_CHECK(before.levelId == after.levelId && before.score == after.score &&
                          strcmp(before.sceneName, after.sceneName) == 0 && after.worldStateHash == before.worldStateHash);
                R2D_CHECK(after.diagLogEmitted > before.diagLogEmitted);
                // Restart() must also fail cleanly without clearing score!
                auto restartRet = app.Restart();
                R2D_CHECK(restartRet.IsErr() && app.Snapshot().score == before.score);
                // Subsequent valid step must continue working cleanly (+3 score).
                R2D_CHECK(app.StepFixedTicks(1u).IsOk());
                R2D_CHECK(app.Snapshot().score == before.score + 3);
                printf("  AUDIT reset reload_ok=%d direct_reset_ok=%d loadlevel_ok=%d level=%u->%u score=%d->%d\n",
                       load.IsOk(), direct.IsOk(), ret.IsOk(), before.levelId, after.levelId, before.score,
                       after.score);
#endif
            } else {
#if defined(NOVA_RUNTIME2D_HAS_DASCRIPT) && (NOVA_RUNTIME2D_HAS_DASCRIPT == 1)
                // P0-03: First-error-stops fixed step & strict kernelTick == simTick lockstep.
                auto load = host.TryReload(
                    StringView("badstep.das"),
                    StringView("options gen2\nrequire nova_runtime2d\n[export]\ndef on_step(var ctx: Runtime2DStepCtx) {\n"
                               " panic(\"step_failure\")\n}\n"));
                auto before = app.Snapshot();
                auto ret = app.StepFixedTicks(3u);
                auto after = app.Snapshot();
                R2D_CHECK(load.IsOk() && ret.IsErr());
                R2D_CHECK(after.kernelTick - before.kernelTick == after.simTick - before.simTick);
                R2D_CHECK(after.kernelTick == before.kernelTick && after.simTick == before.simTick);

                // Recover by reloading a valid script -> next StepFixedTicks(2u) advances both ticks by +2.
                auto fixLoad = host.TryReload(
                    StringView("goodstep.das"),
                    StringView("options gen2\nrequire nova_runtime2d\n[export]\ndef on_step(var ctx: Runtime2DStepCtx) {\n"
                               " add_score(ctx, 4)\n}\n"));
                R2D_CHECK(fixLoad.IsOk());
                R2D_CHECK(app.StepFixedTicks(2u).IsOk());
                auto recovered = app.Snapshot();
                R2D_CHECK(recovered.kernelTick == before.kernelTick + 2u);
                R2D_CHECK(recovered.simTick == before.simTick + 2u);
                R2D_CHECK(recovered.score == before.score + 8);
                printf("  AUDIT step reload_ok=%d step_ok=%d kernel=%llu->%llu sim=%llu->%llu rec=%llu/%llu\n",
                       load.IsOk(), ret.IsOk(), static_cast<unsigned long long>(before.kernelTick),
                       static_cast<unsigned long long>(after.kernelTick),
                       static_cast<unsigned long long>(before.simTick), static_cast<unsigned long long>(after.simTick),
                       static_cast<unsigned long long>(recovered.kernelTick),
                       static_cast<unsigned long long>(recovered.simTick));
#endif
            }
            app.Shutdown();
        }
        R2D_CHECK(heap.ActiveCount() == 0u && heap.ActiveBytes() == 0u && heap.InvalidDeallocationCount() == 0u);
    }
}

// ============================================================================
// Test 8: SimulationMode::ScriptDriven + Data-Driven VFX JSON + UiWindowStack
// ============================================================================
void TestScriptDrivenModeAndDataSubsystems() noexcept {
    printf("[Test 8] SimulationMode::ScriptDriven + VFX JSON loader + UiWindowStack modal barrier...\n");
    static const char* kVfxJson = R"JSON({
      "schema": 1,
      "name": "spark_burst",
      "emitterId": 303,
      "maxParticles": 32,
      "localSpace": false,
      "simMode": "cpu_only",
      "dimensionMode": 2,
      "seed": 424242,
      "streamId": 3,
      "attributes": ["position", "velocity", "color", "age", "lifetime", "size", "rotation", "sub_uv"],
      "spawnRate": 90.0,
      "bursts": [ { "time": 0.0, "count": 6, "cycles": 1, "interval": 0.1 } ],
      "lifetimeMin": 0.2,
      "lifetimeMax": 0.4,
      "initShape": { "kind": "circle", "radius": 4.0 },
      "velocityMin": [-12.0, -12.0, 0.0],
      "velocityMax": [12.0, 12.0, 0.0],
      "initialSizeMin": [6.0, 6.0],
      "initialSizeMax": [10.0, 10.0],
      "initialColor": "#FFE066FF",
      "defaultZDepth": 0.3,
      "outputs": [
        { "type": "canvas_quad", "canvasTarget": "world", "textureKey": "particle", "blendMode": "alpha" }
      ]
    })JSON";

    // Part A: Pure ScriptDriven mode (ZERO built-in +10/+5/patrol/pickup rules!)
    {
        HeapAllocator heap;
        AllocatorContext alloc = heap.Context();
        {
            auto devRes = MakeNullDevice(alloc);
            R2D_CHECK(devRes.IsOk());
            NullDevice& dev = *devRes.Value();

            Runtime2DApp app;
            ProjectConfig cfg{};
            cfg.allocator = alloc;
            cfg.device = &dev;
            cfg.gameId = StringView("script_driven_pure");
            cfg.enableUi = false;
            cfg.driverPolicy = DriverSelectionPolicy::LegacyCompatible;
            cfg.simulationMode = SimulationMode::ScriptDriven;
            R2D_CHECK(app.Initialize(cfg).Code() == ErrorCode::MissingDependency);
            R2D_CHECK(!app.IsInitialized());
            struct EmptyHost : IScriptHost2D {
                Result<void> LoadSource(StringView, StringView) noexcept override { return Result<void>::Success(); }
                Result<void> TryReload(StringView, StringView) noexcept override { return Result<void>::Success(); }
                Result<void> Step(const ScriptTickInput&, ScriptTickOutput& out) noexcept override {
                    ++ticks;
                    out = {};
                    return Result<void>::Success();
                }
                Result<void> ExportState(Span<ScriptFieldKV>, uint32_t& count) const noexcept override {
                    count = 0u;
                    return Result<void>::Success();
                }
                Result<void> ImportState(Span<const ScriptFieldKV>) noexcept override { return Result<void>::Success(); }
                Result<void> Reset() noexcept override { return Result<void>::Success(); }
                uint32_t CurrentVersion() const noexcept override { return 1u; }
                uint32_t BindingFailureCount() const noexcept override { return 0u; }
                uint32_t ticks = 0u;
            } host;
            cfg.scriptHost = &host;
            cfg.driverPolicy = DriverSelectionPolicy::ExplicitRequired;
            cfg.simulationModeExplicit = true;
            const auto emptyHostInit = app.Initialize(cfg);
            if (emptyHostInit.IsErr()) {
                const auto& err = emptyHostInit.GetError();
                printf("  EmptyHost init error code=%u pos=%u msg=%.*s\n", static_cast<unsigned>(err.code),
                       err.position, static_cast<int>(err.message.Size()), err.message.Data());
            }
            R2D_CHECK(emptyHostInit.IsOk());
            R2D_CHECK(app.ActiveSimulationMode() == SimulationMode::ScriptDriven);
            R2D_CHECK(app.Snapshot().simulationMode == SimulationMode::ScriptDriven);
            R2D_CHECK(app.Snapshot().activeActorCount == 0u);

            R2D_CHECK(app.FeedKey(KeyD, true, false, 10000u).IsOk());
            R2D_CHECK(app.FeedKey(KeyJ, true, false, 10100u).IsOk());
            R2D_CHECK(app.FeedKey(KeySpace, true, false, 10200u).IsOk());
            R2D_CHECK(app.StepFixedTicks(5u).IsOk());
            const RuntimeSnapshot s0 = app.Snapshot();
            R2D_CHECK(host.ticks == 5u);
            R2D_CHECK(s0.score == 0 && s0.levelProgress == 0 && s0.activeActorCount == 0u);
            R2D_CHECK(app.RenderFrame().IsOk());
            app.Shutdown();

            // Same committed tick, seed and actor fields. Compare each scale
            // axis independently and verify that a rejected destroy leaves the
            // original script handles readable on the next attempt.
            struct IdentityHost final : EmptyHost {
                ScriptEntityRef refs[2]{};
                uint32_t attempts = 0;
                bool retryMatched = false;
                ScriptTransform2D transform{};
                bool SupportsWorldContext() const noexcept override { return true; }
                Result<void> ResetWorld(IScriptWorldContext& world) noexcept override {
                    ScriptSpawnEntityDesc actor{};
                    actor.uuid = {1u, 1u};
                    actor.local = transform;
                    Result<void> parent = world.QueueSpawnEntity(actor);
                    if (!parent) {
                        return parent;
                    }
                    actor.parentUuid = actor.uuid;
                    actor.uuid.low = 2u;
                    actor.local = {};
                    actor.local.x = 5.0f;
                    return world.QueueSpawnEntity(actor);
                }
                Result<void> StepWorld(IScriptWorldContext& world) noexcept override {
                    for (uint32_t i = 0; i < 2u; ++i) {
                        const auto row = world.ReadEntityAt(i);
                        if (!row) {
                            return row.GetError();
                        }
                        if (attempts == 0u) {
                            refs[i] = row.Value().ref;
                        }
                        const auto saved = world.ReadEntity(refs[i]);
                        if (!saved || saved.Value().ref != row.Value().ref || saved.Value().uuid.low != i + 1u) {
                            return Result<void>::Failure(Error{ErrorCode::StaleLease, "C06", "changed identity"});
                        }
                    }
                    retryMatched = attempts++ == 1u;
                    return world.QueueDestroyEntity(refs[0]);
                }
            } identity;
            cfg.scriptHost = &identity;
            bool reject = true;
            cfg.postUpdatePluginContext = &reject;
            cfg.postUpdatePluginHook = [](void* state, uint64_t) noexcept -> Result<void> {
                if (*static_cast<bool*>(state)) {
                    return Result<void>::Failure(Error{ErrorCode::InternalError, "C06", "reject after destroy"});
                }
                return Result<void>::Success();
            };
            R2D_CHECK(app.Initialize(cfg).IsOk());
            R2D_CHECK(app.Snapshot().activeActorCount == 2u);
            const uint64_t baseline = app.ComputeWorldStateHash();
            R2D_CHECK(app.StepFixedTicks(1u).IsErr());
            R2D_CHECK(identity.attempts == 1u && app.Snapshot().activeActorCount == 2u);
            R2D_CHECK(app.ComputeWorldStateHash() == baseline);
            reject = false;
            R2D_CHECK(app.StepFixedTicks(1u).IsOk());
            R2D_CHECK(identity.retryMatched && app.Snapshot().activeActorCount == 0u);
            app.Shutdown();
            cfg.postUpdatePluginHook = nullptr;
            cfg.postUpdatePluginContext = nullptr;
            for (unsigned axis = 0; axis < 3; ++axis) {
                identity.transform.scaleX = axis == 0u ? 2.0f : 1.0f;
                identity.transform.scaleY = axis == 1u ? 2.0f : 1.0f;
                R2D_CHECK(app.Initialize(cfg).IsOk());
                R2D_CHECK((app.ComputeWorldStateHash() == baseline) == (axis == 2u));
                app.Shutdown();
            }

#if defined(NOVA_RUNTIME2D_HAS_UI) && NOVA_RUNTIME2D_HAS_UI
            // A touch can straddle the first fixed tick. Create the title once
            // during reset, then keep its document alive until a real restart.
            struct TitleHost final : EmptyHost {
                ScriptUiWindowCommandKind first = ScriptUiWindowCommandKind::PopTo;
                StringView target = "hud";
                bool SupportsWorldContext() const noexcept override { return true; }
                Result<void> ResetWorld(IScriptWorldContext& world) noexcept override {
                    ScriptUiWindowCommand back{};
                    back.kind = first;
                    back.windowId = target;
                    if (first == ScriptUiWindowCommandKind::Push) {
                        back.rmlAssetOrContent = "<rml><head/><body>duplicate</body></rml>";
                        back.isInlineRml = true;
                    }
                    const auto result = world.StageUiWindowCommand(back);
                    if (!result) return result;
                    ScriptUiWindowCommand title{};
                    title.kind = ScriptUiWindowCommandKind::Push;
                    title.layerMode = UiLayerMode::Exclusive;
                    title.windowId = "title";
                    title.rmlAssetOrContent = "<rml><head><title>Start</title></head><body>Play</body></rml>";
                    title.isInlineRml = true;
                    return world.StageUiWindowCommand(title);
                }
                Result<void> StepWorld(IScriptWorldContext&) noexcept override { return Result<void>::Success(); }
            } titleHost;
            {
                ProjectConfig boot = cfg;
                boot.enableUi = true;
                boot.scriptHost = &titleHost;
                R2D_CHECK(app.Initialize(boot).Code() == ErrorCode::NotFound);
                R2D_CHECK(!app.IsInitialized());
                boot.rmlOverrideUtf8 = "<rml><head><title>HUD</title></head><body>Score</body></rml>";
                titleHost.target = "unknown";
                R2D_CHECK(app.Initialize(boot).Code() == ErrorCode::NotFound);
                titleHost.target = "hud";
                titleHost.first = ScriptUiWindowCommandKind::Close;
                R2D_CHECK(app.Initialize(boot).Code() == ErrorCode::NotFound);
                titleHost.first = ScriptUiWindowCommandKind::Push;
                R2D_CHECK(app.Initialize(boot).Code() == ErrorCode::AlreadyExists);
                titleHost.first = ScriptUiWindowCommandKind::PopTo;
                const auto ready = app.Initialize(boot);
                R2D_CHECK(ready.IsOk());
                if (ready) {
                    uint64_t previous = 0u;
                    for (uint32_t run = 0u; run < 3u; ++run) {
                        if (run != 0u) R2D_CHECK(app.Restart().IsOk());
                        R2D_CHECK(app.UiWindowStackDepth() == 2u && app.TopUiWindowId() == "title");
                        R2D_CHECK(app.RenderFrame().IsOk());
                        dev.CompleteSubmissionsUpTo(dev.LastSubmittedToken().value);
                        const auto document = app.LastSubmittedUiLayout().documentVersion;
                        R2D_CHECK(document > previous);
                        R2D_CHECK(app.StepFixedTicks(1u).IsOk());
                        R2D_CHECK(app.RenderFrame().IsOk());
                        dev.CompleteSubmissionsUpTo(dev.LastSubmittedToken().value);
                        R2D_CHECK(app.LastSubmittedUiLayout().documentVersion == document);
                        R2D_CHECK(app.UiWindowStackDepth() == 2u && app.TopUiWindowId() == "title");
                        previous = document;
                    }
                    R2D_CHECK(app.CloseUiWindow("title").IsOk());
                    R2D_CHECK(app.TopUiWindowId() == "hud" && app.UiWindowStackDepth() == 1u);
                }
                app.Shutdown();
            }
#endif

            // Reproduce the interpreter transition from legacy to world ABI during LoadSource.
            struct DelayedWorldHost final : EmptyHost {
                bool loaded = false;
                bool openWindow = false;
                bool SupportsWorldContext() const noexcept override { return loaded; }
                uint32_t CurrentVersion() const noexcept override { return loaded ? 1u : 0u; }
                Result<void> LoadSource(StringView, StringView) noexcept override {
                    loaded = true;
                    return Result<void>::Success();
                }
                Result<void> ResetWorld(IScriptWorldContext& world) noexcept override {
                    ScriptSpawnEntityDesc actor{};
                    actor.uuid = {1u, 1u};
                    return world.QueueSpawnEntity(actor);
                }
                Result<void> StepWorld(IScriptWorldContext& world) noexcept override {
                    if (!openWindow) {
                        return Result<void>::Success();
                    }
                    ScriptUiWindowCommand command{};
                    command.windowId = "project_overlay";
                    command.rmlAssetOrContent = "ui/extra.rml";
                    command.styleAssetOrContent = "ui/extra.rcss";
                    return world.StageUiWindowCommand(command);
                }
            } delayed;
            cfg.scriptHost = &delayed;
            cfg.dasScriptSource = "world";
            cfg.enableUi = true;
            R2D_CHECK(!delayed.SupportsWorldContext());
            R2D_CHECK(app.Initialize(cfg).IsOk());
            R2D_CHECK(delayed.SupportsWorldContext());
            R2D_CHECK(app.Snapshot().activeActorCount == 1u);
#if defined(NOVA_RUNTIME2D_HAS_UI) && NOVA_RUNTIME2D_HAS_UI
            R2D_CHECK(app.RegisterProjectUiFile("ui/extra.rcss", "#detail { width: 64px; }").IsOk());
            char extraRml[] = "<rml><head><link type=\"text/rcss\" href=\"extra.rcss\"/></head>"
                              "<body><div id=\"detail\">Extra</div></body></rml>";
            R2D_CHECK(app.RegisterProjectUiFile("ui/extra.rml", extraRml).IsOk());
            extraRml[0] = '\0';
            delayed.openWindow = true;
            R2D_CHECK(app.StepFixedTicks(1u).IsOk());
            R2D_CHECK(app.TopUiWindowId() == "project_overlay");
            R2D_CHECK(app.RenderFrame().IsOk());
            dev.CompleteSubmissionsUpTo(dev.LastSubmittedToken().value);
            const auto firstLayout = app.LastSubmittedUiLayout();
            printf("first presentation layout=%llu document=%llu\n",
                   static_cast<unsigned long long>(firstLayout.layoutRevision),
                   static_cast<unsigned long long>(firstLayout.documentVersion));
            R2D_CHECK(firstLayout.documentVersion != 0u && firstLayout.layoutRevision != 0u);
            R2D_CHECK(app.LastSubmissionToken().IsValid());
            R2D_CHECK(app.CloseUiWindow("project_overlay").IsOk());
            // Only the next successful presentation may change the submitted document.
            R2D_CHECK(app.LastSubmittedUiLayout().documentVersion == firstLayout.documentVersion);
            R2D_CHECK(app.Restart().IsOk());
            R2D_CHECK(!app.LastSubmissionToken().IsValid());
            R2D_CHECK(app.LastSubmittedUiLayout().documentVersion == 0u);
            R2D_CHECK(app.StepFixedTicks(1u).IsOk());
            R2D_CHECK(app.TopUiWindowId() == "project_overlay");
            R2D_CHECK(app.RenderFrame().IsOk());
            dev.CompleteSubmissionsUpTo(dev.LastSubmittedToken().value);
            const auto secondLayout = app.LastSubmittedUiLayout();
            printf("second presentation layout=%llu document=%llu\n",
                   static_cast<unsigned long long>(secondLayout.layoutRevision),
                   static_cast<unsigned long long>(secondLayout.documentVersion));
            R2D_CHECK(secondLayout.documentVersion > firstLayout.documentVersion && secondLayout.layoutRevision != 0u);
            R2D_CHECK(app.CloseUiWindow("project_overlay").IsOk());
#else
            R2D_CHECK(app.RegisterProjectUiFile("ui/extra.rcss", "body{}").Code() == ErrorCode::UnsupportedPlatform);
            const auto key = app.ActiveWorldKey();
            const auto hash = app.ComputeWorldStateHash();
            delayed.openWindow = true;
            R2D_CHECK(app.StepFixedTicks(1u).Code() == ErrorCode::UnsupportedPlatform);
            R2D_CHECK(app.ActiveWorldKey() == key && app.ComputeWorldStateHash() == hash);
            R2D_CHECK(app.PendingUiActionCount() == 0u && app.TopUiWindowId().IsEmpty());
            delayed.openWindow = false;
            app.ClearLastError();
            R2D_CHECK(app.StepFixedTicks(1u).IsOk());
            R2D_CHECK(app.Restart().IsOk() && app.ActiveWorldKey() != key);
            R2D_CHECK(app.StepFixedTicks(1u).IsOk() && app.Snapshot().activeActorCount == 1u);
#endif
            dev.CompleteSubmissionsUpTo(dev.LastSubmittedToken().value);
            app.OnDeviceLost();
            R2D_CHECK(app.LastSubmittedUiLayout().layoutRevision == 0u && !app.LastSubmissionToken().IsValid());
            auto replacement = MakeNullDevice(alloc);
            R2D_CHECK(replacement.IsOk());
            if (replacement.IsOk()) {
                R2D_CHECK(app.RebindDevice(replacement.Value().Get()).IsOk());
                R2D_CHECK(app.RenderFrame().IsOk());
                replacement.Value()->CompleteSubmissionsUpTo(replacement.Value()->LastSubmittedToken().value);
                R2D_CHECK(app.StepFixedTicks(1u).IsOk());
#if defined(NOVA_RUNTIME2D_HAS_UI) && NOVA_RUNTIME2D_HAS_UI
                R2D_CHECK(app.TopUiWindowId() == "project_overlay");
#else
                R2D_CHECK(app.TopUiWindowId().IsEmpty() && app.UiWindowStackDepth() == 0u);
                R2D_CHECK(app.Snapshot().activeActorCount == 1u);
#endif
            }
            app.Shutdown();
            // Disabling the runtime stack also rejects visual operations in a
            // UI-capable binary. Only an explicit headless replay can omit them.
            cfg.enableUi = false;
            for (uint32_t replay = 0u; replay < 2u; ++replay) {
                DelayedWorldHost visual;
                cfg.scriptHost = &visual;
                cfg.headless = replay != 0u;
                R2D_CHECK(app.Initialize(cfg).IsOk());
                if (!app.IsInitialized()) break;
                const auto beforeVisual = app.Snapshot();
                visual.openWindow = true;
                const auto visualStep = app.StepFixedTicks(1u);
                if (cfg.headless) {
                    R2D_CHECK(visualStep.IsOk());
                } else {
                    R2D_CHECK(visualStep.Code() == ErrorCode::UnsupportedPlatform);
                    R2D_CHECK(app.ComputeWorldStateHash() == beforeVisual.worldStateHash);
                    R2D_CHECK(app.CommittedStepCount() == 0u);
                    visual.openWindow = false;
                    app.ClearLastError();
                    R2D_CHECK(app.StepFixedTicks(1u).IsOk());
                }
                R2D_CHECK(app.CommittedStepCount() == 1u && app.Snapshot().simTick == beforeVisual.simTick + 1u);
                R2D_CHECK(app.Snapshot().activeActorCount == 1u && app.UiWindowStackDepth() == 0u);
                app.Shutdown();
                dev.CompleteAllSubmissions();
            }
        }
        R2D_CHECK(heap.ActiveCount() == 0u && heap.ActiveBytes() == 0u && heap.InvalidDeallocationCount() == 0u);
    }

#if defined(NOVA_RUNTIME2D_HAS_DASCRIPT) && (NOVA_RUNTIME2D_HAS_DASCRIPT == 1)
    // Part B: ScriptDriven mode with .das script -> ONLY script rules execute (no sandbox +10/+5 leakage!)
    {
        HeapAllocator heap;
        AllocatorContext alloc = heap.Context();
        {
            auto devRes = MakeNullDevice(alloc);
            R2D_CHECK(devRes.IsOk());
            NullDevice& dev = *devRes.Value();

            DasScriptHost2D host;
            R2D_CHECK(host.Initialize(alloc).IsOk());

            Runtime2DApp app;
            ProjectConfig cfg{};
            cfg.allocator = alloc;
            cfg.device = &dev;
            cfg.gameId = StringView("script_driven_das");
            cfg.enableUi = false;
            cfg.simulationMode = SimulationMode::ScriptDriven;
            cfg.scriptHost = &host;
            cfg.dasScriptName = StringView("rules_only.das");
            cfg.dasScriptSource = StringView(
                "options gen2\nrequire nova_runtime2d\n[export]\ndef on_step(var ctx: Runtime2DStepCtx) {\n"
                "  if (primary_pressed(ctx)) { add_score(ctx, 7); add_progress(ctx, 3); }\n"
                "}\n");
            R2D_CHECK(app.Initialize(cfg).IsOk());
            R2D_CHECK(app.FeedKey(KeyJ, true, false, 10000u).IsOk());
            R2D_CHECK(app.StepFixedTicks(1u).IsOk());
            const RuntimeSnapshot s = app.Snapshot();
            R2D_CHECK(s.score == 7 && s.levelProgress == 3 && s.activeActorCount == 0u);
            app.Shutdown();
        }
        R2D_CHECK(heap.ActiveCount() == 0u && heap.ActiveBytes() == 0u && heap.InvalidDeallocationCount() == 0u);
    }
#endif

    // Part C: Data-driven VFX JSON (including bad JSON rollback) + UiWindowStack modal barrier
    {
        HeapAllocator heap;
        AllocatorContext alloc = heap.Context();
        {
            auto devRes = MakeNullDevice(alloc);
            R2D_CHECK(devRes.IsOk());
            NullDevice& dev = *devRes.Value();

            Runtime2DApp app;
            ProjectConfig cfg{};
            cfg.allocator = alloc;
            cfg.device = &dev;
            cfg.gameId = StringView("data_subsystems_test");
            test::UseArena(cfg);
            cfg.enableUi = true;
            R2D_CHECK(app.Initialize(cfg).IsOk());

            // 1. VFX emitter JSON load + bad JSON transactional rollback
            R2D_CHECK(app.LoadVfxEmitterJson(StringView(kVfxJson)).IsOk());
            const uint64_t vfxHash = app.ActiveVfxEmitterHash();
            R2D_CHECK(vfxHash != 0u);
            R2D_CHECK(app.ActiveVfxEmitterName() == StringView("spark_burst"));
            R2D_CHECK(app.Snapshot().vfxEmitterHash == vfxHash);
            R2D_CHECK(app.LoadVfxEmitterJson(StringView("{broken_vfx")).IsErr());
            R2D_CHECK(app.LoadVfxEmitterJson(StringView("{\"name\":\"bad\",\"maxParticles\":-5}")).IsErr());
            R2D_CHECK(app.ActiveVfxEmitterHash() == vfxHash);
            R2D_CHECK(app.ActiveVfxEmitterName() == StringView("spark_burst"));
            R2D_CHECK(app.StepFixedTicks(4u).IsOk());
            dev.CompleteSubmissionsUpTo(dev.LastSubmittedToken().value);
            R2D_CHECK(app.Snapshot().vfxAliveParticles > 0u);
            R2D_CHECK(app.RenderFrame().IsOk());
            dev.CompleteSubmissionsUpTo(dev.LastSubmittedToken().value);

            // The last binding may fail after the new instance was spawned.
            // Repeated rejection must not orphan an instance or erase the previous particles.
            const auto liveStats = app.LastVfxRenderStats();
            const auto liveParticles = app.Snapshot().vfxAliveParticles;
            const auto liveSteps = app.Snapshot().vfxStepCount;
            const auto liveHash = app.ComputeWorldStateHash();
            for (uint32_t attempt = 0u; attempt < 24u; ++attempt) {
                app.SetVfxRebuildFaultForTest(true);
                R2D_CHECK(app.LoadVfxEmitterJson(StringView(kVfxJson)).Code() == ErrorCode::InternalError);
                R2D_CHECK(app.ActiveVfxEmitterHash() == vfxHash && app.ComputeWorldStateHash() == liveHash);
                R2D_CHECK(app.LastVfxRenderStats().activeDeviceGeneration == liveStats.activeDeviceGeneration);
                R2D_CHECK(app.Snapshot().vfxAliveParticles == liveParticles && app.Snapshot().vfxStepCount == liveSteps);
            }
            R2D_CHECK(app.RenderFrame().IsOk());
            dev.CompleteSubmissionsUpTo(dev.LastSubmittedToken().value);
            R2D_CHECK(app.LastVfxRenderStats().particlesTraversed > 0u);
            R2D_CHECK(app.LoadVfxEmitterJson(StringView(kVfxJson)).IsOk());
            R2D_CHECK(app.LastVfxRenderStats().activeDeviceGeneration == liveStats.activeDeviceGeneration + 1u);

            // 3. UiWindowStack push / pop / depth + modal gameplay input blocking + Release Latch
#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
            static const char* kOverlayRml =
                "<rml><head><title>Overlay</title></head>"
                "<body style=\"position:absolute;left:10px;top:10px;width:120px;height:40px;\">"
                "<div id=\"toast\">Toast</div></body></rml>";
            static const char* kModalRml =
                "<rml><head><title>Modal</title></head>"
                "<body style=\"position:absolute;left:0px;top:0px;width:640px;height:384px;\">"
                "<button id=\"ok_btn\">OK</button></body></rml>";

            // The persistent HUD now occupies the base slot in the single window stack.
            R2D_CHECK(app.UiWindowStackDepth() == 1u && !app.HasActiveModalUiWindow());
            R2D_CHECK(app.TopUiWindowId() == StringView("hud"));
            R2D_CHECK(app.PushUiWindow(StringView("hud_toast"), StringView(kOverlayRml), UiLayerMode::Overlay).IsOk());
            R2D_CHECK(app.UiWindowStackDepth() == 2u && !app.HasActiveModalUiWindow());
            R2D_CHECK(app.TopUiWindowId() == StringView("hud_toast"));

            R2D_CHECK(app.PushUiWindow(StringView("pause_modal"), StringView(kModalRml), UiLayerMode::Modal).IsOk());
            R2D_CHECK(app.UiWindowStackDepth() == 3u && app.HasActiveModalUiWindow());
            R2D_CHECK(app.TopUiWindowId() == StringView("pause_modal"));
            R2D_CHECK(app.Snapshot().uiWindowStackDepth == 3u && app.Snapshot().uiModalActive);

            // Neither a secondary press nor its cancellation release may
            // activate a modal control or close the backdrop.
            R2D_CHECK(app.FeedPointerButton(MouseRight, true, 600.0f, 350.0f, 8u, 99000u).IsOk());
            R2D_CHECK(app.FeedPointerButton(MouseRight, false, 600.0f, 350.0f, 8u, 99100u).IsOk());
            R2D_CHECK(app.UiWindowStackDepth() == 3u && app.HasActiveModalUiWindow());

            // While modal window is open, gameplay keys (KeyD / KeyJ) MUST NOT move actor or increment score!
            const float xBeforeModal = app.Snapshot().primaryActorX;
            const int32_t scoreBeforeModal = app.Snapshot().score;
            R2D_CHECK(app.FeedKey(KeyD, true, false, 100000u).IsOk());
            R2D_CHECK(app.FeedKey(KeyJ, true, false, 100100u).IsOk());
            R2D_CHECK(app.StepFixedTicks(5u).IsOk());
            dev.CompleteSubmissionsUpTo(dev.LastSubmittedToken().value);
            R2D_CHECK(app.Snapshot().primaryActorX == xBeforeModal);
            R2D_CHECK(app.Snapshot().score == scoreBeforeModal);

            // Pop modal: still-held KeyD stays latched until released and pressed again!
            R2D_CHECK(app.PopUiWindow().IsOk());
            R2D_CHECK(app.UiWindowStackDepth() == 2u && !app.HasActiveModalUiWindow());
            R2D_CHECK(app.StepFixedTicks(3u).IsOk());
            dev.CompleteSubmissionsUpTo(dev.LastSubmittedToken().value);
            R2D_CHECK(app.Snapshot().primaryActorX == xBeforeModal);

            R2D_CHECK(app.FeedKey(KeyD, false, false, 110000u).IsOk());
            R2D_CHECK(app.FeedKey(KeyJ, false, false, 110100u).IsOk());
            R2D_CHECK(app.StepFixedTicks(1u).IsOk());
            dev.CompleteSubmissionsUpTo(dev.LastSubmittedToken().value);
            R2D_CHECK(app.FeedKey(KeyD, true, false, 120000u).IsOk());
            R2D_CHECK(app.StepFixedTicks(5u).IsOk());
            dev.CompleteSubmissionsUpTo(dev.LastSubmittedToken().value);
            R2D_CHECK(app.Snapshot().primaryActorX > xBeforeModal + 5.0f);

            R2D_CHECK(app.PopUiWindow().IsOk());
            R2D_CHECK(app.UiWindowStackDepth() == 1u);
            R2D_CHECK(app.TopUiWindowId() == StringView("hud"));
            R2D_CHECK(app.PopUiWindow().IsOk());
            R2D_CHECK(app.UiWindowStackDepth() == 0u && app.TopUiWindowId().IsEmpty());
            R2D_CHECK(app.PopUiWindow().Code() == ErrorCode::NotFound);
            R2D_CHECK(app.RenderFrame().IsOk());
            R2D_CHECK(app.LastSubmittedUiLayout().documentVersion == 0u);
            R2D_CHECK(app.LastSubmittedUiLayout().layoutRevision == 0u);
            dev.CompleteSubmissionsUpTo(dev.LastSubmittedToken().value);
#endif
            app.Shutdown();
        }
        R2D_CHECK(heap.ActiveCount() == 0u && heap.ActiveBytes() == 0u && heap.InvalidDeallocationCount() == 0u);
    }
}

// ============================================================================
#if defined(NOVA_RUNTIME2D_HAS_UI) && NOVA_RUNTIME2D_HAS_UI
// Keep the old device alive as a sentinel after its lease ends, so a stale
// access is a deterministic failure even without a memory sanitizer.
class DetachDevice final : public DeviceBase {
public:
    explicit DetachDevice(AllocatorContext alloc) noexcept
        : DeviceBase(alloc, DeviceCaps{BackendType::Null}, DeviceDesc{}) {}

    bool expired = false;
    bool failWait = false;
    mutable uint32_t staleAccesses = 0u;
    uint32_t rejectedWaits = 0u;

    bool IsLost() const noexcept override {
        if (expired) {
            ++staleAccesses;
        }
        return DeviceBase::IsLost();
    }
    uint32_t GetEpoch() const noexcept override {
        if (expired) {
            ++staleAccesses;
        }
        return DeviceBase::GetEpoch();
    }
    Result<void> WaitIdle() override {
        if (expired) {
            ++staleAccesses;
        }
        if (failWait) {
            ++rejectedWaits;
            return Error{ErrorCode::DeviceLost, "REC-13", "injected wait failure"};
        }
        return DeviceBase::WaitIdle();
    }
};

void TestUiGlyphFrameRecovery() noexcept {
    // Each 512px atlas page fits one of these bitmaps. A two-glyph
    // replacement can proceed after retirement. Three can never fit.
    struct LargeGlyphs final : ui::IGlyphRasterizer {
        ui::DesktopGlyphRasterizer scalar;
        ui::GlyphRasterizerBackend BackendKind() const noexcept override { return scalar.BackendKind(); }
        ui::FontFaceMetrics QueryFaceMetrics(StringView family, uint16_t size, uint16_t weight, float scale) const noexcept override {
            return scalar.QueryFaceMetrics(family, size, weight, scale);
        }
        bool RasterizeGlyph(const ui::GlyphRasterizeRequest& req, Span<uint8_t> pixels, ui::RasterizedGlyphInfo& out) noexcept override {
            if (req.codepoint < 0x4e00u || req.codepoint > 0x9fffu) return scalar.RasterizeGlyph(req, pixels, out);
            out = {};
            out.found = true;
            out.advancePx = 20;
            out.bitmapWidth = out.bitmapHeight = 272;
            out.bearingY = 18;
            if (pixels.Size() < 272u * 272u) {
                out.hostFailed = true;
                return false;
            }
            memset(pixels.Data(), 255, 272u * 272u);
            return true;
        }
    } glyphs;
    struct FenceHost final : IScriptHost2D {
        uint32_t ticks = 0;
        bool hard = false;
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
        uint64_t BoundTypeGuid() const noexcept override { return UINT64_C(0x7f15000000000101); }
        bool SupportsWorldContext() const noexcept override { return true; }
        Result<void> ResetWorld(IScriptWorldContext& world) noexcept override {
            return world.StageUiBindText("panel", "message", "春夏");
        }
        Result<void> StepWorld(IScriptWorldContext& world) noexcept override {
            ++ticks;
            const auto write = world.WriteFieldI64(BoundTypeGuid(), 1u, ticks);
            if (write.IsErr()) return write;
            return world.StageUiBindText("panel", "message", hard ? "秋冬云" : "秋冬");
        }
    };
    HeapAllocator heap;
    for (bool hard : {false, true}) {
        DeviceDesc desc{};
        desc.backend = BackendType::Null;
        auto result = NullDevice::Create(heap.Context(), desc);
        R2D_CHECK(result.IsOk());
        if (!result) return;
        auto& dev = *result.Value();
        FenceHost host;
        host.hard = hard;
        ProjectConfig cfg{};
        cfg.allocator = heap.Context();
        cfg.device = &dev;
        cfg.workerThreadCount = 0u;
        cfg.scriptHost = &host;
        cfg.gameId = "glyph_fence";
        cfg.dasScriptSource = "world";
        cfg.driverPolicy = DriverSelectionPolicy::ExplicitRequired;
        cfg.simulationMode = SimulationMode::ScriptDriven;
        cfg.simulationModeExplicit = true;
        cfg.glyphRasterizer = &glyphs;
        cfg.rmlOverrideUtf8 = "<rml><head><style>body{font-family:NovaCJK;font-size:20px;}</style></head>"
                              "<body data-model='panel'><div>{{ message }}</div></body></rml>";
        Runtime2DApp app;
        const auto init = app.Initialize(cfg);
        R2D_CHECK(init.IsOk());
        if (!init) return;
        R2D_CHECK(app.AdvanceFrameWithResult(0.0) == RuntimeFrameResultCode::Presented);
        const auto token = app.LastSubmissionToken();
        const auto start = app.Snapshot();
        const auto first = app.LastFrameResult();
        R2D_CHECK(token.IsValid() && !dev.IsComplete(token));
        R2D_CHECK(start.simTick == 0u && start.uiDrawCommands > 0u);
        if (hard) dev.CompleteAllSubmissions();
        R2D_CHECK(app.FeedKey(KeyD, true, false, 1000u).IsOk());
        const auto state = app.AdvanceFrameWithResult(kDefaultFixedDt);
        const auto pending = app.LastFrameResult();
        const auto snap = app.Snapshot();
        R2D_CHECK(state == (hard ? RuntimeFrameResultCode::Failed : RuntimeFrameResultCode::FrameSlotBusy));
        R2D_CHECK(pending.code == state && pending.committedSteps == 1u && pending.simTick == 1u);
        R2D_CHECK(pending.firstErrorStage != 0u && pending.firstErrorStage == app.LastFrameReport().failedStage);
        R2D_CHECK(pending.worldKey == first.worldKey && pending.sessionId == first.sessionId);
        R2D_CHECK(!app.LastSubmissionToken().IsValid() && snap.uiDrawCommands == 0u);
        R2D_CHECK(app.LastSubmittedUiLayout().documentVersion == 0u && app.LastSubmittedUiLayout().layoutRevision == 0u);
        R2D_CHECK(snap.simTick == 1u && host.ticks == 1u && app.Input()->AnyActionHeld());
        R2D_CHECK(snap.worldStateHash != start.worldStateHash);
        if (hard) {
            R2D_CHECK(pending.firstError.code == ErrorCode::InvalidState && snap.hasFatalError);
            R2D_CHECK(app.RenderFrameWithResult() == RuntimeFrameResultCode::Failed);
            R2D_CHECK(!app.LastSubmissionToken().IsValid());
        } else {
            R2D_CHECK(!snap.hasFatalError && pending.firstError.code == ErrorCode::OutOfCapacity);
            R2D_CHECK(pending.firstError.sourceTag == StringView("UI.GlyphAtlas.InFlight"));
            R2D_CHECK(dev.LastSubmittedToken() == token && !dev.IsComplete(token));
            // Input arriving during the wait belongs to the next simulation step.
            R2D_CHECK(app.FeedKey(KeyD, false, false, 20000u).IsOk());
            for (unsigned attempt = 0u; attempt < 2u; ++attempt) {
                R2D_CHECK(app.RenderFrameWithResult() == RuntimeFrameResultCode::FrameSlotBusy);
                const auto wait = app.LastFrameResult();
                R2D_CHECK(wait.firstError.code == pending.firstError.code && wait.firstErrorStage == pending.firstErrorStage);
                R2D_CHECK(wait.firstError.sourceTag == pending.firstError.sourceTag);
                R2D_CHECK(wait.worldKey == pending.worldKey && wait.simTick == 1u && wait.committedSteps == 0u);
                R2D_CHECK(dev.LastSubmittedToken() == token && !dev.IsComplete(token));
                R2D_CHECK(!app.LastSubmissionToken().IsValid() && app.LastSubmittedUiLayout().documentVersion == 0u);
                R2D_CHECK(app.ComputeWorldStateHash() == snap.worldStateHash && app.Input()->AnyActionHeld());
            }
            dev.CompleteAllSubmissions();
            R2D_CHECK(app.RenderFrameWithResult() == RuntimeFrameResultCode::Presented);
            const auto recovered = app.LastFrameResult();
            R2D_CHECK(recovered.firstError.IsOk() && recovered.firstErrorStage == 0u && recovered.committedSteps == 0u);
            R2D_CHECK(recovered.simTick == pending.simTick && recovered.worldKey == pending.worldKey);
            R2D_CHECK(app.ComputeWorldStateHash() == snap.worldStateHash && host.ticks == 1u);
            R2D_CHECK(app.Input()->AnyActionHeld() && !app.Snapshot().hasFatalError);
            R2D_CHECK(app.Snapshot().uiDrawCommands > 0u && app.LastSubmittedUiLayout().documentVersion != 0u);
            R2D_CHECK(app.LastSubmissionToken().IsValid() && app.LastSubmissionToken().value > token.value);
            dev.CompleteAllSubmissions();
            R2D_CHECK(app.AdvanceFrameWithResult(kDefaultFixedDt) == RuntimeFrameResultCode::Presented);
            R2D_CHECK(!app.Input()->AnyActionHeld() && host.ticks == 2u && app.Snapshot().simTick == 2u);
        }
        dev.CompleteAllSubmissions();
        app.Shutdown();
        R2D_CHECK(dev.WaitIdle().IsOk() && dev.Stats().liveResources == 0u);
    }
    R2D_CHECK(heap.ActiveCount() == 0u && heap.InvalidDeallocationCount() == 0u);
}

void TestUiDeviceDetach() noexcept {
    TestUiGlyphFrameRecovery();
    HeapAllocator heap;
    const auto alloc = heap.Context();
    for (bool failWait : {false, true}) {
        for (bool recover : {false, true}) {
            auto old = MakeUnique<DetachDevice>(alloc, alloc);
            auto next = MakeUnique<DetachDevice>(alloc, alloc);
            R2D_CHECK(old && next);
            if (!old || !next) {
                return;
            }
            Runtime2DApp app;
            ProjectConfig cfg{};
            cfg.allocator = alloc;
            cfg.device = old.Get();
            cfg.workerThreadCount = 0u;
            test::UseArena(cfg);
            R2D_CHECK(app.Initialize(cfg).IsOk());
            R2D_CHECK(app.AdvanceFrameWithResult(1.0 / 60.0) == RuntimeFrameResultCode::Presented);
            R2D_CHECK(old->WaitIdle().IsOk());
            old->failWait = failWait;
            const uint64_t before = heap.TotalAllocationCount();
            app.OnDeviceLost();
            R2D_CHECK(heap.TotalAllocationCount() == before);
            R2D_CHECK(!failWait || old->rejectedWaits != 0u);
            old->expired = true;
            old->failWait = false;
            if (recover) {
                R2D_CHECK(app.RebindDevice(next.Get()).IsOk());
                R2D_CHECK(app.AdvanceFrameWithResult(1.0 / 60.0) == RuntimeFrameResultCode::Presented);
            }
            app.Shutdown();
            R2D_CHECK(old->staleAccesses == 0u);
        }
    }
    // Exercise the separate atlas wait while a real page upload is in flight.
    {
        auto old = MakeUnique<DetachDevice>(alloc, alloc);
        auto next = MakeUnique<DetachDevice>(alloc, alloc);
        auto atlas = MakeUnique<ui::DynamicGlyphAtlas>(alloc);
        R2D_CHECK(old && next && atlas);
        if (!old || !next || !atlas) {
            return;
        }
        R2D_CHECK(atlas->Initialize(alloc, ui::GlyphAtlasConfig{}, old.Get()).IsOk());
        SubmissionToken token{};
        R2D_CHECK(atlas->FlushDirtyUploads(&token).IsOk());
        R2D_CHECK(token.IsValid() && atlas->InFlightPageCount() != 0u);
        old->failWait = true;
        R2D_CHECK(atlas->RebindDevice(next.Get()).Code() == ErrorCode::DeviceLost);
        R2D_CHECK(atlas->RebindDevice(nullptr).IsOk());
        R2D_CHECK(old->rejectedWaits == 2u);
        old->expired = true;
        old->failWait = false;
        R2D_CHECK(atlas->RebindDevice(next.Get()).IsOk());
        atlas->Shutdown();
        R2D_CHECK(old->staleAccesses == 0u);
    }
    R2D_CHECK(heap.ActiveCount() == 0u && heap.InvalidDeallocationCount() == 0u);
}
#endif

// Test 9: GPU Device-Loss & RebindDevice Recovery (REC-13 / WIRE-04)
// ============================================================================
void TestDeviceLostAndRebindRecovery() noexcept {
    printf("[Test 9] OnDeviceLost() / RebindDevice() recovery (reject old submissions, preserve state, 0 leaks)...\n");
    static const char* kRecoveryVfxJson = R"JSON({
      "schema": 1,
      "name": "rebind_sparks",
      "emitterId": 404,
      "maxParticles": 24,
      "localSpace": false,
      "simMode": "cpu_only",
      "dimensionMode": 2,
      "seed": 777111,
      "streamId": 5,
      "attributes": ["position", "velocity", "color", "age", "lifetime", "size"],
      "spawnRate": 60.0,
      "bursts": [ { "time": 0.0, "count": 4, "cycles": 1, "interval": 0.1 } ],
      "lifetimeMin": 0.2,
      "lifetimeMax": 0.4,
      "initShape": { "kind": "circle", "radius": 4.0 },
      "velocityMin": [-10.0, -10.0, 0.0],
      "velocityMax": [10.0, 10.0, 0.0],
      "initialSizeMin": [6.0, 6.0],
      "initialSizeMax": [8.0, 8.0],
      "initialColor": "#80E0FFFF",
      "defaultZDepth": 0.3,
      "outputs": [
        { "type": "canvas_quad", "canvasTarget": "world", "textureKey": "particle", "blendMode": "alpha" }
      ]
    })JSON";

    // Part A: Full lose -> reject -> destroy old device -> rebind new device -> continue seamlessly.
    {
        HeapAllocator heap;
        AllocatorContext alloc = heap.Context();
        {
            auto dev1Res = MakeNullDevice(alloc);
            R2D_CHECK(dev1Res.IsOk());
            Unique<NullDevice> dev1 = std::move(dev1Res.Value());

            Runtime2DApp app;
            ProjectConfig cfg{};
            cfg.allocator = alloc;
            cfg.device = dev1.Get();
            cfg.gameId = StringView("device_lost_recovery");
            test::UseArena(cfg);
            cfg.initialLocale = StringView("zh-Hans");
            cfg.enableUi = true;
            R2D_CHECK(app.Initialize(cfg).IsOk());
            R2D_CHECK(!app.IsDeviceLost());

            R2D_CHECK(app.LoadExternalSpriteTextureFromPngBytes(
                             Span<const uint8_t>(kZlibPaethPng8x8, sizeof(kZlibPaethPng8x8)))
                          .IsOk());
            R2D_CHECK(app.LoadVfxEmitterJson(StringView(kRecoveryVfxJson)).IsOk());
            R2D_CHECK(app.SetLocale(StringView("en-US")).IsOk());
            R2D_CHECK(app.FeedKey(KeyD, true, false, 10000u).IsOk());
            R2D_CHECK(app.FeedKey(KeyJ, true, false, 10100u).IsOk());
            R2D_CHECK(app.StepFixedTicks(5u).IsOk());
            R2D_CHECK(app.RenderFrame().IsOk());
            dev1->CompleteSubmissionsUpTo(dev1->LastSubmittedToken().value);

            const RuntimeSnapshot beforeLost = app.Snapshot();
            const uint64_t hashBeforeLost = app.ComputeWorldStateHash();
            R2D_CHECK(beforeLost.simTick == 5u && beforeLost.score >= 10);
            R2D_CHECK(beforeLost.externalSpriteLoaded && beforeLost.spriteTextureWidth == 8u &&
                      beforeLost.spriteTextureHeight == 8u);
            R2D_CHECK(beforeLost.vfxEmitterHash != 0u && beforeLost.vfxAliveParticles > 0u && !beforeLost.deviceLost);

            // Simulate GPU context loss.
            app.OnDeviceLost();
            R2D_CHECK(app.IsDeviceLost());
            R2D_CHECK(app.Snapshot().deviceLost);
            R2D_CHECK(app.Renderer()->IsDeviceLost());

            // All GPU operations AND gameplay inputs MUST fail with DeviceLost and never leak after recovery!
            uint8_t dummyRgba[16]{};
            R2D_CHECK(app.RenderFrame().Code() == ErrorCode::DeviceLost);
            R2D_CHECK(app.Resize(320u, 240u).Code() == ErrorCode::DeviceLost);
            R2D_CHECK(app.ReadbackRGBA8(Span<uint8_t>(dummyRgba, sizeof(dummyRgba))).Code() == ErrorCode::DeviceLost);
            R2D_CHECK(app.LoadExternalSpriteTextureFromPngBytes(
                             Span<const uint8_t>(kZlibPaethPng8x8, sizeof(kZlibPaethPng8x8)))
                          .Code() == ErrorCode::DeviceLost);
            R2D_CHECK(app.AdvanceFrame(1.0 / 60.0).Code() == ErrorCode::DeviceLost);
            R2D_CHECK(app.StepFixedTicks(1u).Code() == ErrorCode::DeviceLost);
            R2D_CHECK(app.FeedKey(KeyJ, true, false, 20000u).Code() == ErrorCode::DeviceLost);
            R2D_CHECK(app.FeedKey(KeyJ, false, false, 20100u).Code() == ErrorCode::DeviceLost);
            R2D_CHECK(app.FeedPointerMove(420.0f, 48.0f, 1u, 20200u).Code() == ErrorCode::DeviceLost);
            R2D_CHECK(app.FeedPointerButton(MouseLeft, true, 420.0f, 48.0f, 1u, 20300u).Code() == ErrorCode::DeviceLost);
            const HudLayoutInfo lostHud = app.QueryHudLayout();
            R2D_CHECK(app.ClickPointer(lostHud.actionBtn.CenterX(), lostHud.actionBtn.CenterY(), 77u, 20400u).Code() ==
                      ErrorCode::DeviceLost);
            R2D_CHECK(app.RebindDevice(nullptr).Code() == ErrorCode::InvalidArgument);
            R2D_CHECK(app.IsDeviceLost());

            // Old device must have 0 live handles and can be destroyed safely while app is still alive!
            printf("  retired_device buffers=%u textures=%u pipelines=%u\n",
                   static_cast<unsigned>(dev1->LiveBufferCount()), static_cast<unsigned>(dev1->LiveTextureCount()),
                   static_cast<unsigned>(dev1->LiveRenderPipelineCount()));
            R2D_CHECK(dev1->LiveBufferCount() == 0u && dev1->LiveTextureCount() == 0u &&
                      dev1->LiveRenderPipelineCount() == 0u);
            dev1.Reset();

            // Create brand-new replacement device and rebind!
            auto dev2Res = MakeNullDevice(alloc);
            R2D_CHECK(dev2Res.IsOk());
            Unique<NullDevice> dev2 = std::move(dev2Res.Value());

            R2D_CHECK(app.RebindDevice(dev2.Get()).IsOk());
            R2D_CHECK(!app.IsDeviceLost());
            R2D_CHECK(!app.Snapshot().deviceLost);
            R2D_CHECK(app.IsHostBlocked() && !app.CanAcceptUiInput() && !app.CanAcceptGameplayInput());
            R2D_CHECK(app.SetSuspendReason(HostSuspendReason::DeviceLost, false).Code() == ErrorCode::InvalidState);
            const uint64_t resumes = app.HostResumeTransitionCount();
            dev2->SimulateNextSubmitFailure();
            R2D_CHECK(app.RenderFrame().IsErr());
            R2D_CHECK(app.IsHostBlocked() && app.HostResumeTransitionCount() == resumes);
            R2D_CHECK(app.FeedKey(KeyJ, true, false, 20500u).IsOk());

            // Gameplay state, external PNG dimensions, locale, VFX asset hash, and live VFX particles must all be preserved!
            const RuntimeSnapshot afterRebind = app.Snapshot();
            R2D_CHECK(afterRebind.score == beforeLost.score);
            R2D_CHECK(afterRebind.levelId == beforeLost.levelId);
            R2D_CHECK(strcmp(afterRebind.activeLocale, "en-US") == 0);
            R2D_CHECK(afterRebind.externalSpriteLoaded && afterRebind.spriteTextureWidth == 8u &&
                      afterRebind.spriteTextureHeight == 8u);
            R2D_CHECK(afterRebind.vfxEmitterHash == beforeLost.vfxEmitterHash);
            R2D_CHECK(afterRebind.vfxAliveParticles == beforeLost.vfxAliveParticles &&
                      afterRebind.vfxAliveParticles > 0u);
            R2D_CHECK(app.ComputeWorldStateHash() == hashBeforeLost);

            // Rendering and advancing frames on the new device must succeed cleanly with zero leaked lost-period input!
            R2D_CHECK(app.RenderFrame().IsOk());
            R2D_CHECK(!app.IsHostBlocked() && app.CanAcceptUiInput() && app.CanAcceptGameplayInput());
            R2D_CHECK(app.HostResumeTransitionCount() == resumes + 1u);
            dev2->CompleteSubmissionsUpTo(dev2->LastSubmittedToken().value);
            const RuntimeSnapshot afterFirstRender = app.Snapshot();
            R2D_CHECK(afterFirstRender.vfxAliveParticles == beforeLost.vfxAliveParticles);
            R2D_CHECK(afterFirstRender.lastRenderStats.instancedDraws >= 2u);
            // C05-01: first realtime AdvanceFrame after DeviceLost resume resets clock baseline (0 steps, 0 drop);
            // second frame steps cleanly with zero leaked lost-period input!
            R2D_CHECK(app.AdvanceFrame(1.0 / 60.0).IsOk());
            dev2->CompleteSubmissionsUpTo(dev2->LastSubmittedToken().value);
            R2D_CHECK(app.Snapshot().simTick == beforeLost.simTick);
            R2D_CHECK(app.AdvanceFrame(1.0 / 60.0).IsOk());
            dev2->CompleteSubmissionsUpTo(dev2->LastSubmittedToken().value);
            const RuntimeSnapshot afterStep = app.Snapshot();
            R2D_CHECK(!afterStep.hasFatalError);
            R2D_CHECK(afterStep.simTick == beforeLost.simTick + 1u);
            R2D_CHECK(afterStep.score == beforeLost.score);
            R2D_CHECK(afterStep.lastRenderStats.drawCalls >= 2u);

            app.Shutdown();
            R2D_CHECK(dev2->LiveBufferCount() == 0u && dev2->LiveTextureCount() == 0u &&
                      dev2->LiveRenderPipelineCount() == 0u);
        }
        R2D_CHECK(heap.ActiveCount() == 0u && heap.ActiveBytes() == 0u && heap.InvalidDeallocationCount() == 0u);
    }

    // Part B: Shutdown while device is still lost (never rebound) -> zero crash, zero leaks.
    {
        HeapAllocator heap;
        AllocatorContext alloc = heap.Context();
        {
            auto devRes = MakeNullDevice(alloc);
            R2D_CHECK(devRes.IsOk());
            Unique<NullDevice> dev = std::move(devRes.Value());

            Runtime2DApp app;
            ProjectConfig cfg{};
            cfg.allocator = alloc;
            cfg.device = dev.Get();
            cfg.gameId = StringView("device_lost_shutdown");
            test::UseArena(cfg);
            cfg.enableUi = true;
            R2D_CHECK(app.Initialize(cfg).IsOk());
            app.OnDeviceLost();
            dev.Reset();
            app.Shutdown();
        }
        R2D_CHECK(heap.ActiveCount() == 0u && heap.ActiveBytes() == 0u && heap.InvalidDeallocationCount() == 0u);
    }
}

} // namespace

namespace {
void TestSceneActorTurnover() noexcept {
    struct RotatingActors final : IGameSimulation {
        uint32_t count = 1u;
        bool duplicate = false;

        void Populate(WorldSnapshotData& state) const noexcept {
            state.actorCount = count;
            for (uint32_t i = 0u; i < count; ++i) {
                ActorState2D& actor = state.actors[i];
                actor.active = true;
                actor.uuidHigh = state.simTick + 1u;
                actor.uuidLow = duplicate ? 1u : i + 1u;
                actor.x = state.cameraX;
                actor.y = state.cameraY;
            }
        }

        Result<void> OnReset(WorldSnapshotData& state, uint32_t level, StringView) noexcept override {
            state.levelId = level;
            state.simTick = 0u;
            state.cameraX = 320.0f;
            state.cameraY = 192.0f;
            state.cameraZoom = 1.0f;
            Populate(state);
            return {};
        }

        Result<void> OnFixedTick(WorldSnapshotData& state, const SimulationInput&,
                                 const ScriptTickOutput*) noexcept override {
            Populate(state);
            return {};
        }
    } sim;
    HeapAllocator heap;
    {
        auto device = MakeNullDevice(heap.Context());
        R2D_CHECK(device.IsOk());
        if (device.IsErr()) {
            return;
        }
        Runtime2DConfig cfg{};
        cfg.allocator = heap.Context();
        NullDevice& dev = *device.Value();
        cfg.device = &dev;
        cfg.gameId = StringView("scene_turnover");
        cfg.simulationMode = SimulationMode::CustomSimulation;
        cfg.simulationModeExplicit = true;
        cfg.simulation = &sim;
        cfg.enableUi = false;
#if defined(NOVA_RUNTIME2D_HAS_DASCRIPT) && (NOVA_RUNTIME2D_HAS_DASCRIPT == 1)
        DasScriptHost2D script;
        R2D_CHECK(script.Initialize(cfg.allocator).IsOk());
        cfg.scriptHost = &script;
        cfg.dasScriptSource = StringView("options gen2\n"
                                         "require nova_runtime2d\n"
                                         "[export]\n"
                                         "def on_step(var ctx: Runtime2DStepCtx) {\n"
                                         "    var cur = get_field(ctx, 1l, 0l)\n"
                                         "    set_field(ctx, 1l, cur + 1l)\n"
                                         "}\n");
#endif
        Runtime2DApp app;
        R2D_CHECK(app.Initialize(cfg).IsOk());
        // Cross the lifetime slot limit with only one live actor, then replace every
        // actor twice. Check the bindings consumed by the renderer after each batch.
        for (uint32_t i = 0u; i < 102u; ++i) {
            sim.count = i < 100u ? 1u : kMaxActors;
            const auto tick = app.StepFixedTicks(1u);
            if (tick.IsErr()) {
                const auto problem = tick.GetError();
                printf("  turnover tick=%u code=%u message=%.*s\n", i, static_cast<unsigned>(problem.code),
                       static_cast<int>(problem.message.Size()), problem.message.Data());
            }
            R2D_CHECK(tick.IsOk());
            if (i >= 99u) {
                R2D_CHECK(app.RenderFrame().IsOk());
                R2D_CHECK(app.Snapshot().lastRenderStats.jobVisibleSprites == sim.count);
            }
            dev.CompleteSubmissionsUpTo(dev.LastSubmittedToken().value);
        }
        const uint64_t before = app.Snapshot().simTick;
        sim.duplicate = true;
        R2D_CHECK(app.StepFixedTicks(1u).Code() == ErrorCode::DuplicateKey);
        R2D_CHECK(app.Snapshot().simTick == before);
#if defined(NOVA_RUNTIME2D_HAS_DASCRIPT) && (NOVA_RUNTIME2D_HAS_DASCRIPT == 1)
        const WorldSnapshotData rejected = app.ExportWorldSnapshot();
        R2D_CHECK(rejected.scriptFieldCount == 1u && rejected.scriptFields[0].value == static_cast<int64_t>(before));
#endif
        sim.duplicate = false;
        sim.count = 1u;
        R2D_CHECK(app.StepFixedTicks(1u).IsOk());
        R2D_CHECK(app.Snapshot().simTick == before + 1u);
#if defined(NOVA_RUNTIME2D_HAS_DASCRIPT) && (NOVA_RUNTIME2D_HAS_DASCRIPT == 1)
        R2D_CHECK(app.ExportWorldSnapshot().scriptFields[0].value == static_cast<int64_t>(before + 1u));
#endif
        R2D_CHECK(app.RenderFrame().IsOk());
        R2D_CHECK(app.Snapshot().lastRenderStats.jobVisibleSprites == 1u);
        app.Shutdown();
    }
    R2D_CHECK(heap.ActiveCount() == 0u && heap.InvalidDeallocationCount() == 0u);
}

// ============================================================================
// Test 11: C22-01 Frozen Assembly Input, Driver Selection Boundary, Ownership,
//          Snapshot Compatibility Carriers, and Legacy Sandbox Isolation
// ============================================================================
void TestDriverBoundaryAndLegacyIsolation() noexcept {
    printf("[Test 11] C22-01 driver selection convergence, 4 counterexamples, stage isolation & compat layout...\n");

    // Compile-time snapshot compatibility carrier guards (width, order, enum stability).
    static_assert(kWorldSnapshotSchemaVersion == 2u);
    static_assert(kMaxActors == 64u);
    static_assert(kMaxScriptFields == 16u);
    static_assert(sizeof(ScriptFieldKV) == 16u);
    static_assert(offsetof(ScriptFieldKV, fieldId) == 0u);
    static_assert(offsetof(ScriptFieldKV, value) == 8u);
    static_assert(sizeof(WorldSnapshotData::score) == 4u);
    static_assert(sizeof(WorldSnapshotData::levelProgress) == 4u);
    static_assert(sizeof(WorldSnapshotData::actionCount) == 4u);
    static_assert(sizeof(WorldSnapshotData::jumpCount) == 4u);
    static_assert(offsetof(WorldSnapshotData, schemaVersion) < offsetof(WorldSnapshotData, levelId));
    static_assert(offsetof(WorldSnapshotData, levelId) < offsetof(WorldSnapshotData, gameId));
    static_assert(offsetof(WorldSnapshotData, gameId) < offsetof(WorldSnapshotData, sceneName));
    static_assert(offsetof(WorldSnapshotData, sceneName) < offsetof(WorldSnapshotData, activeLocale));
    static_assert(offsetof(WorldSnapshotData, activeLocale) < offsetof(WorldSnapshotData, simTick));
    static_assert(offsetof(WorldSnapshotData, simTick) < offsetof(WorldSnapshotData, score));
    static_assert(offsetof(WorldSnapshotData, score) < offsetof(WorldSnapshotData, levelProgress));
    static_assert(offsetof(WorldSnapshotData, levelProgress) < offsetof(WorldSnapshotData, actionCount));
    static_assert(offsetof(WorldSnapshotData, actionCount) < offsetof(WorldSnapshotData, jumpCount));
    static_assert(offsetof(WorldSnapshotData, jumpCount) < offsetof(WorldSnapshotData, cameraX));
    static_assert(offsetof(WorldSnapshotData, cameraX) < offsetof(WorldSnapshotData, scriptFields));
    static_assert(offsetof(WorldSnapshotData, scriptFields) < offsetof(WorldSnapshotData, actorCount));
    static_assert(offsetof(WorldSnapshotData, actorCount) < offsetof(WorldSnapshotData, actors));
    static_assert(static_cast<uint8_t>(SimulationMode::DefaultSandbox) == 0u);
    static_assert(static_cast<uint8_t>(SimulationMode::ScriptDriven) == 1u);
    static_assert(static_cast<uint8_t>(SimulationMode::CustomSimulation) == 2u);
    static_assert(static_cast<uint8_t>(SimulationMode::Unspecified) == 3u);

    // Custom IGameSimulation used to prove ownership & isolation from legacy camera/click/level/actor[0] assumptions.
    struct IsolatedCustomSim final : public IGameSimulation {
        uint32_t resetCalls = 0u;
        uint32_t tickCalls = 0u;
        bool sawScriptOutput = false;
        bool sawScriptAdvanceRequest = false;
        bool alive = true;

        ~IsolatedCustomSim() override { alive = false; }

        Result<void> OnReset(WorldSnapshotData& state, uint32_t levelId, StringView sceneName) noexcept override {
            ++resetCalls;
            state.levelId = levelId;
            if (sceneName.Data() != nullptr && sceneName.Size() > 0u) {
                const size_t n = sceneName.Size() < (sizeof(state.sceneName) - 1u) ? sceneName.Size()
                                                                                   : (sizeof(state.sceneName) - 1u);
                memcpy(state.sceneName, sceneName.Data(), n);
                state.sceneName[n] = '\0';
            }
            state.simTick = 0u;
            state.score = 42;
            state.levelProgress = 11;
            state.actionCount = 3u;
            state.jumpCount = 2u;
            state.cameraX = 500.0f;
            state.cameraY = 250.0f;
            state.cameraZoom = 1.5f;
            state.cameraRotation = 0.0f;
            state.actorCount = 1u;
            state.actors[0] = ActorState2D{};
            state.actors[0].active = true;
            state.actors[0].uuidHigh = 9u;
            state.actors[0].uuidLow = 1u;
            state.actors[0].kind = 7u;
            state.actors[0].x = 50.0f;
            state.actors[0].y = 40.0f;
            state.actors[0].vx = 400.0f;
            state.actors[0].vy = -120.0f;
            return Result<void>::Success();
        }

        Result<void> OnFixedTick(WorldSnapshotData& state, const SimulationInput&,
                                 const ScriptTickOutput* scriptOut) noexcept override {
            ++tickCalls;
            if (scriptOut != nullptr) {
                sawScriptOutput = true;
                if (scriptOut->requestLevelAdvance) {
                    sawScriptAdvanceRequest = true;
                }
            }
            // Deliberately move actor[0] rapidly while holding camera fixed at (500, 250, zoom=1.5).
            state.actors[0].x += 40.0f;
            state.actors[0].y += 15.0f;
            return Result<void>::Success();
        }
    };

    HeapAllocator heap;
    AllocatorContext alloc = heap.Context();
    {
        auto devRes = MakeNullDevice(alloc);
        R2D_CHECK(devRes.IsOk());
        if (devRes.IsErr()) {
            return;
        }
        NullDevice& dev = *devRes.Value();
        IsolatedCustomSim customSim;

        auto makeBaseCfg = [&]() noexcept {
            ProjectConfig cfg{};
            cfg.allocator = alloc;
            cfg.device = &dev;
            cfg.gameId = StringView("c22_01_boundary");
            cfg.enableUi = false;
            return cfg;
        };

        // --------------------------------------------------------------------
        // Counterexample Group A: Undeclared driver mode & retired RuntimeMode
        // --------------------------------------------------------------------
        {
            Runtime2DApp app;
            R2D_CHECK(app.ActiveDriverBinding().driverKind == ResolvedDriverKind::None);

            // A1: SimulationMode::Unspecified is ALWAYS rejected (even under LegacyCompatible).
            ProjectConfig unspecifiedLegacy = makeBaseCfg();
            unspecifiedLegacy.simulationMode = SimulationMode::Unspecified;
            unspecifiedLegacy.driverPolicy = DriverSelectionPolicy::LegacyCompatible;
            R2D_CHECK(InspectDriverSelection(unspecifiedLegacy).status ==
                      DriverSelectionStatus::UndeclaredSimulationMode);
            R2D_CHECK(app.Initialize(unspecifiedLegacy).Code() == ErrorCode::InvalidArgument);
            R2D_CHECK(!app.IsInitialized());

            // A2: Default-constructed ProjectConfig now defaults to ExplicitRequired + Unspecified -> rejected!
            ProjectConfig implicitExplicit = makeBaseCfg();
            R2D_CHECK(implicitExplicit.driverPolicy == DriverSelectionPolicy::ExplicitRequired);
            R2D_CHECK(implicitExplicit.simulationMode == SimulationMode::Unspecified);
            R2D_CHECK(InspectDriverSelection(implicitExplicit).status ==
                      DriverSelectionStatus::UndeclaredSimulationMode);
            R2D_CHECK(app.Initialize(implicitExplicit).Code() == ErrorCode::InvalidArgument);
            R2D_CHECK(!app.IsInitialized());

            // A3: Injecting simulation under ExplicitRequired without CustomSimulation -> UndeclaredSimulationMode.
            ProjectConfig implicitCustom = makeBaseCfg();
            implicitCustom.driverPolicy = DriverSelectionPolicy::ExplicitRequired;
            implicitCustom.simulation = &customSim;
            R2D_CHECK(InspectDriverSelection(implicitCustom).status ==
                      DriverSelectionStatus::UndeclaredSimulationMode);
            R2D_CHECK(app.Initialize(implicitCustom).Code() == ErrorCode::InvalidArgument);

            // A4: Retired RuntimeMode (Static / Full2D / Unknown) -> UnsupportedRuntimeMode.
            const RuntimeMode badRuntimeModes[3] = {
                RuntimeMode::RetiredStatic, RuntimeMode::RetiredFull2D, RuntimeMode::Unknown};
            for (uint32_t i = 0u; i < 3u; ++i) {
                ProjectConfig badRm = makeBaseCfg();
                badRm.runtimeMode = badRuntimeModes[i];
                badRm.simulation = &customSim;
                badRm.simulationMode = SimulationMode::CustomSimulation;
                R2D_CHECK(InspectDriverSelection(badRm).status == DriverSelectionStatus::UnsupportedRuntimeMode);
                R2D_CHECK(app.Initialize(badRm).Code() == ErrorCode::IncompatibleContent);
            }
        }

        // --------------------------------------------------------------------
        // Counterexample Group B: Conflicting declarations & missing dependencies
        // --------------------------------------------------------------------
        {
            Runtime2DApp app;

            // B1: Custom simulation + SimulationMode::ScriptDriven -> CONFLICT in BOTH policies!
            ProjectConfig conflictScript = makeBaseCfg();
            conflictScript.simulation = &customSim;
            conflictScript.simulationMode = SimulationMode::ScriptDriven;
            conflictScript.driverPolicy = DriverSelectionPolicy::LegacyCompatible;
            R2D_CHECK(InspectDriverSelection(conflictScript).status ==
                      DriverSelectionStatus::ConflictingDriverDeclaration);
            R2D_CHECK(app.Initialize(conflictScript).Code() == ErrorCode::InvalidArgument);

            conflictScript.driverPolicy = DriverSelectionPolicy::ExplicitRequired;
            R2D_CHECK(InspectDriverSelection(conflictScript).status ==
                      DriverSelectionStatus::ConflictingDriverDeclaration);
            R2D_CHECK(app.Initialize(conflictScript).Code() == ErrorCode::InvalidArgument);

            // B2: Custom simulation + explicit DefaultSandbox -> CONFLICT!
            ProjectConfig conflictSandbox = makeBaseCfg();
            conflictSandbox.simulation = &customSim;
            conflictSandbox.simulationMode = SimulationMode::DefaultSandbox;
            conflictSandbox.simulationModeExplicit = true;
            R2D_CHECK(InspectDriverSelection(conflictSandbox).status ==
                      DriverSelectionStatus::ConflictingDriverDeclaration);
            R2D_CHECK(app.Initialize(conflictSandbox).Code() == ErrorCode::InvalidArgument);

            // B3: CustomSimulation with simulation == nullptr -> MissingCustomSimulation!
            ProjectConfig missingCustom = makeBaseCfg();
            missingCustom.simulationMode = SimulationMode::CustomSimulation;
            R2D_CHECK(InspectDriverSelection(missingCustom).status == DriverSelectionStatus::MissingCustomSimulation);
            R2D_CHECK(app.Initialize(missingCustom).Code() == ErrorCode::MissingDependency);

            // B4: ScriptDriven under ExplicitRequired without scriptHost -> MissingScriptHost!
            ProjectConfig missingScript = makeBaseCfg();
            missingScript.simulationMode = SimulationMode::ScriptDriven;
            missingScript.driverPolicy = DriverSelectionPolicy::ExplicitRequired;
            R2D_CHECK(InspectDriverSelection(missingScript).status == DriverSelectionStatus::MissingScriptHost);
            R2D_CHECK(app.Initialize(missingScript).Code() == ErrorCode::MissingDependency);
        }

        // --------------------------------------------------------------------
        // Counterexample Group C: Explicit Legacy Sandbox path distinguishable
        // --------------------------------------------------------------------
        {
            Runtime2DApp app;

            // C1: Explicit DefaultSandbox under ExplicitRequired -> LegacySandboxForbidden (distinct from Undeclared!)
            ProjectConfig forbiddenSandbox = makeBaseCfg();
            forbiddenSandbox.driverPolicy = DriverSelectionPolicy::ExplicitRequired;
            forbiddenSandbox.simulationMode = SimulationMode::DefaultSandbox;
            forbiddenSandbox.simulationModeExplicit = true;
            R2D_CHECK(InspectDriverSelection(forbiddenSandbox).status ==
                      DriverSelectionStatus::LegacySandboxForbidden);
            R2D_CHECK(app.Initialize(forbiddenSandbox).Code() == ErrorCode::IncompatibleContent);
            R2D_CHECK(!app.IsInitialized());

            // C2: The retired mode cannot be revived by opting into the old policy.
            ProjectConfig explicitLegacy = makeBaseCfg();
            explicitLegacy.driverPolicy = DriverSelectionPolicy::LegacyCompatible;
            explicitLegacy.simulationMode = SimulationMode::DefaultSandbox;
            explicitLegacy.simulationModeExplicit = true;
            R2D_CHECK(app.Initialize(explicitLegacy).Code() == ErrorCode::IncompatibleContent);
            R2D_CHECK(!app.IsInitialized());
            const ResolvedDriverBinding b = InspectDriverSelection(explicitLegacy);
            R2D_CHECK(b.status == DriverSelectionStatus::LegacySandboxForbidden);
            R2D_CHECK(b.driverKind == ResolvedDriverKind::None);
            R2D_CHECK(b.declaredMode == SimulationMode::DefaultSandbox);
            R2D_CHECK(b.simulationOwnership == SimulationOwnership::None);
            R2D_CHECK(!b.usesLegacySandboxPolicy);
            R2D_CHECK(b.explicitModeDeclared);
            R2D_CHECK(!b.hasScriptHost && !b.hasCustomSimulation);
            app.Shutdown();
        }

#if defined(NOVA_RUNTIME2D_HAS_DASCRIPT) && (NOVA_RUNTIME2D_HAS_DASCRIPT == 1)
        // --------------------------------------------------------------------
        // Counterexample Group D: Providing scriptHost != selecting ScriptDriven
        // --------------------------------------------------------------------
        {
            static const char* kDeltaScript =
                "options gen2\nrequire nova_runtime2d\n[export]\ndef on_step(var ctx: Runtime2DStepCtx) {\n"
                "  if (primary_pressed(ctx)) { add_score(ctx, 7); add_progress(ctx, 3); }\n"
                "}\n";

            // D1: a script host cannot revive the retired mode. An explicit caller simulation
            // can combine the same input and script deltas (+10 + 7).
            DasScriptHost2D hostLegacy;
            R2D_CHECK(hostLegacy.Initialize(alloc).IsOk());
            Runtime2DApp appLegacy;
            ProjectConfig cfgLegacy = makeBaseCfg();
            cfgLegacy.driverPolicy = DriverSelectionPolicy::LegacyCompatible;
            cfgLegacy.simulationMode = SimulationMode::DefaultSandbox;
            cfgLegacy.scriptHost = &hostLegacy;
            cfgLegacy.dasScriptName = StringView("delta_only.das");
            cfgLegacy.dasScriptSource = StringView(kDeltaScript);
            R2D_CHECK(appLegacy.Initialize(cfgLegacy).Code() == ErrorCode::IncompatibleContent);
            R2D_CHECK(!appLegacy.IsInitialized());
            test::UseArena(cfgLegacy);
            R2D_CHECK(appLegacy.Initialize(cfgLegacy).IsOk());
            const ResolvedDriverBinding bLegacy = appLegacy.ActiveDriverBinding();
            R2D_CHECK(bLegacy.driverKind == ResolvedDriverKind::CustomSimulation);
            R2D_CHECK(bLegacy.effectiveMode == SimulationMode::CustomSimulation);
            R2D_CHECK(bLegacy.hasScriptHost);
            R2D_CHECK(!bLegacy.usesLegacySandboxPolicy && bLegacy.hasCustomSimulation);
            R2D_CHECK(bLegacy.explicitModeDeclared);
            R2D_CHECK(appLegacy.ActiveSimulationMode() == SimulationMode::CustomSimulation);
            R2D_CHECK(appLegacy.FeedKey(KeyJ, true, false, 10000u).IsOk());
            R2D_CHECK(appLegacy.StepFixedTicks(1u).IsOk());
            const RuntimeSnapshot snapLegacy = appLegacy.Snapshot();
            R2D_CHECK(snapLegacy.score == 17 && snapLegacy.levelProgress == 8 && snapLegacy.activeActorCount == 6u);
            appLegacy.Shutdown();
            hostLegacy.Shutdown();

            // D2: Same scriptHost + script under ExplicitRequired WITHOUT selecting ScriptDriven -> REJECTED!
            DasScriptHost2D hostStrictReject;
            R2D_CHECK(hostStrictReject.Initialize(alloc).IsOk());
            Runtime2DApp appReject;
            ProjectConfig cfgReject = makeBaseCfg();
            cfgReject.driverPolicy = DriverSelectionPolicy::ExplicitRequired;
            cfgReject.scriptHost = &hostStrictReject;
            cfgReject.dasScriptName = StringView("delta_only.das");
            cfgReject.dasScriptSource = StringView(kDeltaScript);
            R2D_CHECK(InspectDriverSelection(cfgReject).status == DriverSelectionStatus::UndeclaredSimulationMode);
            R2D_CHECK(appReject.Initialize(cfgReject).Code() == ErrorCode::InvalidArgument);
            R2D_CHECK(!appReject.IsInitialized());

            // D3: Initialized scriptHost with NO script source under ExplicitRequired + ScriptDriven -> REJECTED!
            ProjectConfig cfgEmptyScript = makeBaseCfg();
            cfgEmptyScript.driverPolicy = DriverSelectionPolicy::ExplicitRequired;
            cfgEmptyScript.simulationMode = SimulationMode::ScriptDriven;
            cfgEmptyScript.scriptHost = &hostStrictReject;
            R2D_CHECK(InspectDriverSelection(cfgEmptyScript).status == DriverSelectionStatus::MissingScriptHost);
            R2D_CHECK(appReject.Initialize(cfgEmptyScript).Code() == ErrorCode::MissingDependency);
            hostStrictReject.Shutdown();

            // D4: Explicit ScriptDriven under ExplicitRequired with same script -> ONLY +7/+3, 0 actors, no follow!
            DasScriptHost2D hostExplicit;
            R2D_CHECK(hostExplicit.Initialize(alloc).IsOk());
            Runtime2DApp appExplicit;
            ProjectConfig cfgExplicit = makeBaseCfg();
            cfgExplicit.driverPolicy = DriverSelectionPolicy::ExplicitRequired;
            cfgExplicit.simulationMode = SimulationMode::ScriptDriven;
            cfgExplicit.simulationModeExplicit = true;
            cfgExplicit.scriptHost = &hostExplicit;
            cfgExplicit.dasScriptName = StringView("delta_only.das");
            cfgExplicit.dasScriptSource = StringView(kDeltaScript);
            R2D_CHECK(appExplicit.Initialize(cfgExplicit).IsOk());
            const ResolvedDriverBinding bExplicit = appExplicit.ActiveDriverBinding();
            R2D_CHECK(bExplicit.driverKind == ResolvedDriverKind::ScriptDriven);
            R2D_CHECK(bExplicit.effectiveMode == SimulationMode::ScriptDriven);
            R2D_CHECK(bExplicit.simulationOwnership == SimulationOwnership::RuntimeInternalScriptAdapter);
            R2D_CHECK(bExplicit.hasScriptHost && !bExplicit.usesLegacySandboxPolicy && bExplicit.explicitModeDeclared);
            R2D_CHECK(appExplicit.FeedKey(KeyJ, true, false, 10000u).IsOk());
            R2D_CHECK(appExplicit.StepFixedTicks(1u).IsOk());
            const RuntimeSnapshot snapExplicit = appExplicit.Snapshot();
            R2D_CHECK(snapExplicit.score == 7 && snapExplicit.levelProgress == 3 &&
                      snapExplicit.activeActorCount == 0u);
            R2D_CHECK(fabsf(snapExplicit.cameraX - 320.0f) < 1e-5f && fabsf(snapExplicit.cameraY - 192.0f) < 1e-5f);
            appExplicit.Shutdown();
            // Host still owns scriptHost after app.Shutdown().
            R2D_CHECK(hostExplicit.IsInitialized());
            hostExplicit.Shutdown();
        }
#endif

        // --------------------------------------------------------------------
        // Group E: Generic Stage Isolation (CustomSimulation under ExplicitRequired)
        //          + Recovery after failed Initialize + Snapshot Compat Round-Trip
        // --------------------------------------------------------------------
        {
            Runtime2DApp app;
            // First fail Initialize with a conflicting config, then recover on the SAME app instance.
            ProjectConfig badFirst = makeBaseCfg();
            badFirst.simulation = &customSim;
            badFirst.simulationMode = SimulationMode::ScriptDriven;
            R2D_CHECK(app.Initialize(badFirst).Code() == ErrorCode::InvalidArgument);
            R2D_CHECK(!app.IsInitialized());

#if defined(NOVA_RUNTIME2D_HAS_DASCRIPT) && (NOVA_RUNTIME2D_HAS_DASCRIPT == 1)
            DasScriptHost2D customScriptHost;
            R2D_CHECK(customScriptHost.Initialize(alloc).IsOk());
#endif
            ProjectConfig cfgCustom = makeBaseCfg();
            cfgCustom.driverPolicy = DriverSelectionPolicy::ExplicitRequired;
            cfgCustom.simulationMode = SimulationMode::CustomSimulation;
            cfgCustom.simulationModeExplicit = true;
            cfgCustom.simulation = &customSim;
            cfgCustom.initialLevelId = 7u;
            cfgCustom.initialSceneName = StringView("custom_arena");
#if defined(NOVA_RUNTIME2D_HAS_DASCRIPT) && (NOVA_RUNTIME2D_HAS_DASCRIPT == 1)
            cfgCustom.scriptHost = &customScriptHost;
            cfgCustom.dasScriptName = StringView("custom_hook.das");
            cfgCustom.dasScriptSource = StringView(
                "options gen2\nrequire nova_runtime2d\n[export]\ndef on_step(var ctx: Runtime2DStepCtx) {\n"
                "  add_score(ctx, 99)\n"
                "  request_next_level(ctx)\n"
                "}\n");
#endif
            R2D_CHECK(app.Initialize(cfgCustom).IsOk());
            const ResolvedDriverBinding bCustom = app.ActiveDriverBinding();
            R2D_CHECK(bCustom.driverKind == ResolvedDriverKind::CustomSimulation);
            R2D_CHECK(bCustom.effectiveMode == SimulationMode::CustomSimulation);
            R2D_CHECK(bCustom.simulationOwnership == SimulationOwnership::CallerOwnedSimulation);
            R2D_CHECK(bCustom.hasCustomSimulation && !bCustom.usesLegacySandboxPolicy && bCustom.explicitModeDeclared);
            R2D_CHECK(app.ActiveSimulationMode() == SimulationMode::CustomSimulation);
            R2D_CHECK(app.Snapshot().simulationMode == SimulationMode::CustomSimulation);

            // Feed primary key + move key + pointer click and step 5 fixed ticks.
            R2D_CHECK(app.FeedKey(KeyD, true, false, 10000u).IsOk());
            R2D_CHECK(app.FeedKey(KeyJ, true, false, 10100u).IsOk());
            R2D_CHECK(app.ClickPointer(100, 100, 1u, 10200u).IsOk());
            R2D_CHECK(app.StepFixedTicks(5u).IsOk());
            R2D_CHECK(app.RenderFrame().IsOk());
            dev.CompleteSubmissionsUpTo(dev.LastSubmittedToken().value);

            const RuntimeSnapshot snap = app.Snapshot();
            R2D_CHECK(customSim.resetCalls == 1u && customSim.tickCalls == 5u);
            // Zero default camera follow on actor[0] (actor[0] moved to x=250, y=115; camera MUST stay 500,250,1.5).
            R2D_CHECK(fabsf(snap.primaryActorX - 250.0f) < 1e-4f);
            R2D_CHECK(fabsf(snap.cameraX - 500.0f) < 1e-4f && fabsf(snap.cameraY - 250.0f) < 1e-4f &&
                      fabsf(snap.cameraZoom - 1.5f) < 1e-4f);
            // Zero default +10 click reward and zero forced stage_08 level advance!
            R2D_CHECK(snap.score == 42 && snap.levelProgress == 11);
            R2D_CHECK(snap.levelId == 7u && strcmp(snap.sceneName, "custom_arena") == 0);
#if defined(NOVA_RUNTIME2D_HAS_DASCRIPT) && (NOVA_RUNTIME2D_HAS_DASCRIPT == 1)
            R2D_CHECK(customSim.sawScriptOutput && customSim.sawScriptAdvanceRequest);
#endif

            // Snapshot compatibility round-trip preserves exact hash and compatibility carriers.
            const WorldSnapshotData exported = app.ExportWorldSnapshot();
            const uint64_t hashBefore = app.ComputeWorldStateHash();
            R2D_CHECK(exported.score == 42 && exported.levelProgress == 11 && exported.actionCount == 3u &&
                      exported.jumpCount == 2u);
            R2D_CHECK(app.ApplyWorldSnapshot(exported).IsOk());
            R2D_CHECK(app.ComputeWorldStateHash() == hashBefore);

            app.Shutdown();
            // Caller retains ownership of customSim and scriptHost after Shutdown().
            R2D_CHECK(customSim.alive);
#if defined(NOVA_RUNTIME2D_HAS_DASCRIPT) && (NOVA_RUNTIME2D_HAS_DASCRIPT == 1)
            R2D_CHECK(customScriptHost.IsInitialized());
            customScriptHost.Shutdown();
#endif
        }
    }
    R2D_CHECK(heap.ActiveCount() == 0u && heap.ActiveBytes() == 0u && heap.InvalidDeallocationCount() == 0u);
}

// ============================================================================
// Test 12: C22-02 TrackedMemorySession & Per-Domain Ledger Fault Injection (C02-01)
// ============================================================================
void TestC2202TrackedMemorySessionAndFaultInjection() noexcept {
    printf("[Test 12] C22-02 TrackedMemorySession fault injection, trust latching & impl retention...\n");

    // Compile-time layout guard for RuntimeMemoryReport (frozen compatibility).
    static_assert(offsetof(RuntimeMemoryReport, globalActiveBytes) == 0u);
    static_assert(offsetof(RuntimeMemoryReport, globalPeakActiveBytes) == 8u);
    static_assert(offsetof(RuntimeMemoryReport, globalFailureCount) == 16u);
    static_assert(offsetof(RuntimeMemoryReport, runtimeActiveBytes) == 24u);
    static_assert(offsetof(RuntimeMemoryReport, runtimePeakBytes) == 32u);
    static_assert(offsetof(RuntimeMemoryReport, renderActiveBytes) == 40u);
    static_assert(offsetof(RuntimeMemoryReport, renderPeakBytes) == 48u);
    static_assert(offsetof(RuntimeMemoryReport, uiActiveBytes) == 56u);
    static_assert(offsetof(RuntimeMemoryReport, uiPeakBytes) == 64u);
    static_assert(offsetof(RuntimeMemoryReport, jobsActiveBytes) == 72u);
    static_assert(offsetof(RuntimeMemoryReport, jobsPeakBytes) == 80u);
    static_assert(offsetof(RuntimeMemoryReport, gpuResourceBytes) == 88u);
    static_assert(offsetof(RuntimeMemoryReport, includesUnmanagedThirdParty) == 96u);

    // Part A: 5 domain creation failure points on MemoryAccounting.
    for (size_t failAt = 0u; failAt < 5u; ++failAt) {
        MemoryAccounting ledger;
        const size_t prefill = MemoryAccounting::kMaxDomains - failAt;
        for (size_t i = 0u; i < prefill; ++i) {
            R2D_CHECK(ledger.CreateDomain("prefill") != kInvalidMemoryDomain);
        }
        const MemoryDomainId dRoot = ledger.CreateDomain("runtime2d_root");
        const MemoryDomainId dRt =
            dRoot != kInvalidMemoryDomain ? ledger.CreateDomain("runtime2d", dRoot) : kInvalidMemoryDomain;
        const MemoryDomainId dRen =
            dRoot != kInvalidMemoryDomain ? ledger.CreateDomain("render2d", dRoot) : kInvalidMemoryDomain;
        const MemoryDomainId dUi =
            dRoot != kInvalidMemoryDomain ? ledger.CreateDomain("ui2d", dRoot) : kInvalidMemoryDomain;
        const MemoryDomainId dJobs =
            dRoot != kInvalidMemoryDomain ? ledger.CreateDomain("jobs2d", dRoot) : kInvalidMemoryDomain;
        const bool allOk = (dRoot != kInvalidMemoryDomain) && (dRt != kInvalidMemoryDomain) &&
                           (dRen != kInvalidMemoryDomain) && (dUi != kInvalidMemoryDomain) &&
                           (dJobs != kInvalidMemoryDomain);
        R2D_CHECK(!allOk);
    }

    // Part B: Direct TrackedMemorySession fault matrix (parent reject, registration reject + undo,
    // undo reject -> stop all 4 domains, parent release reject, debit reject -> true + trust freeze + no double free).
    struct FaultParentAlloc final : IAllocator {
        HeapAllocator backing;
        uint64_t id = NextAllocatorInstanceId();
        bool rejectAlloc = false;
        bool rejectFree = false;
        size_t rejectFreeMatchingSize = 0u;
        uint64_t allocCalls = 0u;
        uint64_t freeCalls = 0u;
        uint64_t freeRejects = 0u;

        void* Allocate(size_t bytes, size_t align) noexcept override {
            ++allocCalls;
            if (rejectAlloc) {
                return nullptr;
            }
            return backing.Allocate(bytes, align);
        }
        bool Deallocate(void* ptr, size_t bytes, size_t align) noexcept override {
            ++freeCalls;
            if (rejectFree && (rejectFreeMatchingSize == 0u || bytes == rejectFreeMatchingSize)) {
                ++freeRejects;
                return false;
            }
            return backing.Deallocate(ptr, bytes, align);
        }
        uint64_t InstanceId() const noexcept override { return id; }
    };

    {
        FaultParentAlloc parent;
        MemoryAccounting ledger;
        const MemoryDomainId dRoot = ledger.CreateDomain("runtime2d_root");
        const MemoryDomainId dRt = ledger.CreateDomain("runtime2d", dRoot);
        const MemoryDomainId dRen = ledger.CreateDomain("render2d", dRoot);
        const MemoryDomainId dUi = ledger.CreateDomain("ui2d", dRoot);
        const MemoryDomainId dJobs = ledger.CreateDomain("jobs2d", dRoot);
        R2D_CHECK(dRen != kInvalidMemoryDomain && dUi != kInvalidMemoryDomain);
        TrackedMemorySession session(ledger, MakeAllocatorContext(parent));

        // 1. Parent allocation rejection -> nullptr, failure recorded, next allocation succeeds.
        parent.rejectAlloc = true;
        R2D_CHECK(session.Allocate(dRt, 32u, 16u, 100u) == nullptr);
        TrackedMemorySnapshot snap{};
        session.CopySnapshot(snap);
        R2D_CHECK(snap.global.failureCount == 1u && snap.trust.GlobalTrusted());
        parent.rejectAlloc = false;

        void* keep = session.Allocate(dRt, 9u, 16u, 110u);
        R2D_CHECK(keep != nullptr);
        static_cast<uint8_t*>(keep)[0] = 71u;

        // 2. Root totalRequestedBytes has 4 B remaining; 5 B allocation succeeds on parent, rejected by ledger,
        //    undone ONCE on parent, old block untouched; then 4 B succeeds!
        const uint64_t nearMax = UINT64_MAX - 9u - 4u;
        R2D_CHECK(ledger.OnAllocate(dJobs, nearMax, nearMax));
        R2D_CHECK(ledger.OnFree(dJobs, nearMax, nearMax));
        const uint64_t freesBefore = parent.freeCalls;
        void* tooBig = session.Allocate(dRt, 5u, 32u, 120u);
        R2D_CHECK(tooBig == nullptr);
        R2D_CHECK(parent.freeCalls == freesBefore + 1u);
        R2D_CHECK(static_cast<uint8_t*>(keep)[0] == 71u);
        void* exactFit = session.Allocate(dRt, 4u, 16u, 130u);
        R2D_CHECK(exactFit != nullptr);

        // 3. Parent release rejected -> returns Rejected, ownership retained, retry succeeds.
        parent.rejectFree = true;
        R2D_CHECK(session.Release(dRt, exactFit, 4u, 16u, 140u) == TrackedRelease::Rejected);
        parent.rejectFree = false;
        R2D_CHECK(session.Release(dRt, exactFit, 4u, 16u, 150u) == TrackedRelease::Released);
        R2D_CHECK(session.Release(dRt, keep, 9u, 16u, 160u) == TrackedRelease::Released);
        R2D_CHECK(parent.backing.ActiveCount() == 0u);
    }

    // 4. Registration rejected AND parent undo rejected -> stops all 4 domains; DrainRetained releases once.
    {
        FaultParentAlloc parent;
        MemoryAccounting ledger;
        const MemoryDomainId dRoot = ledger.CreateDomain("runtime2d_root");
        const MemoryDomainId dRt = ledger.CreateDomain("runtime2d", dRoot);
        const MemoryDomainId dRen = ledger.CreateDomain("render2d", dRoot);
        const MemoryDomainId dUi = ledger.CreateDomain("ui2d", dRoot);
        const MemoryDomainId dJobs = ledger.CreateDomain("jobs2d", dRoot);
        R2D_CHECK(dRen != kInvalidMemoryDomain && dUi != kInvalidMemoryDomain);
        TrackedMemorySession session(ledger, MakeAllocatorContext(parent));

        R2D_CHECK(ledger.OnAllocate(dJobs, UINT64_MAX - 2u, UINT64_MAX - 2u));
        R2D_CHECK(ledger.OnFree(dJobs, UINT64_MAX - 2u, UINT64_MAX - 2u));
        parent.rejectFree = true;
        R2D_CHECK(session.Allocate(dRt, 8u, 16u, 200u) == nullptr);
        TrackedMemorySnapshot snap{};
        session.CopySnapshot(snap);
        R2D_CHECK(snap.stopped && snap.retained == 1u && !snap.trust.GlobalTrusted() && !snap.DomainTrusted(dRt) &&
                  !snap.DomainTrusted(dRoot));
        const uint64_t callsBeforeStop = parent.allocCalls;
        R2D_CHECK(session.Allocate(dRen, 8u, 16u, 210u) == nullptr);
        R2D_CHECK(session.Allocate(dUi, 8u, 16u, 220u) == nullptr);
        R2D_CHECK(session.Allocate(dJobs, 8u, 16u, 230u) == nullptr);
        R2D_CHECK(parent.allocCalls == callsBeforeStop);
        R2D_CHECK(!session.DrainRetained());
        parent.rejectFree = false;
        R2D_CHECK(session.DrainRetained());
        R2D_CHECK(session.DrainRetained()); // idempotent: zero double free
        session.CopySnapshot(snap);
        R2D_CHECK(snap.stopped && snap.retained == 0u && !snap.trust.GlobalTrusted());
        R2D_CHECK(parent.backing.ActiveCount() == 0u && parent.backing.InvalidDeallocationCount() == 0u);
    }

    // 5. Parent free succeeds while ledger debit fails -> ReleasedUnaccounted (maps to true, NO double free),
    //    trust frozen permanently even after raw counts reach 0, sibling gets own invalidSince while root keeps earliest.
    {
        FaultParentAlloc parent;
        MemoryAccounting ledger;
        const MemoryDomainId dRoot = ledger.CreateDomain("runtime2d_root");
        const MemoryDomainId dRt = ledger.CreateDomain("runtime2d", dRoot);
        const MemoryDomainId dRen = ledger.CreateDomain("render2d", dRoot);
        TrackedMemorySession session(ledger, MakeAllocatorContext(parent));

        void* blkA = session.Allocate(dRt, 64u, 16u, 300u);
        void* blkB = session.Allocate(dRen, 32u, 16u, 310u);
        R2D_CHECK(blkA != nullptr && blkB != nullptr);
        // Artificially under-balance dRt by 1 B so debiting 64 B fails after parent free succeeds.
        R2D_CHECK(ledger.OnFree(dRt, 1u, 1u));
        const uint64_t freesBefore = parent.freeCalls;
        const TrackedRelease relA = session.Release(dRt, blkA, 64u, 16u, 333u);
        R2D_CHECK(relA == TrackedRelease::ReleasedUnaccounted);
        R2D_CHECK(parent.freeCalls == freesBefore + 1u);

        // Sibling domain debit failure at t=444: sibling gets 444, shared root keeps 333!
        R2D_CHECK(ledger.OnFree(dRen, 1u, 1u));
        const TrackedRelease relB = session.Release(dRen, blkB, 32u, 16u, 444u);
        R2D_CHECK(relB == TrackedRelease::ReleasedUnaccounted);

        // Bring raw counters back to zero; trust MUST stay invalid!
        R2D_CHECK(ledger.OnFree(dRt, 63u, 63u));
        R2D_CHECK(ledger.OnFree(dRen, 31u, 31u));
        TrackedMemorySnapshot snap{};
        session.CopySnapshot(snap);
        R2D_CHECK(snap.global.activeBytes == 0u);
        R2D_CHECK(!snap.trust.GlobalTrusted());
        R2D_CHECK(!snap.DomainTrusted(dRt) && !snap.DomainTrusted(dRen) && !snap.DomainTrusted(dRoot));
        R2D_CHECK(snap.trust.firstInvalid.monotonicNs == 333u);
        R2D_CHECK(snap.trust.invalidSince[dRt].monotonicNs == 333u);
        R2D_CHECK(snap.trust.invalidSince[dRoot].monotonicNs == 333u);
        R2D_CHECK(snap.trust.invalidSince[dRen].monotonicNs == 444u);
        R2D_CHECK(parent.backing.ActiveCount() == 0u && parent.backing.InvalidDeallocationCount() == 0u);
    }

    // Part C: Runtime2DApp end-to-end integration: CopyMemorySnapshot + parent alloc OOM on init +
    //         Runtime2DAppImpl outer-owner retention when parent refuses impl free on Shutdown!
    {
        FaultParentAlloc parent;
        AllocatorContext parentCtx = MakeAllocatorContext(parent);
        auto devRes = MakeNullDevice(parentCtx);
        R2D_CHECK(devRes.IsOk());
        NullDevice& dev = *devRes.Value();

        Runtime2DApp app;
        ProjectConfig cfg{};
        cfg.allocator = parentCtx;
        cfg.device = &dev;
        cfg.gameId = StringView("c22_02_mem_session");
        test::UseArena(cfg);
        cfg.enableUi = false;

        // Parent OOM on first allocation -> Initialize fails cleanly, zero leaks.
        parent.rejectAlloc = true;
        R2D_CHECK(app.Initialize(cfg).Code() == ErrorCode::OutOfMemory);
        R2D_CHECK(!app.IsInitialized());
        parent.rejectAlloc = false;

        // Valid Initialize -> CopyMemorySnapshot reports trusted domains, consistent totals.
        R2D_CHECK(app.Initialize(cfg).IsOk());
        TrackedMemorySnapshot ms{};
        R2D_CHECK(app.CopyMemorySnapshot(ms));
        R2D_CHECK(ms.domainCount == 5u && ms.trust.GlobalTrusted() && !ms.stopped && ms.retained == 0u);
        R2D_CHECK(ms.global.activeBytes > 0u && ms.global.failureCount == 0u);
        R2D_CHECK(app.Snapshot().memory.globalTrusted && app.Snapshot().memory.invalidDomains == 0u);

        // Keep a warm packing buffer, then refuse the immutable payload allocation.
        // The old visual must survive and the actual OOM must schedule a one-shot trim.
        uint8_t tinyPixels[64]{};
        const Span<const uint8_t> tiny(tinyPixels, sizeof(tinyPixels));
        R2D_CHECK(app.LoadExternalSpriteTextureRGBA8(4u, 4u, tiny).IsOk());
        const auto beforeFailure = app.AssetTextureState();
        parent.rejectAlloc = true;
        const auto failedLoad = app.LoadExternalSpriteTextureRGBA8(4u, 4u, tiny);
        parent.rejectAlloc = false;
        R2D_CHECK(failedLoad.Code() == ErrorCode::OutOfMemory);
        R2D_CHECK(app.AssetTextureState().publishedVersion == beforeFailure.publishedVersion);
        R2D_CHECK(app.AssetTrimStatus().pendingBytes == sizeof(tinyPixels));
        R2D_CHECK(app.RenderFrame().IsOk());
        dev.CompleteAllSubmissions();
        const auto autoTrim = app.AssetTrimStatus();
        R2D_CHECK(autoTrim.passes == 1u && autoTrim.renderMeasurementValid &&
                  autoTrim.releasedRenderBytes >= sizeof(tinyPixels) && autoTrim.shortfallBytes == 0u);
        R2D_CHECK(app.LoadExternalSpriteTextureRGBA8(4u, 4u, tiny).IsOk());
        R2D_CHECK(app.AssetTextureState().publishedVersion > beforeFailure.publishedVersion);

        // Reject parent free specifically for Runtime2DAppImpl (captured as the exact first allocation of Initialize)
        // during Shutdown: must retain raw pointer outside destroyed impl, reject re-init while retained,
        // then free ONCE on retry without double-destruct or double-deregister!
        struct ImplPtrRejectAlloc final : IAllocator {
            HeapAllocator backing;
            uint64_t id = NextAllocatorInstanceId();
            bool captureNext = false;
            size_t skipAllocations = 0;
            void* targetImplPtr = nullptr;
            bool rejectTargetFree = false;
            uint64_t targetFreeRejects = 0u;
            uint64_t targetFreeSuccesses = 0u;

            void* Allocate(size_t bytes, size_t align) noexcept override {
                void* p = backing.Allocate(bytes, align);
                if (captureNext && p != nullptr) {
                    if (skipAllocations != 0) {
                        --skipAllocations;
                    } else {
                        targetImplPtr = p;
                        captureNext = false;
                    }
                }
                return p;
            }
            bool Deallocate(void* ptr, size_t bytes, size_t align) noexcept override {
                if (rejectTargetFree && targetImplPtr != nullptr && ptr == targetImplPtr) {
                    ++targetFreeRejects;
                    return false;
                }
                const bool ok = backing.Deallocate(ptr, bytes, align);
                if (ok && targetImplPtr != nullptr && ptr == targetImplPtr) {
                    ++targetFreeSuccesses;
                }
                return ok;
            }
            uint64_t InstanceId() const noexcept override { return id; }
        };
        app.Shutdown();

        ImplPtrRejectAlloc implParent;
        AllocatorContext implParentCtx = MakeAllocatorContext(implParent);
        auto dev2Res = MakeNullDevice(implParentCtx);
        R2D_CHECK(dev2Res.IsOk());
        NullDevice& dev2 = *dev2Res.Value();
        ProjectConfig cfg2{};
        cfg2.allocator = implParentCtx;
        cfg2.device = &dev2;
        cfg2.gameId = StringView("c22_02_impl_retain");
        test::UseArena(cfg2);
        cfg2.enableUi = false;
        implParent.captureNext = true;
        R2D_CHECK(app.Initialize(cfg2).IsOk());
        R2D_CHECK(implParent.targetImplPtr != nullptr);
        implParent.rejectTargetFree = true;
        app.Shutdown();
        R2D_CHECK(implParent.targetFreeRejects == 1u);
        R2D_CHECK(app.HasRetainedMemory());
        R2D_CHECK(!app.IsInitialized());
        // Re-init MUST fail while retained impl block is pending!
        R2D_CHECK(app.Initialize(cfg2).Code() == ErrorCode::InvalidState);
        // Restore parent free capability -> DrainRetainedMemory frees the raw pointer ONCE without double-destruct!
        implParent.rejectTargetFree = false;
        R2D_CHECK(app.DrainRetainedMemory());
        R2D_CHECK(!app.HasRetainedMemory());
        R2D_CHECK(implParent.targetFreeSuccesses == 1u);
        // Calling Shutdown again is an idempotent no-op.
        app.Shutdown();
        R2D_CHECK(implParent.targetFreeSuccesses == 1u);
        // Capture the first child allocation after the impl (RuntimeHostServices).
        // Its Unique owner is gone when we retry. Reject repeatedly across a
        // failed drain and a blocked re-init, then accept this raw block once.
        implParent.skipAllocations = 1u;
        implParent.targetImplPtr = nullptr;
        implParent.targetFreeRejects = 0u;
        implParent.targetFreeSuccesses = 0u;
        implParent.captureNext = true;
        R2D_CHECK(app.Initialize(cfg2).IsOk() && implParent.targetImplPtr != nullptr);
        implParent.rejectTargetFree = true;
        app.Shutdown();
        R2D_CHECK(!app.IsInitialized() && app.HasRetainedMemory());
        R2D_CHECK(app.CopyMemorySnapshot(ms) && ms.retained == 1u && ms.stopped && ms.trust.GlobalTrusted());
        R2D_CHECK(ms.trust.firstFault.kind == MemoryFault::OwnerReleaseRejected && ms.global.activeBytes > 0u);
        R2D_CHECK(implParent.targetFreeRejects >= 1u && implParent.targetFreeSuccesses == 0u);
        R2D_CHECK(!app.DrainRetainedMemory() && app.HasRetainedMemory());
        R2D_CHECK(app.Initialize(cfg2).Code() == ErrorCode::InvalidState);
        implParent.rejectTargetFree = false;
        R2D_CHECK(app.DrainRetainedMemory() && !app.HasRetainedMemory());
        R2D_CHECK(app.DrainRetainedMemory() && implParent.targetFreeSuccesses == 1u);
        implParent.targetImplPtr = nullptr;
        R2D_CHECK(app.Initialize(cfg2).IsOk());
        app.Shutdown();
        dev2Res.Value().Reset();
        R2D_CHECK(implParent.backing.ActiveCount() == 0u && implParent.backing.InvalidDeallocationCount() == 0u);
    }
}

// ============================================================================
// Test 13: C22-02 Scene SyncPlanner & WorldManager + Jobs Fact Keys / 0-Alloc
//          + VFX Return-Value Propagation & ReplaceEmitter (C06 + C03 + C18)
// ============================================================================
void TestC2202SceneSyncJobsAndVfxIntegration() noexcept {
    printf("[Test 13] C22-02 Scene SyncPlanner/WorldTicket, Jobs grain parity & 0 steady-state allocs, VFX error...\n");

    struct CountingAllocator final : IAllocator {
        HeapAllocator backing;
        uint64_t id = NextAllocatorInstanceId();
        uint64_t allocCount = 0u;
        void* Allocate(size_t bytes, size_t align) noexcept override {
            ++allocCount;
            return backing.Allocate(bytes, align);
        }
        bool Deallocate(void* ptr, size_t bytes, size_t align) noexcept override {
            return backing.Deallocate(ptr, bytes, align);
        }
        uint64_t InstanceId() const noexcept override { return id; }
    };

    struct HierarchySim final : IGameSimulation {
        enum class Mode : uint8_t { ParentChild, ParentDeletedChildSurvives, Inverted, CycleFault, NanCameraVfx };
        Mode mode = Mode::ParentChild;

        Result<void> OnReset(WorldSnapshotData& state, uint32_t levelId, StringView sceneName) noexcept override {
            state.levelId = levelId == 0u ? 1u : levelId;
            if (sceneName.Data() != nullptr && sceneName.Size() > 0u) {
                const size_t n = sceneName.Size() < 47u ? sceneName.Size() : 47u;
                memcpy(state.sceneName, sceneName.Data(), n);
                state.sceneName[n] = '\0';
            }
            state.simTick = 0u;
            state.cameraX = 320.0f;
            state.cameraY = 192.0f;
            state.cameraZoom = 1.0f;
            state.cameraRotation = 0.0f;
            state.actorCount = 2u;
            // Actor 0 = Parent (UUID 10:1), Actor 1 = Child (UUID 10:2, parent=10:1)
            state.actors[0] = ActorState2D{};
            state.actors[0].active = true;
            state.actors[0].uuidHigh = 10u;
            state.actors[0].uuidLow = 1u;
            state.actors[0].x = 200.0f;
            state.actors[0].y = 180.0f;

            state.actors[1] = ActorState2D{};
            state.actors[1].active = true;
            state.actors[1].uuidHigh = 10u;
            state.actors[1].uuidLow = 2u;
            state.actors[1].parentUuidHigh = 10u;
            state.actors[1].parentUuidLow = 1u;
            state.actors[1].x = 40.0f;
            state.actors[1].y = 20.0f;
            return Result<void>::Success();
        }

        Result<void> OnFixedTick(WorldSnapshotData& state, const SimulationInput&,
                                 const ScriptTickOutput*) noexcept override {
            if (mode == Mode::ParentChild) {
                state.actors[0].x += 2.0f;
            } else if (mode == Mode::ParentDeletedChildSurvives) {
                // Remove parent (10:1), keep child (10:2) as root!
                state.actorCount = 1u;
                state.actors[0] = ActorState2D{};
                state.actors[0].active = true;
                state.actors[0].uuidHigh = 10u;
                state.actors[0].uuidLow = 2u;
                state.actors[0].parentUuidHigh = 0u;
                state.actors[0].parentUuidLow = 0u;
                state.actors[0].x = 240.0f;
                state.actors[0].y = 200.0f;
            } else if (mode == Mode::Inverted) {
                // Re-spawn 10:1 as CHILD of 10:2 (parent-child inversion!)
                state.actorCount = 2u;
                state.actors[0] = ActorState2D{};
                state.actors[0].active = true;
                state.actors[0].uuidHigh = 10u;
                state.actors[0].uuidLow = 2u;
                state.actors[0].x = 240.0f;
                state.actors[0].y = 200.0f;

                state.actors[1] = ActorState2D{};
                state.actors[1].active = true;
                state.actors[1].uuidHigh = 10u;
                state.actors[1].uuidLow = 1u;
                state.actors[1].parentUuidHigh = 10u;
                state.actors[1].parentUuidLow = 2u;
                state.actors[1].x = 12.0f;
                state.actors[1].y = 8.0f;
            } else if (mode == Mode::CycleFault) {
                // Create 10:1 <-> 10:2 parent cycle -> SyncPlanner must reject with CyclicDependency!
                state.actorCount = 2u;
                state.actors[0].parentUuidHigh = 10u;
                state.actors[0].parentUuidLow = 1u;
                state.actors[1].parentUuidHigh = 10u;
                state.actors[1].parentUuidLow = 2u;
            } else if (mode == Mode::NanCameraVfx) {
                // Non-finite camera triggers Camera/VFX SetEffectTransform failure in FixedSimulate!
                state.cameraX = NAN;
            }
            return Result<void>::Success();
        }
    } sim;

    CountingAllocator counter;
    AllocatorContext alloc = MakeAllocatorContext(counter);
    {
        auto devRes = MakeNullDevice(alloc);
        R2D_CHECK(devRes.IsOk());
        NullDevice& dev = *devRes.Value();

        Runtime2DApp app;
        ProjectConfig cfg{};
        cfg.allocator = alloc;
        cfg.device = &dev;
        cfg.gameId = StringView("c22_02_scene_jobs_vfx");
        cfg.driverPolicy = DriverSelectionPolicy::ExplicitRequired;
        cfg.simulationMode = SimulationMode::CustomSimulation;
        cfg.simulationModeExplicit = true;
        cfg.simulation = &sim;
        cfg.enableUi = false;
        R2D_CHECK(app.Initialize(cfg).IsOk());

        // 1. Warm up persistent visibility batch & verify ZERO steady-state heap allocations across 10 fixed steps!
        // Measure delta between 1 fixed step (1 StageUpdate + 1 StageRender) and 11 fixed steps (1 StageUpdate + 1 StageRender)
        // to isolate the pure 10-step fixed simulation pipeline (SyncPlanner + Visibility Batch + Kernel Commit + VFX).
        R2D_CHECK(app.StepFixedTicks(1u).IsOk());
        dev.CompleteSubmissionsUpTo(dev.LastSubmittedToken().value);
        const uint64_t a0 = counter.allocCount;
        R2D_CHECK(app.StepFixedTicks(1u).IsOk());
        dev.CompleteSubmissionsUpTo(dev.LastSubmittedToken().value);
        const uint64_t oneStepWithRenderAllocs = counter.allocCount - a0;
        const uint64_t a1 = counter.allocCount;
        R2D_CHECK(app.StepFixedTicks(11u).IsOk());
        dev.CompleteSubmissionsUpTo(dev.LastSubmittedToken().value);
        const uint64_t elevenStepsWithRenderAllocs = counter.allocCount - a1;
        const uint64_t pureTenFixedStepsAllocs =
            elevenStepsWithRenderAllocs >= oneStepWithRenderAllocs
                ? (elevenStepsWithRenderAllocs - oneStepWithRenderAllocs)
                : 0u;
        printf("  steady_10_fixed_steps_allocs=%llu (1step+render=%llu, 11steps+render=%llu)\n",
               static_cast<unsigned long long>(pureTenFixedStepsAllocs),
               static_cast<unsigned long long>(oneStepWithRenderAllocs),
               static_cast<unsigned long long>(elevenStepsWithRenderAllocs));
        R2D_CHECK(pureTenFixedStepsAllocs == 0u);

        // 2. Jobs deterministic fact key parity: grain 64 vs grain 2 MUST match bit-for-bit!
        Result<uint64_t> jobG64 = app.RunWorkerJobPassWithGrain(64u, 64u);
        Result<uint64_t> jobG2 = app.RunWorkerJobPassWithGrain(64u, 2u);
        R2D_CHECK(jobG64.IsOk() && jobG2.IsOk() && jobG64.Value() != 0u && jobG64.Value() == jobG2.Value());

        app.SetVisibilityJobGrain(64u);
        R2D_CHECK(app.StepFixedTicks(1u).IsOk());
        dev.CompleteSubmissionsUpTo(dev.LastSubmittedToken().value);
        const uint64_t visHash64 = app.Snapshot().lastRenderStats.visibilityHash;
        const WorldSnapshotData snapBeforeVis = app.ExportWorldSnapshot();

        R2D_CHECK(app.ApplyWorldSnapshot(snapBeforeVis).IsOk());
        app.SetVisibilityJobGrain(2u);
        R2D_CHECK(app.StepFixedTicks(1u).IsOk());
        dev.CompleteSubmissionsUpTo(dev.LastSubmittedToken().value);
        const uint64_t visHash2 = app.Snapshot().lastRenderStats.visibilityHash;
        R2D_CHECK(app.ApplyWorldSnapshot(snapBeforeVis).IsOk());
        app.SetVisibilityJobGrain(64u);
        R2D_CHECK(app.StepFixedTicks(1u).IsOk());
        dev.CompleteSubmissionsUpTo(dev.LastSubmittedToken().value);
        const uint64_t visHash64Repeat = app.Snapshot().lastRenderStats.visibilityHash;
        R2D_CHECK(visHash64Repeat == visHash2);
        (void)visHash64;

        // 3. Scene SyncPlanner: parent-delete-child-survive + parent-child inversion + cycle rejection!
        const auto oldResults = app.BeginWorldJobTicket();
        const auto oldCompletion = app.BeginWorldJobTicket();
        R2D_CHECK(oldResults && oldCompletion);
        ErrorCode readCode = ErrorCode::InternalError;
        const auto receive = [](void* ctx, RuntimeAsyncReadTicket, ErrorCode code, Span<const uint8_t>) noexcept {
            *static_cast<ErrorCode*>(ctx) = code;
        };
        const auto read = app.SubmitAsyncRead("res://assets/same_world.bin", 1u, &readCode, receive);
        R2D_CHECK(read.IsOk());
        sim.mode = HierarchySim::Mode::ParentDeletedChildSurvives;
        R2D_CHECK(app.StepFixedTicks(1u).IsOk());
        dev.CompleteSubmissionsUpTo(dev.LastSubmittedToken().value);
        R2D_CHECK(app.Snapshot().activeActorCount == 1u);

        // World reads survive fixed steps. Transform results do not survive a change to their source scene.
        static constexpr uint8_t payload[65536]{};
        R2D_CHECK(app.CompleteAsyncRead(read.Value(), ErrorCode::Ok, {payload, 1u}));
        app.PumpAsyncReads();
        R2D_CHECK(readCode == ErrorCode::Ok);
        R2D_CHECK(app.CompleteWorldJobTicket(oldCompletion.Value()).Code() == ErrorCode::StaleLease);
        const auto slow = app.BeginWorldJobTicket();
        const auto fast = app.BeginWorldJobTicket();
        R2D_CHECK(slow && fast && fast.Value().worldKey == oldResults.Value().worldKey);
        R2D_CHECK(app.CommitWorldJobResults(fast.Value(), app.LastActorTransformCandidates(),
                                            app.LastActorVisibility()).IsOk());
        const auto current = app.LastFixedStepVisibilityStats();
        const auto diagnostics = app.QueryJobDiagnostics();
        R2D_CHECK(app.CommitWorldJobResults(oldResults.Value(), {}, {}).Code() == ErrorCode::StaleLease);
        R2D_CHECK(app.CommitWorldJobResults(slow.Value(), {}, {}).Code() == ErrorCode::StaleLease);
        R2D_CHECK(app.LastFixedStepVisibilityStats().passSeq == current.passSeq);
        R2D_CHECK(app.QueryJobDiagnostics().lastTransformHash == diagnostics.lastTransformHash);
        R2D_CHECK(app.Renderer()->LastVisibilityHash() == current.visibilityHash);

        const auto canceled = app.SubmitAsyncRead("res://assets/canceled.bin", sizeof(payload), &readCode, receive);
        const auto oversized = app.SubmitAsyncRead("res://assets/small.bin", 1u, &readCode, receive);
        R2D_CHECK(canceled && oversized && app.CancelAsyncRead(canceled.Value()));
        const uint64_t beforeDrops = counter.allocCount;
        R2D_CHECK(!app.CompleteAsyncRead(canceled.Value(), ErrorCode::Ok, {payload, sizeof(payload)}));
        R2D_CHECK(app.CompleteAsyncRead(oversized.Value(), ErrorCode::Ok, {payload, sizeof(payload)}));
        R2D_CHECK(counter.allocCount == beforeDrops);
        app.PumpAsyncReads();
        R2D_CHECK(app.AsyncReadMetrics().drained && readCode == ErrorCode::OutOfCapacity);

        sim.mode = HierarchySim::Mode::Inverted;
        R2D_CHECK(app.StepFixedTicks(1u).IsOk());
        dev.CompleteSubmissionsUpTo(dev.LastSubmittedToken().value);
        R2D_CHECK(app.Snapshot().activeActorCount == 2u);

        const uint64_t tickBeforeCycle = app.Snapshot().simTick;
        const uint64_t hashBeforeCycle = app.ComputeWorldStateHash();
        const auto acrossRollback = app.BeginWorldJobTicket();
        sim.mode = HierarchySim::Mode::CycleFault;
        Result<void> cycRes = app.StepFixedTicks(1u);
        R2D_CHECK(cycRes.IsErr() && cycRes.Code() == ErrorCode::CyclicDependency);
        R2D_CHECK(app.Snapshot().simTick == tickBeforeCycle);
        R2D_CHECK(app.ComputeWorldStateHash() == hashBeforeCycle);
        R2D_CHECK(acrossRollback && app.CompleteWorldJobTicket(acrossRollback.Value()));

        // 4. WorldManager 64-bit WorldKey & RuntimeWorldTicket stale rejection across level switches (slot reuse).
        const uint64_t keyBefore = app.ActiveWorldKey();
        Result<RuntimeWorldTicket> staleTicket = app.BeginWorldJobTicket();
        R2D_CHECK(staleTicket.IsOk() && staleTicket.Value().IsValid() && staleTicket.Value().worldKey == keyBefore);
        sim.mode = HierarchySim::Mode::ParentChild;
        for (uint32_t lv = 2u; lv <= 10u; ++lv) {
            char name[32]{};
            snprintf(name, sizeof(name), "stage_%02u", lv);
            R2D_CHECK(app.LoadLevel(lv, StringView(name)).IsOk());
        }
        R2D_CHECK(app.ActiveWorldKey() != keyBefore);
        Result<RuntimeWorldTicket> freshTicket = app.BeginWorldJobTicket();
        R2D_CHECK(freshTicket.IsOk() && freshTicket.Value().worldKey == app.ActiveWorldKey());
        // Late completion of old ticket MUST fail and MUST NOT cancel or corrupt freshTicket!
        R2D_CHECK(app.CompleteWorldJobTicket(staleTicket.Value()).IsErr());
        R2D_CHECK(app.CompleteWorldJobTicket(freshTicket.Value()).IsOk());

        // 5. VFX / Camera failure in FixedSimulate MUST propagate and NOT increment vfxStepCount!
        const uint64_t vfxStepsBefore = app.Snapshot().vfxStepCount;
        const uint64_t tickBeforeVfxErr = app.Snapshot().simTick;
        sim.mode = HierarchySim::Mode::NanCameraVfx;
        R2D_CHECK(app.StepFixedTicks(1u).IsErr());
        R2D_CHECK(app.Snapshot().vfxStepCount == vfxStepsBefore);
        R2D_CHECK(app.Snapshot().simTick == tickBeforeVfxErr);
        sim.mode = HierarchySim::Mode::ParentChild;
        R2D_CHECK(app.StepFixedTicks(1u).IsOk());
        dev.CompleteSubmissionsUpTo(dev.LastSubmittedToken().value);
        R2D_CHECK(app.Snapshot().vfxStepCount == vfxStepsBefore + 1u);

        R2D_CHECK(app.AdvanceFrame(kDefaultFixedDt).IsOk());
        dev.CompleteAllSubmissions();
        R2D_CHECK(app.LastFrameResult().committedSteps == 1u);
        R2D_CHECK(app.AdvanceFrame(NAN).Code() == ErrorCode::InvalidArgument);
        R2D_CHECK(app.LastFrameResult().committedSteps == 0u && app.LastFrameReport().committedSteps == 0u);
        R2D_CHECK(app.AdvanceFrame(kDefaultFixedDt).IsOk());
        dev.CompleteAllSubmissions();
        R2D_CHECK(app.LastFrameResult().committedSteps == 1u);
        app.OnDeviceLost();
        R2D_CHECK(app.AdvanceFrameWithResult(kDefaultFixedDt) == RuntimeFrameResultCode::Failed);
        R2D_CHECK(app.LastFrameResult().committedSteps == 0u && app.LastFrameReport().committedSteps == 0u);
        R2D_CHECK(app.LastFrameReport().hasError && app.LastFrameReport().firstError.code == ErrorCode::DeviceLost);
        R2D_CHECK(app.StepFixedTicks(2u).Code() == ErrorCode::DeviceLost);
        R2D_CHECK(app.LastFrameReport().requestedSteps == 2u && app.LastFrameReport().committedSteps == 0u);
        R2D_CHECK(app.RebindDevice(&dev).IsOk());
        R2D_CHECK(app.IsHostBlocked() && !app.CanAcceptGameplayInput());
        R2D_CHECK(app.AdvanceFrameWithResult(kDefaultFixedDt) == RuntimeFrameResultCode::Presented);
        R2D_CHECK(!app.IsHostBlocked() && app.LastFrameResult().committedSteps == 0u);
        dev.CompleteAllSubmissions();

        app.Shutdown();
    }
    R2D_CHECK(counter.backing.ActiveCount() == 0u && counter.backing.ActiveBytes() == 0u &&
              counter.backing.InvalidDeallocationCount() == 0u);
}

// ============================================================================
// Test 14: C22-02 Two-Phase Script Reload (C20-01) & Extension Drain (C21-01)
// ============================================================================
struct MockExtLangState {
    int64_t version = 1;
    int64_t counter = 0;
};

static void* MockExtCreateV1(void* ud) {
    auto* st = static_cast<MockExtLangState*>(ud);
    st->version = 1;
    return st;
}
static void* MockExtCreateV2(void* ud) {
    auto* st = static_cast<MockExtLangState*>(ud);
    st->version = 2;
    return st;
}
static void MockExtDestroy(void*, void*) {}
static int32_t MockExtCall(void* inst, void*, const char*, uint32_t, const NovaValue*, uint32_t,
                           NovaValue* out) {
    auto* st = static_cast<MockExtLangState*>(inst);
    st->counter += st->version * 10;
    if (out != nullptr) {
        out->kind = NOVA_VALUE_KIND_INT64;
        out->int_value = st->counter;
    }
    return NOVA_EXT_OK;
}
static int32_t MockExtGet(void* inst, void*, const char*, uint32_t, NovaValue* out) {
    auto* st = static_cast<MockExtLangState*>(inst);
    if (out != nullptr) {
        out->kind = NOVA_VALUE_KIND_INT64;
        out->int_value = st->counter;
    }
    return NOVA_EXT_OK;
}
static int32_t MockExtSet(void* inst, void*, const char*, uint32_t, const NovaValue* val) {
    auto* st = static_cast<MockExtLangState*>(inst);
    if (val != nullptr) {
        st->counter = val->int_value;
    }
    return NOVA_EXT_OK;
}
static int32_t MockExtSnap(void* inst, void*, uint8_t* out, uint32_t cap, uint32_t* written) {
    auto* st = static_cast<MockExtLangState*>(inst);
    if (cap < sizeof(int64_t)) {
        return NOVA_EXT_ERR_BUFFER_TOO_SMALL;
    }
    memcpy(out, &st->counter, sizeof(int64_t));
    if (written != nullptr) {
        *written = sizeof(int64_t);
    }
    return NOVA_EXT_OK;
}
static int32_t MockExtRestore(void* inst, void*, const uint8_t* bytes, uint32_t size) {
    auto* st = static_cast<MockExtLangState*>(inst);
    if (size == sizeof(int64_t) && bytes != nullptr) {
        memcpy(&st->counter, bytes, sizeof(int64_t));
    }
    return NOVA_EXT_OK;
}

static MockExtLangState gMockExtV1{};
static MockExtLangState gMockExtV2{};

static int32_t MockExtEntryV1(const NovaExtensionInitInfo* info) {
    auto regFn = reinterpret_cast<NovaLanguageRegisterFn>(info->get_proc_address("nova_language_register_v1"));
    if (regFn == nullptr) {
        return NOVA_EXT_ERR_MISSING_SYMBOL;
    }
    NovaLanguageTableV1 tbl{};
    tbl.struct_size = sizeof(NovaLanguageTableV1);
    tbl.abi_major = NOVA_EXT_ABI_MAJOR;
    tbl.abi_minor = NOVA_EXT_ABI_MINOR;
    tbl.capabilities = NOVA_LANG_CAP_HOT_RELOAD | NOVA_LANG_CAP_STATE_MIGRATION;
    tbl.language_name = "mock_c22";
    tbl.language_name_len = 8u;
    tbl.extension = ".mc";
    tbl.extension_len = 3u;
    tbl.user_data = &gMockExtV1;
    tbl.create = &MockExtCreateV1;
    tbl.destroy = &MockExtDestroy;
    tbl.call = &MockExtCall;
    tbl.get = &MockExtGet;
    tbl.set = &MockExtSet;
    tbl.snapshot = &MockExtSnap;
    tbl.restore = &MockExtRestore;
    return regFn(info->library_token, &tbl);
}

static int32_t MockExtEntryV2(const NovaExtensionInitInfo* info) {
    auto regFn = reinterpret_cast<NovaLanguageRegisterFn>(info->get_proc_address("nova_language_register_v1"));
    if (regFn == nullptr) {
        return NOVA_EXT_ERR_MISSING_SYMBOL;
    }
    NovaLanguageTableV1 tbl{};
    tbl.struct_size = sizeof(NovaLanguageTableV1);
    tbl.abi_major = NOVA_EXT_ABI_MAJOR;
    tbl.abi_minor = NOVA_EXT_ABI_MINOR;
    tbl.capabilities = NOVA_LANG_CAP_HOT_RELOAD | NOVA_LANG_CAP_STATE_MIGRATION;
    tbl.language_name = "mock_c22";
    tbl.language_name_len = 8u;
    tbl.extension = ".mc";
    tbl.extension_len = 3u;
    tbl.user_data = &gMockExtV2;
    tbl.create = &MockExtCreateV2;
    tbl.destroy = &MockExtDestroy;
    tbl.call = &MockExtCall;
    tbl.get = &MockExtGet;
    tbl.set = &MockExtSet;
    tbl.snapshot = &MockExtSnap;
    tbl.restore = &MockExtRestore;
    return regFn(info->library_token, &tbl);
}

void TestC2202TwoPhaseScriptAndExtensionReload() noexcept {
    printf("[Test 14] C22-02 two-phase DasScriptHost2D reload (C20-01) & NovaExtensionSlot drain (C21-01)...\n");
    HeapAllocator heap;
    AllocatorContext alloc = heap.Context();
    {
        auto devRes = MakeNullDevice(alloc);
        R2D_CHECK(devRes.IsOk());
#if defined(NOVA_RUNTIME2D_HAS_DASCRIPT) && (NOVA_RUNTIME2D_HAS_DASCRIPT == 1)
        NullDevice& dev = *devRes.Value();

        // Part A: C20-01 DasScriptHost2D PrepareReload / CommitPreparedReload / CancelPreparedReload via Runtime2DApp.
        static const char* kScriptV1 =
            "options gen2\nrequire nova_runtime2d\n[export]\ndef on_step(var ctx: Runtime2DStepCtx) {\n"
            "  var c = get_field(ctx, 1l, 0l)\n"
            "  set_field(ctx, 1l, c + 1l)\n"
            "  add_score(ctx, 2)\n"
            "}\n";
        static const char* kScriptV2 =
            "options gen2\nrequire nova_runtime2d\n[export]\ndef on_step(var ctx: Runtime2DStepCtx) {\n"
            "  var c = get_field(ctx, 1l, 0l)\n"
            "  set_field(ctx, 1l, c + 1l)\n"
            "  add_score(ctx, 10)\n"
            "}\n";
        static const char* kScriptBroken =
            "options gen2\nrequire nova_runtime2d\n[export]\ndef on_step(var ctx: Runtime2DStepCtx) { @@@ }\n";

        DasScriptHost2D host;
        R2D_CHECK(host.Initialize(alloc).IsOk());

        Runtime2DApp app;
        ProjectConfig cfg{};
        cfg.allocator = alloc;
        cfg.device = &dev;
        cfg.gameId = StringView("c22_02_reload_tx");
        cfg.driverPolicy = DriverSelectionPolicy::ExplicitRequired;
        cfg.simulationMode = SimulationMode::ScriptDriven;
        cfg.simulationModeExplicit = true;
        cfg.scriptHost = &host;
        cfg.dasScriptName = StringView("v1.das");
        cfg.dasScriptSource = StringView(kScriptV1);
        cfg.enableUi = false;
        R2D_CHECK(app.Initialize(cfg).IsOk());
        R2D_CHECK(app.StepFixedTicks(2u).IsOk());
        dev.CompleteSubmissionsUpTo(dev.LastSubmittedToken().value);
        R2D_CHECK(app.Snapshot().score == 4);

        struct DasTwoPhaseCtx {
            DasScriptHost2D* host = nullptr;
            StringView name{};
            StringView src{};
            bool rejectValidate = false;
            uint32_t cancelCalls = 0u;
        };

        auto runDasReload = [&](DasTwoPhaseCtx& rctx) -> Result<void> {
            StepBoundaryReloadOps ops{};
            ops.context = &rctx;
            ops.prepare = [](void* raw, uint64_t) noexcept -> Result<void> {
                auto* c = static_cast<DasTwoPhaseCtx*>(raw);
                return c->host->PrepareReload(c->name, c->src);
            };
            ops.validate = [](void* raw) noexcept -> Result<void> {
                auto* c = static_cast<DasTwoPhaseCtx*>(raw);
                if (c->rejectValidate) {
                    return Result<void>::Failure(Error{ErrorCode::IncompatibleContent, StringView("Test"),
                                                       StringView("injected validate reject"), 1u});
                }
                return Result<void>::Success();
            };
            ops.publish = [](void* raw, uint64_t) noexcept -> Result<void> {
                auto* c = static_cast<DasTwoPhaseCtx*>(raw);
                return c->host->CommitPreparedReload();
            };
            ops.abort = [](void* raw) noexcept {
                auto* c = static_cast<DasTwoPhaseCtx*>(raw);
                ++c->cancelCalls;
                c->host->CancelPreparedReload();
            };
            return app.ExecuteStepBoundaryReload(ops);
        };

        // 1. Broken candidate -> PrepareReload fails, V1 continues cleanly.
        DasTwoPhaseCtx badCtx{&host, StringView("bad.das"), StringView(kScriptBroken), false, 0u};
        R2D_CHECK(runDasReload(badCtx).IsErr());
        R2D_CHECK(!host.HasPreparedReload());
        R2D_CHECK(app.StepFixedTicks(1u).IsOk());
        dev.CompleteSubmissionsUpTo(dev.LastSubmittedToken().value);
        R2D_CHECK(app.Snapshot().score == 6);

        // 2. Valid candidate rejected at validate phase -> CancelPreparedReload called, V1 stays active!
        DasTwoPhaseCtx rejCtx{&host, StringView("v2.das"), StringView(kScriptV2), true, 0u};
        R2D_CHECK(runDasReload(rejCtx).Code() == ErrorCode::IncompatibleContent);
        R2D_CHECK(rejCtx.cancelCalls == 1u && !host.HasPreparedReload());
        R2D_CHECK(app.StepFixedTicks(1u).IsOk());
        dev.CompleteSubmissionsUpTo(dev.LastSubmittedToken().value);
        R2D_CHECK(app.Snapshot().score == 8);

        // 3. Valid two-phase reload -> zero-alloc CommitPreparedReload at step boundary, preserves field 1 (4 -> 5)!
        DasTwoPhaseCtx okCtx{&host, StringView("v2.das"), StringView(kScriptV2), false, 0u};
        R2D_CHECK(runDasReload(okCtx).IsOk());
        R2D_CHECK(!host.HasPreparedReload() && host.CurrentVersion() >= 2u);
        R2D_CHECK(app.Snapshot().scriptVersion == host.CurrentVersion());
        R2D_CHECK(app.ExportWorldSnapshot().scriptVersion == host.CurrentVersion());
        R2D_CHECK(app.StepFixedTicks(1u).IsOk());
        dev.CompleteSubmissionsUpTo(dev.LastSubmittedToken().value);
        R2D_CHECK(app.Snapshot().score == 18); // 8 + 10 from V2
        const WorldSnapshotData postReload = app.ExportWorldSnapshot();
        R2D_CHECK(postReload.scriptFieldCount == 1u && postReload.scriptFields[0].value == 5);

#else
        // Exercise extension transactions even when the optional script bridge is absent.
        Runtime2DApp app;
        ProjectConfig cfg{};
        cfg.allocator = alloc;
        cfg.device = devRes.Value().Get();
        cfg.gameId = StringView("c22_02_reload_ext");
        cfg.enableUi = false;
        test::UseArena(cfg);
        R2D_CHECK(app.Initialize(cfg).IsOk());
#endif

        // Part B: C21-01 NovaExtensionSlot cross-generation Stop -> Drain -> Abort -> Return -> Publish -> Cleanup.
        gMockExtV1 = MockExtLangState{1, 0};
        gMockExtV2 = MockExtLangState{2, 0};
        NovaExtensionSlot slot{};
        NovaExtensionIdentity hostId{};
        hostId.major = NOVA_EXT_ABI_MAJOR;
        hostId.minor = NOVA_EXT_ABI_MINOR;
        hostId.schema_version = 1u;
        memcpy(hostId.sha256, "a880e662a9fac13a5cbb6b7c65dbfb6738630e11653f68ad7e85cbbb0b147698", 65u);

        NovaExtensionImage imgV1{};
        imgV1.entry = &MockExtEntryV1;
        imgV1.identity = hostId;
        imgV1.library = &gMockExtV1;
        NovaExtensionState freshV1State{};
        freshV1State.language = "mock_c22";
        freshV1State.language_length = 8u;
        freshV1State.bytes = nullptr;
        freshV1State.size = 0u;
        R2D_CHECK(NovaExtension_Prepare(&slot, &hostId, &imgV1, &freshV1State, 1u, 1u) == NOVA_EXT_OK);
        R2D_CHECK(NovaExtension_Stop(&slot) == NOVA_EXT_OK);
        R2D_CHECK(NovaExtension_Drain(&slot) == NOVA_EXT_OK);
        R2D_CHECK(NovaExtension_Publish(&slot, 1u) == NOVA_EXT_OK);
        R2D_CHECK(slot.revision == 1u);

        // Acquire active lease on V1 and invoke call (+10).
        NovaExtensionLease lease{};
        const int32_t acqV1 = NovaExtension_Acquire(&slot, 0u, &lease);
        R2D_CHECK(acqV1 == NOVA_EXT_OK && lease.table != nullptr);
        NovaValue callOut{};
        if (acqV1 == NOVA_EXT_OK && lease.table != nullptr) {
            R2D_CHECK(lease.table->call(lease.instance, lease.table->user_data, "step", 4u, nullptr, 0u, &callOut) ==
                      NOVA_EXT_OK);
            R2D_CHECK(callOut.int_value == 10);
        }

        struct ExtReloadCtx {
            NovaExtensionSlot* slot = nullptr;
            const NovaExtensionIdentity* hostId = nullptr;
            NovaExtensionImage img{};
            uint8_t stateBytes[8]{};
            NovaExtensionState st{};
        } extCtx{};
        extCtx.slot = &slot;
        extCtx.hostId = &hostId;
        extCtx.img.entry = &MockExtEntryV2;
        extCtx.img.identity = hostId;
        extCtx.img.library = &gMockExtV2;
        uint32_t snapWritten = 0u;
        if (acqV1 == NOVA_EXT_OK && lease.table != nullptr) {
            R2D_CHECK(lease.table->snapshot(lease.instance, lease.table->user_data, extCtx.stateBytes, 8u,
                                            &snapWritten) == NOVA_EXT_OK);
        }
        extCtx.st.language = "mock_c22";
        extCtx.st.language_length = 8u;
        extCtx.st.bytes = extCtx.stateBytes;
        extCtx.st.size = snapWritten;

        StepBoundaryReloadOps extOps{};
        extOps.context = &extCtx;
        extOps.syncScriptFieldsAfterPublish = false;
        extOps.prepare = [](void* raw, uint64_t baseline) noexcept -> Result<void> {
            auto* c = static_cast<ExtReloadCtx*>(raw);
            NovaExtensionImage imgCopy = c->img;
            const int32_t st = NovaExtension_Prepare(c->slot, c->hostId, &imgCopy, &c->st, 1u, baseline);
            return st == NOVA_EXT_OK
                       ? Result<void>::Success()
                       : Result<void>::Failure(Error{ErrorCode::InvalidState, StringView("Ext"), StringView("prepare"), 1u});
        };
        extOps.stop = [](void* raw) noexcept -> Result<void> {
            auto* c = static_cast<ExtReloadCtx*>(raw);
            const int32_t st = NovaExtension_Stop(c->slot);
            return st == NOVA_EXT_OK
                       ? Result<void>::Success()
                       : Result<void>::Failure(Error{ErrorCode::InvalidState, StringView("Ext"), StringView("stop"), 2u});
        };
        extOps.drain = [](void* raw) noexcept -> Result<void> {
            auto* c = static_cast<ExtReloadCtx*>(raw);
            const int32_t st = NovaExtension_Drain(c->slot);
            return st == NOVA_EXT_OK
                       ? Result<void>::Success()
                       : Result<void>::Failure(Error{ErrorCode::InvalidState, StringView("Ext"), StringView("drain_busy"), 3u});
        };
        extOps.publish = [](void* raw, uint64_t baseline) noexcept -> Result<void> {
            auto* c = static_cast<ExtReloadCtx*>(raw);
            const int32_t st = NovaExtension_Publish(c->slot, baseline);
            return st == NOVA_EXT_OK
                       ? Result<void>::Success()
                       : Result<void>::Failure(Error{ErrorCode::VersionMismatch, StringView("Ext"), StringView("publish"), 4u});
        };
        extOps.abort = [](void* raw) noexcept {
            auto* c = static_cast<ExtReloadCtx*>(raw);
            (void)NovaExtension_Abort(c->slot);
        };
        extOps.cleanup = [](void* raw) noexcept -> Result<void> {
            auto* c = static_cast<ExtReloadCtx*>(raw);
            const int32_t st = NovaExtension_Cleanup(c->slot);
            return st == NOVA_EXT_OK
                       ? Result<void>::Success()
                       : Result<void>::Failure(Error{ErrorCode::InternalError, StringView("Ext"), StringView("cleanup"), 5u});
        };

        // While lease is active: Drain MUST return Err (INVALID_STATE), Abort resumes V1, revision remains 1!
        R2D_CHECK(app.ExecuteStepBoundaryReload(extOps).Code() == ErrorCode::InvalidState);
        R2D_CHECK(slot.revision == 1u && slot.stopped == 0u);

        // Return lease, then re-run step-boundary reload -> Drain OK -> Publish (revision 2) -> Cleanup OK!
        R2D_CHECK(NovaExtension_Return(&lease) == NOVA_EXT_OK);
        R2D_CHECK(app.ExecuteStepBoundaryReload(extOps).IsOk());
        R2D_CHECK(slot.revision == 2u && slot.retired == nullptr);

        // Verify V2 inherited state (10) and executes V2 logic (+20 -> 30)!
        NovaExtensionLease leaseV2{};
        const int32_t acqV2 = NovaExtension_Acquire(&slot, 0u, &leaseV2);
        R2D_CHECK(acqV2 == NOVA_EXT_OK && leaseV2.table != nullptr);
        if (acqV2 == NOVA_EXT_OK && leaseV2.table != nullptr) {
            R2D_CHECK(leaseV2.table->call(leaseV2.instance, leaseV2.table->user_data, "step", 4u, nullptr, 0u,
                                          &callOut) == NOVA_EXT_OK);
            R2D_CHECK(callOut.int_value == 30);
            R2D_CHECK(NovaExtension_Return(&leaseV2) == NOVA_EXT_OK);
        }
        R2D_CHECK(NovaExtension_Unload(&slot) == NOVA_EXT_OK);
        R2D_CHECK(NovaExtension_Cleanup(&slot) == NOVA_EXT_OK);

        app.Shutdown();
#if defined(NOVA_RUNTIME2D_HAS_DASCRIPT) && (NOVA_RUNTIME2D_HAS_DASCRIPT == 1)
        host.Shutdown();
#endif
    }
    R2D_CHECK(heap.ActiveCount() == 0u && heap.ActiveBytes() == 0u && heap.InvalidDeallocationCount() == 0u);
}

// ============================================================================
// Test 15: C22-02 Minimal Recovery Comparison (docs/runtime-2d.md §22: All 7 Counterexamples)
//   (1) Step 2 script execution failure
//   (2) Step 2 last-batch (>32 actors) structural/hierarchy update failure
//   (3) Step 2 visibility job merge failure
//   (4) Step 2 PostUpdate successor plugin callback failure
//   (5) Reset export failure (pre-reset & post-reset)
//   (6) Recovery import failure -> World Quarantine -> explicit snapshot recovery
//   (7) Render failure after Step 3 -> preserves 3 steps, Tick(0) redraws with 0 duplicate events
//   Cases (1)-(4): commit ONLY Step 1; fix fault -> Tick(0) matches fault-free 3-step run BIT-FOR-BIT!
// ============================================================================
void TestC2202MinimalRecoveryComparison() noexcept {
    printf("[Test 15] C22-02 minimal recovery comparison (7 counterexamples + Tick(0) bit-exact parity + quarantine)...\n");

    struct ControllableScriptHost final : IScriptHost2D {
        ScriptFieldKV fields[kMaxScriptFields]{};
        uint32_t fieldCount = 1u;
        uint32_t version = 1u;
        uint64_t stepCalls = 0u;
        uint64_t resetCalls = 0u;
        uint64_t failStepOnTick = 0u;
        bool failExport = false;
        bool failExportAfterReset = false;
        bool failImport = false;
        bool reportOversizeExport = false;
        bool reportDuplicateExport = false;
        Runtime2DApp* injectLocaleRollback = nullptr;
        uint32_t importsUntilFault = 0u;
        bool resetJustRan = false;

        ControllableScriptHost() noexcept {
            fields[0] = ScriptFieldKV{1u, 100};
            fieldCount = 1u;
        }

        Result<void> LoadSource(StringView, StringView) noexcept override { return Result<void>::Success(); }
        Result<void> TryReload(StringView, StringView) noexcept override {
            ++version;
            return Result<void>::Success();
        }
        Result<void> Step(const ScriptTickInput& in, ScriptTickOutput& out) noexcept override {
            out = ScriptTickOutput{};
            if (failStepOnTick != 0u && in.simTick == failStepOnTick) {
                fields[0].value += 800;  // Host changed state before a failed return.
                return Result<void>::Failure(
                    Error{ErrorCode::InvalidState, StringView("MockScript"), StringView("injected_step_fail"), 2u});
            }
            ++stepCalls;
            fields[0].value += (in.primaryPressed ? 10 : 1) + (in.jumpPressed ? 5 : 0);
            out.scoreDelta = static_cast<int32_t>(in.primaryPressed ? 10 : 1);
            out.progressDelta = in.jumpPressed ? 3 : 1;
            out.scriptVersion = version;
            return Result<void>::Success();
        }
        Result<void> ExportState(Span<ScriptFieldKV> outFields, uint32_t& outCount) const noexcept override {
            if (reportDuplicateExport && outFields.Size() >= 2u) {
                outFields[0] = ScriptFieldKV{1u, -77};
                outFields[1] = ScriptFieldKV{1u, -88};
                outCount = 2u;
                return {};
            }
            if (reportOversizeExport) {
                // A dishonest count must be rejected without reading beyond the caller's span.
                outCount = kMaxScriptFields + 1u;
                return Result<void>::Success();
            }
            if (failExport || (failExportAfterReset && resetJustRan)) {
                outCount = 0u;
                return Result<void>::Failure(
                    Error{ErrorCode::OutOfCapacity, StringView("MockScript"), StringView("injected_export_fail"), 3u});
            }
            if (outFields.Size() < fieldCount) {
                outCount = 0u;
                return Result<void>::Failure(
                    Error{ErrorCode::OutOfCapacity, StringView("MockScript"), StringView("buffer too small"), 3u});
            }
            for (uint32_t i = 0u; i < fieldCount; ++i) {
                outFields[i] = fields[i];
            }
            outCount = fieldCount;
            return Result<void>::Success();
        }
        Result<void> ImportState(Span<const ScriptFieldKV> inFields) noexcept override {
            // First import installs the candidate. Only the undo import arms the HUD fault.
            if (injectLocaleRollback && importsUntilFault != 0u && --importsUntilFault == 0u) {
                injectLocaleRollback->SetHudLastFieldFaultForTest(true);
            }
            if (failImport) {
                return Result<void>::Failure(
                    Error{ErrorCode::InternalError, StringView("MockScript"), StringView("injected_import_fail"), 4u});
            }
            if (inFields.Size() > kMaxScriptFields) {
                return Result<void>::Failure(
                    Error{ErrorCode::OutOfCapacity, StringView("MockScript"), StringView("too many fields"), 4u});
            }
            fieldCount = static_cast<uint32_t>(inFields.Size());
            for (uint32_t i = 0u; i < fieldCount; ++i) {
                fields[i] = inFields[i];
            }
            resetJustRan = false;
            return Result<void>::Success();
        }
        Result<void> Reset() noexcept override {
            ++resetCalls;
            fields[0] = ScriptFieldKV{1u, 100};
            fieldCount = 1u;
            resetJustRan = true;
            return Result<void>::Success();
        }
        uint32_t CurrentVersion() const noexcept override { return version; }
        uint32_t BindingFailureCount() const noexcept override { return 0u; }
    };

    // Custom simulation with 40 actors (> DeferredQueue::kInlineCapacity=32) + parent-child chain.
    struct RecoveryBatchSim final : IGameSimulation {
        uint64_t failStructureOnTick = 0u;
        uint64_t resetCalls = 0u;

        Result<void> OnReset(WorldSnapshotData& state, uint32_t levelId, StringView sceneName) noexcept override {
            ++resetCalls;
            state.levelId = levelId == 0u ? 1u : levelId;
            if (sceneName.Data() != nullptr && sceneName.Size() > 0u) {
                const size_t n = sceneName.Size() < 47u ? sceneName.Size() : 47u;
                memcpy(state.sceneName, sceneName.Data(), n);
                state.sceneName[n] = '\0';
            }
            state.simTick = 0u;
            state.score = 0;
            state.levelProgress = 0;
            state.actionCount = 0u;
            state.jumpCount = 0u;
            state.cameraX = 320.0f;
            state.cameraY = 192.0f;
            state.cameraZoom = 1.0f;
            state.cameraRotation = 0.0f;
            state.actorCount = 40u;
            for (uint32_t i = 0u; i < 40u; ++i) {
                ActorState2D& a = state.actors[i];
                a = ActorState2D{};
                a.active = true;
                a.uuidHigh = 1u;
                a.uuidLow = 100u + i;
                a.parentUuidHigh = (i == 0u) ? 0u : 1u;
                a.parentUuidLow = (i == 0u) ? 0u : 100u;
                a.x = 60.0f + static_cast<float>(i % 10u) * 40.0f;
                a.y = 120.0f + static_cast<float>(i / 10u) * 40.0f;
                a.width = 16.0f;
                a.height = 16.0f;
            }
            return Result<void>::Success();
        }

        Result<void> OnFixedTick(WorldSnapshotData& state, const SimulationInput& in,
                                 const ScriptTickOutput* scriptOut) noexcept override {
            if (scriptOut != nullptr) {
                state.score += scriptOut->scoreDelta;
                state.levelProgress += scriptOut->progressDelta;
            }
            if (in.jumpJustPressed || in.jumpBuffered) {
                ++state.jumpCount;
            }
            if (in.primaryJustPressed) {
                ++state.actionCount;
            }
            // Replace all 40 actors (>32 batch!) deterministically every step.
            const uint64_t epoch = state.simTick + 10u;
            for (uint32_t i = 0u; i < 40u; ++i) {
                ActorState2D& a = state.actors[i];
                a.uuidHigh = epoch;
                a.uuidLow = 100u + i;
                a.parentUuidHigh = (i == 0u) ? 0u : epoch;
                a.parentUuidLow = (i == 0u) ? 0u : 100u;
                a.x += in.move.x * 12.0f + 1.5f;
                a.y += in.move.y * 12.0f;
            }
            // Inject last-batch structural/hierarchy cycle on the 40th actor!
            if (failStructureOnTick != 0u && state.simTick == failStructureOnTick) {
                state.actors[0].parentUuidHigh = epoch;
                state.actors[0].parentUuidLow = 139u;
                state.actors[39].parentUuidHigh = epoch;
                state.actors[39].parentUuidLow = 100u;
            }
            state.cameraX += in.move.x * 4.0f;
            return Result<void>::Success();
        }
    };

    struct HookState {
        uint64_t failVisOnTick = 0u;
        uint64_t failPostUpdateOnTick = 0u;
        uint32_t postUpdateCalls = 0u;
    };

    struct RunResult {
        RuntimeSnapshot snap{};
        WorldSnapshotData ws{};
        uint64_t worldHash = 0u;
        FixedStepFrameReport firstReport{};
        FixedStepFrameReport resumeReport{};
        uint64_t committedSteps = 0u;
        uint64_t rolledBackSteps = 0u;
        uint64_t scriptStepCalls = 0u;
    };

    auto runThreeStepScenario = [&](int faultKind) -> RunResult {
        RunResult rr{};
        HeapAllocator heap;
        AllocatorContext alloc = heap.Context();
        {
            auto devRes = MakeNullDevice(alloc);
            R2D_CHECK(devRes.IsOk());
            NullDevice& dev = *devRes.Value();

            ControllableScriptHost scriptHost;
            RecoveryBatchSim sim;
            HookState hooks{};

            if (faultKind == 1) {
                scriptHost.failStepOnTick = 2u;
            } else if (faultKind == 2) {
                sim.failStructureOnTick = 2u;
            } else if (faultKind == 3) {
                hooks.failVisOnTick = 2u;
            } else if (faultKind == 4) {
                hooks.failPostUpdateOnTick = 2u;
            }

            Runtime2DApp app;
            ProjectConfig cfg{};
            cfg.allocator = alloc;
            cfg.device = &dev;
            cfg.gameId = StringView("c22_02_min_rec");
            cfg.enableCompatibilityEmitter = true;  // Compare actual particles across all five retry paths.
            cfg.driverPolicy = DriverSelectionPolicy::ExplicitRequired;
            cfg.simulationMode = SimulationMode::CustomSimulation;
            cfg.simulationModeExplicit = true;
            cfg.simulation = &sim;
            cfg.scriptHost = &scriptHost;
            cfg.enableUi = false;
            cfg.visibilityJobHookContext = &hooks;
            cfg.visibilityJobHook = [](void* raw, uint64_t attemptTick, uint32_t actorIdx) noexcept -> Result<void> {
                auto* h = static_cast<HookState*>(raw);
                if (h->failVisOnTick != 0u && attemptTick == h->failVisOnTick && actorIdx == 39u) {
                    return Result<void>::Failure(
                        Error{ErrorCode::InternalError, StringView("VisJob"), StringView("injected_vis_merge_fail"), 39u});
                }
                return Result<void>::Success();
            };
            cfg.postUpdatePluginContext = &hooks;
            cfg.postUpdatePluginHook = [](void* raw, uint64_t attemptTick) noexcept -> Result<void> {
                auto* h = static_cast<HookState*>(raw);
                ++h->postUpdateCalls;
                if (h->failPostUpdateOnTick != 0u && attemptTick == h->failPostUpdateOnTick) {
                    return Result<void>::Failure(Error{ErrorCode::InternalError, StringView("PostPlugin"),
                                                       StringView("injected_post_update_tail_fail"), 2u});
                }
                return Result<void>::Success();
            };
            R2D_CHECK(app.Initialize(cfg).IsOk());

            // Identical input across all runs: hold KeyD + tap KeySpace + tap KeyJ.
            R2D_CHECK(app.FeedKey(KeyD, true, false, 10000u).IsOk());
            R2D_CHECK(app.FeedKey(KeySpace, true, false, 10100u).IsOk());
            R2D_CHECK(app.FeedKey(KeyJ, true, false, 10200u).IsOk());

            if (faultKind == 7) {
                // Inject render failure using an invalid override color view handle (all 3 fixed steps succeed first).
                app.SetOverrideColorView(rhi::TextureViewHandle(UINT64_C(0x000003E7000003E7)));
            }

            Result<void> firstAdv = app.AdvanceFrame(3.0 * kDefaultFixedDt);
            rr.firstReport = app.LastFrameReport();
            if (faultKind == 0) {
                R2D_CHECK(firstAdv.IsOk());
            } else {
                R2D_CHECK(firstAdv.IsErr());
            }

            if (faultKind >= 1 && faultKind <= 4) {
                // MUST have committed ONLY Step 1 and rolled back Step 2!
                R2D_CHECK(rr.firstReport.committedSteps == 1u);
                R2D_CHECK(rr.firstReport.startTick == 0u && rr.firstReport.endTick == 1u);
                R2D_CHECK(rr.firstReport.hasError && rr.firstReport.failedAttemptTick == 2u);
                R2D_CHECK(app.Snapshot().simTick == 1u && app.Snapshot().kernelTick == 1u);
                R2D_CHECK(app.Snapshot().vfxStepCount == 1u);
                R2D_CHECK(app.CommittedStepCount() == 1u && app.RolledBackStepCount() == 1u);
                if (faultKind == 1 || faultKind == 2) {
                    R2D_CHECK(rr.firstReport.failedStage == 1u); // Stage::FixedUpdate
                } else {
                    R2D_CHECK(rr.firstReport.failedStage == 3u); // Stage::PostUpdate
                }

                // Clear fault and resume remaining 2 steps with Tick(0) (ZERO additional time, ZERO re-fed keys)!
                scriptHost.failStepOnTick = 0u;
                sim.failStructureOnTick = 0u;
                hooks.failVisOnTick = 0u;
                hooks.failPostUpdateOnTick = 0u;
                R2D_CHECK(app.AdvanceFrame(0.0).IsOk());
                rr.resumeReport = app.LastFrameReport();
                R2D_CHECK(rr.resumeReport.committedSteps == 2u && rr.resumeReport.endTick == 3u);
            } else if (faultKind == 7) {
                // Render failure after Step 3: ALL 3 fixed steps preserved, ZERO rollbacks!
                R2D_CHECK(rr.firstReport.committedSteps == 3u && rr.firstReport.endTick == 3u);
                R2D_CHECK(rr.firstReport.hasError && rr.firstReport.failedStage == 5u); // Stage::Render
                R2D_CHECK(rr.firstReport.failedAttemptTick == 3u);
                R2D_CHECK(app.CommittedStepCount() == 3u && app.RolledBackStepCount() == 0u);
                const uint64_t stepsBeforeRedraw = scriptHost.stepCalls;
                const uint64_t hashBeforeRedraw = app.ComputeWorldStateHash();
                // Clear render fault and redraw via Tick(0): ZERO duplicate simulation/script events!
                app.SetOverrideColorView(rhi::TextureViewHandle{});
                R2D_CHECK(app.AdvanceFrame(0.0).IsOk());
                rr.resumeReport = app.LastFrameReport();
                R2D_CHECK(rr.resumeReport.committedSteps == 0u && rr.resumeReport.endTick == 3u);
                R2D_CHECK(scriptHost.stepCalls == stepsBeforeRedraw);
                R2D_CHECK(app.ComputeWorldStateHash() == hashBeforeRedraw);
            }

            dev.CompleteSubmissionsUpTo(dev.LastSubmittedToken().value);
            rr.snap = app.Snapshot();
            rr.ws = app.ExportWorldSnapshot();
            rr.worldHash = app.ComputeWorldStateHash();
            rr.committedSteps = app.CommittedStepCount();
            rr.rolledBackSteps = app.RolledBackStepCount();
            rr.scriptStepCalls = scriptHost.stepCalls;
            app.Shutdown();
        }
        R2D_CHECK(heap.ActiveCount() == 0u && heap.ActiveBytes() == 0u && heap.InvalidDeallocationCount() == 0u);
        return rr;
    };

    // Baseline fault-free 3-step trajectory
    const RunResult baseline = runThreeStepScenario(0);
    R2D_CHECK(baseline.snap.vfxAliveParticles > 0u);
    R2D_CHECK(baseline.snap.simTick == 3u && baseline.snap.kernelTick == 3u && baseline.snap.vfxStepCount == 3u);
    R2D_CHECK(baseline.worldHash != 0u && baseline.snap.score > 0 && baseline.ws.scriptFieldCount == 1u);

    // Compare Counterexamples (1), (2), (3), (4), and (7) bit-for-bit against fault-free baseline!
    const int parityKinds[5] = {1, 2, 3, 4, 7};
    for (uint32_t i = 0u; i < 5u; ++i) {
        const RunResult cur = runThreeStepScenario(parityKinds[i]);
        R2D_CHECK(cur.snap.simTick == baseline.snap.simTick);
        R2D_CHECK(cur.snap.kernelTick == baseline.snap.kernelTick);
        R2D_CHECK(cur.snap.score == baseline.snap.score);
        R2D_CHECK(cur.snap.levelProgress == baseline.snap.levelProgress);
        R2D_CHECK(cur.snap.vfxStepCount == baseline.snap.vfxStepCount);
        R2D_CHECK(cur.snap.vfxAliveParticles == baseline.snap.vfxAliveParticles);
        R2D_CHECK(cur.snap.lastRenderStats.visibilityHash == baseline.snap.lastRenderStats.visibilityHash);
        R2D_CHECK(cur.ws.scriptFieldCount == baseline.ws.scriptFieldCount);
        R2D_CHECK(cur.ws.scriptFields[0].value == baseline.ws.scriptFields[0].value);
        R2D_CHECK(cur.worldHash == baseline.worldHash);
        R2D_CHECK(cur.committedSteps == 3u);
        printf("  recovery_case=%d hash=%016" PRIx64 " match=%u vfxAlive=%u score=%d field0=%lld\n", parityKinds[i],
               cur.worldHash, cur.worldHash == baseline.worldHash ? 1u : 0u, cur.snap.vfxAliveParticles, cur.snap.score,
               static_cast<long long>(cur.ws.scriptFields[0].value));
    }

#if defined(NOVA_RUNTIME2D_HAS_UI) && NOVA_RUNTIME2D_HAS_UI
    // C22: replacing a world fails after the candidate locale was accepted.
    // A second failure restoring the HUD must quarantine the old world until recovery.
    const auto failLocaleUndo = [](bool recoverByRestart) noexcept {
        HeapAllocator heap;
        {
            auto devRes = MakeNullDevice(heap.Context());
            R2D_CHECK(devRes.IsOk());
            if (devRes.IsErr()) return;
            ControllableScriptHost host;
            RecoveryBatchSim sim;
            Runtime2DApp app;
            ProjectConfig cfg{};
            cfg.allocator = heap.Context();
            cfg.device = devRes.Value().Get();
            cfg.gameId = StringView("c22_locale_undo");
            cfg.driverPolicy = DriverSelectionPolicy::ExplicitRequired;
            cfg.simulationMode = SimulationMode::CustomSimulation;
            cfg.simulationModeExplicit = true;
            cfg.simulation = &sim;
            cfg.scriptHost = &host;
            cfg.enableUi = true;
            test::UseArenaHud(cfg);
            cfg.initialLocale = StringView("zh-Hans");
            R2D_CHECK(app.Initialize(cfg).IsOk());
            if (!app.IsInitialized()) return;
            const auto old = app.ExportWorldSnapshot();
            const auto oldKey = app.ActiveWorldKey();
            const auto oldHash = app.ComputeWorldStateHash();
            const auto oldGen = app.LocaleGeneration();
            auto next = old;
            memcpy(next.activeLocale, "en-US", sizeof("en-US"));
            ++next.score;
            host.injectLocaleRollback = &app;
            host.importsUntilFault = 2u;
            app.SetVfxRebuildFaultForTest(true);
            const auto failed = app.ApplyWorldSnapshot(next);
            app.SetHudLastFieldFaultForTest(false);
            host.injectLocaleRollback = nullptr;
            R2D_CHECK(failed.IsErr() && host.importsUntilFault == 0u);
            R2D_CHECK(app.LocaleGeneration() > oldGen && app.LastLocalePrepareBoundWrites() == 6u);
            R2D_CHECK(app.ActiveWorldKey() == oldKey && app.IsWorldQuarantined());
            R2D_CHECK(app.LastRecoveryError().code != ErrorCode::Ok);
            R2D_CHECK(app.ComputeWorldStateHash() == 0u);
            R2D_CHECK(app.TryExportWorldSnapshot().Code() == ErrorCode::InvalidState);
            R2D_CHECK(app.StepFixedTicks(1u).Code() == ErrorCode::InvalidState);
            const auto recovery = recoverByRestart ? app.Restart() : app.ApplyWorldSnapshot(old);
            R2D_CHECK(recovery.IsOk());
            R2D_CHECK(!app.Snapshot().hasFatalError && app.LastError().IsEmpty());
            R2D_CHECK(strcmp(app.Snapshot().activeLocale, "zh-Hans") == 0);
            R2D_CHECK(!app.IsWorldQuarantined() && app.ComputeWorldStateHash() == oldHash);
            R2D_CHECK(app.GetLocalizedText(StringView("hud.btn.restart")) == StringView("重置"));
            R2D_CHECK(app.HudLocaleAppliedGeneration() == app.LocaleGeneration());
            R2D_CHECK(app.WindowStackLocaleAppliedGeneration() == app.LocaleGeneration());
            R2D_CHECK(app.StepFixedTicks(1u).IsOk() && app.Snapshot().simTick == old.simTick + 1u);
            app.Shutdown();
        }
        R2D_CHECK(heap.ActiveCount() == 0u && heap.ActiveBytes() == 0u && heap.InvalidDeallocationCount() == 0u);
    };
    failLocaleUndo(false);
    failLocaleUndo(true);
#endif

    // Counterexample (5): Reset export failure (pre-reset & post-reset) + Counterexample (6): Recovery import failure
    // triggering World Quarantine and explicit snapshot recovery!
    {
        HeapAllocator heap;
        AllocatorContext alloc = heap.Context();
        {
            auto devRes = MakeNullDevice(alloc);
            R2D_CHECK(devRes.IsOk());
            NullDevice& dev = *devRes.Value();

            ControllableScriptHost scriptHost;
            RecoveryBatchSim sim;
            Runtime2DApp app;
            ProjectConfig cfg{};
            cfg.allocator = alloc;
            cfg.device = &dev;
            cfg.gameId = StringView("c22_02_quarantine");
            cfg.driverPolicy = DriverSelectionPolicy::ExplicitRequired;
            cfg.simulationMode = SimulationMode::CustomSimulation;
            cfg.simulationModeExplicit = true;
            cfg.simulation = &sim;
            cfg.scriptHost = &scriptHost;
            cfg.enableUi = false;
            R2D_CHECK(app.Initialize(cfg).IsOk());

            // A failed reset keeps the diagnostic on its world. The next successful
            // reset must not require a timer tick to clear that world's panic.
            scriptHost.failStepOnTick = 1u;
            const auto failedWorld = app.ActiveWorldKey();
            R2D_CHECK(app.StepFixedTicks(1u).IsErr());
            R2D_CHECK(app.Snapshot().hasFatalError && !app.LastError().IsEmpty());
            scriptHost.failStepOnTick = 0u;
            scriptHost.failExport = true;
            R2D_CHECK(app.Restart().IsErr() && app.ActiveWorldKey() == failedWorld);
            R2D_CHECK(app.Snapshot().hasFatalError);
            scriptHost.failExport = false;
            R2D_CHECK(app.Restart().IsOk() && app.ActiveWorldKey() != failedWorld);
            R2D_CHECK(!app.Snapshot().hasFatalError && app.LastError().IsEmpty() && app.Snapshot().simTick == 0u);
            R2D_CHECK(app.RenderFrame().IsOk() && !app.Snapshot().hasFatalError);
            dev.CompleteSubmissionsUpTo(dev.LastSubmittedToken().value);

            R2D_CHECK(app.StepFixedTicks(1u).IsOk());
            const Result<WorldSnapshotData> validStep1Res = app.TryExportWorldSnapshot();
            R2D_CHECK(validStep1Res.IsOk());
            const WorldSnapshotData validStep1 = validStep1Res.Value();
            const uint64_t step1Hash = app.ComputeWorldStateHash();
            const uint64_t step1WorldKey = app.ActiveWorldKey();
            const uint64_t simResetsBefore = sim.resetCalls;
            const uint64_t scriptResetsBefore = scriptHost.resetCalls;

            // Oversize and duplicate exports must never become live metadata or rollback spans.
            scriptHost.reportOversizeExport = true;
            R2D_CHECK(app.TryExportWorldSnapshot().Code() == ErrorCode::OutOfCapacity);
            R2D_CHECK(app.ExportWorldSnapshot().scriptFieldCount == validStep1.scriptFieldCount);
            R2D_CHECK(app.Restart().Code() == ErrorCode::OutOfCapacity);
            R2D_CHECK(app.ApplyWorldSnapshot(validStep1).Code() == ErrorCode::OutOfCapacity);
            R2D_CHECK(app.StepFixedTicks(1u).Code() == ErrorCode::OutOfCapacity);
            scriptHost.reportOversizeExport = false;
            scriptHost.reportDuplicateExport = true;
            R2D_CHECK(app.TryExportWorldSnapshot().Code() == ErrorCode::DuplicateKey);
            R2D_CHECK(app.ExportWorldSnapshot().scriptFields[0].value == validStep1.scriptFields[0].value);
            R2D_CHECK(app.StepFixedTicks(1u).Code() == ErrorCode::DuplicateKey);
            scriptHost.reportDuplicateExport = false;
            R2D_CHECK(sim.resetCalls == simResetsBefore && scriptHost.resetCalls == scriptResetsBefore);
            R2D_CHECK(app.ActiveWorldKey() == step1WorldKey && app.ComputeWorldStateHash() == step1Hash);
            R2D_CHECK(app.TryExportWorldSnapshot().IsOk() && !app.IsWorldQuarantined());

            // (5a) Pre-reset ExportState failure: LoadLevel & Restart abort IMMEDIATELY without calling OnReset/Reset!
            scriptHost.failExport = true;
            R2D_CHECK(app.TryExportWorldSnapshot().IsErr());
            R2D_CHECK(app.LoadLevel(2u, StringView("stage_02")).Code() == ErrorCode::OutOfCapacity);
            R2D_CHECK(app.Restart().Code() == ErrorCode::OutOfCapacity);
            R2D_CHECK(sim.resetCalls == simResetsBefore && scriptHost.resetCalls == scriptResetsBefore);
            R2D_CHECK(app.ActiveWorldKey() == step1WorldKey && app.ComputeWorldStateHash() == step1Hash);
            // StepFixedTicks also aborts immediately when pre-step ExportState fails!
            R2D_CHECK(app.StepFixedTicks(1u).Code() == ErrorCode::OutOfCapacity);
            R2D_CHECK(app.Snapshot().simTick == 1u && !app.IsWorldQuarantined());
            scriptHost.failExport = false;

            // (5b) Post-Reset ExportState failure: rolls back script fields & preserves old world intact!
            scriptHost.failExportAfterReset = true;
            R2D_CHECK(app.LoadLevel(2u, StringView("stage_02")).Code() == ErrorCode::OutOfCapacity);
            R2D_CHECK(app.ActiveWorldKey() == step1WorldKey && app.ComputeWorldStateHash() == step1Hash);
            R2D_CHECK(scriptHost.fields[0].value == validStep1.scriptFields[0].value);
            scriptHost.failExportAfterReset = false;

            // (6) Recovery import failure -> WORLD QUARANTINE!
            // On step 2: scriptHost.Step() succeeds (mutates fields), then SyncPlanner fails (cycle),
            // AND rollback scriptHost.ImportState() ALSO fails -> MUST quarantine world!
            sim.failStructureOnTick = 2u;
            scriptHost.failImport = true;
            R2D_CHECK(app.StepFixedTicks(1u).IsErr());
            R2D_CHECK(app.IsWorldQuarantined());
            const FixedStepFrameReport qRep = app.LastFrameReport();
            R2D_CHECK(qRep.worldQuarantined && qRep.hasError && qRep.hasRecoveryError);
            R2D_CHECK(qRep.firstError.code == ErrorCode::CyclicDependency);
            R2D_CHECK(qRep.recoveryError.code == ErrorCode::InternalError);
            R2D_CHECK(app.LastRecoveryError().code == ErrorCode::InternalError);
            // MUST NOT compute fingerprint or export mixed state while quarantined!
            R2D_CHECK(app.ComputeWorldStateHash() == 0u);
            R2D_CHECK(app.Snapshot().worldStateHash == 0u);
            R2D_CHECK(app.TryExportWorldSnapshot().Code() == ErrorCode::InvalidState);
            // Subsequent fixed steps MUST be refused (0 steps dispatched) until explicit recovery!
            sim.failStructureOnTick = 0u;
            const uint64_t callsWhileQuarantined = scriptHost.stepCalls;
            R2D_CHECK(app.StepFixedTicks(1u).Code() == ErrorCode::InvalidState);
            R2D_CHECK(app.AdvanceFrame(kDefaultFixedDt).Code() == ErrorCode::InvalidState);
            R2D_CHECK(scriptHost.stepCalls == callsWhileQuarantined);
            R2D_CHECK(app.IsWorldQuarantined());

            // Explicit recovery from valid in-memory snapshot clears quarantine and restores exact hash!
            scriptHost.failImport = false;
            R2D_CHECK(app.ApplyWorldSnapshot(validStep1).IsOk());
            R2D_CHECK(!app.IsWorldQuarantined());
            R2D_CHECK(app.ComputeWorldStateHash() == step1Hash);
            R2D_CHECK(app.StepFixedTicks(1u).IsOk());
            R2D_CHECK(app.Snapshot().simTick == 2u && app.ComputeWorldStateHash() != 0u);

            // A custom host may reject the first export AFTER installing the new program.
            // Reimporting old fields cannot undo a published program. Retire once and fail closed.
            struct PublishedFailure {
                ControllableScriptHost* host;
                uint32_t published = 0u;
                uint32_t aborted = 0u;
                uint32_t cleaned = 0u;
                bool oversize = false;
            } tx{&scriptHost};
            StepBoundaryReloadOps ops{};
            ops.context = &tx;
            ops.publish = [](void* raw, uint64_t) noexcept -> Result<void> {
                auto& state = *static_cast<PublishedFailure*>(raw);
                ++state.published;
                ++state.host->version;
                state.host->reportOversizeExport = state.oversize;
                state.host->failExport = !state.oversize;
                return Result<void>::Success();
            };
            ops.abort = [](void* raw) noexcept { ++static_cast<PublishedFailure*>(raw)->aborted; };
            ops.cleanup = [](void* raw) noexcept -> Result<void> {
                ++static_cast<PublishedFailure*>(raw)->cleaned;
                return Result<void>::Failure(Error{ErrorCode::InternalError, StringView("MockScript"),
                                                     StringView("injected_cleanup_fail"), 5u});
            };
            const uint32_t priorVersion = scriptHost.CurrentVersion();
            const auto reload = app.ExecuteStepBoundaryReload(ops);
            scriptHost.failExport = false;
            printf("  post_publish_export host=%u published=%u aborted=%u cleaned=%u quarantined=%u\n",
                   scriptHost.CurrentVersion(), tx.published, tx.aborted, tx.cleaned, app.IsWorldQuarantined() ? 1u : 0u);
            R2D_CHECK(reload.Code() == ErrorCode::OutOfCapacity);
            R2D_CHECK(tx.published == 1u && tx.aborted == 0u && tx.cleaned == 1u);
            R2D_CHECK(scriptHost.CurrentVersion() == priorVersion + 1u && app.IsWorldQuarantined());
            R2D_CHECK(app.ComputeWorldStateHash() == 0u);
            R2D_CHECK(app.TryExportWorldSnapshot().Code() == ErrorCode::InvalidState);
            R2D_CHECK(app.StepFixedTicks(1u).Code() == ErrorCode::InvalidState);
            R2D_CHECK(app.Restart().IsOk() && !app.IsWorldQuarantined());
            R2D_CHECK(app.ExportWorldSnapshot().scriptVersion == scriptHost.CurrentVersion());
            dev.CompleteSubmissionsUpTo(dev.LastSubmittedToken().value);
            const auto beforeRetry = app.CommittedStepCount();
            R2D_CHECK(app.StepFixedTicks(1u).IsOk() && app.CommittedStepCount() == beforeRetry + 1u);
            R2D_CHECK(tx.published == 1u && tx.aborted == 0u && tx.cleaned == 1u);

            // Same oversized count, first during the backup and then AFTER publication.
            PublishedFailure oversized{&scriptHost};
            oversized.oversize = true;
            ops.context = &oversized;
            const auto startVersion = scriptHost.CurrentVersion();
            const auto startHash = app.ComputeWorldStateHash();
            scriptHost.reportOversizeExport = true;
            const auto preflight = app.ExecuteStepBoundaryReload(ops);
            scriptHost.reportOversizeExport = false;
            R2D_CHECK(preflight.Code() == ErrorCode::OutOfCapacity);
            R2D_CHECK(oversized.published == 0u && oversized.aborted == 0u && oversized.cleaned == 0u);
            R2D_CHECK(scriptHost.CurrentVersion() == startVersion && app.ComputeWorldStateHash() == startHash);
            R2D_CHECK(!app.IsWorldQuarantined());

            const auto malformed = app.ExecuteStepBoundaryReload(ops);
            scriptHost.reportOversizeExport = false;
            R2D_CHECK(malformed.Code() == ErrorCode::OutOfCapacity);
            R2D_CHECK(oversized.published == 1u && oversized.aborted == 0u && oversized.cleaned == 1u);
            R2D_CHECK(scriptHost.CurrentVersion() == startVersion + 1u && app.IsWorldQuarantined());
            R2D_CHECK(app.TryExportWorldSnapshot().Code() == ErrorCode::InvalidState);
            R2D_CHECK(app.StepFixedTicks(1u).Code() == ErrorCode::InvalidState);
            R2D_CHECK(app.Restart().IsOk() && !app.IsWorldQuarantined());
            R2D_CHECK(app.ExportWorldSnapshot().scriptVersion == scriptHost.CurrentVersion());
            dev.CompleteSubmissionsUpTo(dev.LastSubmittedToken().value);
            const auto previousSteps = app.CommittedStepCount();
            R2D_CHECK(app.StepFixedTicks(1u).IsOk() && app.CommittedStepCount() == previousSteps + 1u);
            R2D_CHECK(oversized.published == 1u && oversized.cleaned == 1u);

            app.Shutdown();
        }
        R2D_CHECK(heap.ActiveCount() == 0u && heap.ActiveBytes() == 0u && heap.InvalidDeallocationCount() == 0u);
    }
}

// ============================================================================
// Test 16: C22-03 Diagnostics Session Identity & Explicit Entry Default (C23-01)
// ============================================================================
void TestC2203DiagnosticsIdentityAndExplicitEntry() noexcept {
    printf("[Test 16] C22-03 Diagnostics session identity (buildId/sessionId) + ExplicitRequired default...\n");

    struct IdentitySim final : IGameSimulation {
        bool failTick = false;
        Result<void> OnReset(WorldSnapshotData& state, uint32_t levelId, StringView sceneName) noexcept override {
            state.levelId = levelId == 0u ? 1u : levelId;
            if (sceneName.Data() != nullptr && sceneName.Size() > 0u) {
                const size_t n = sceneName.Size() < 47u ? sceneName.Size() : 47u;
                memcpy(state.sceneName, sceneName.Data(), n);
                state.sceneName[n] = '\0';
            }
            state.simTick = 0u;
            state.score = 0;
            state.cameraX = 320.0f;
            state.cameraY = 192.0f;
            state.cameraZoom = 1.0f;
            state.actorCount = 1u;
            state.actors[0] = ActorState2D{};
            state.actors[0].active = true;
            state.actors[0].uuidHigh = 1u;
            state.actors[0].uuidLow = 1u;
            state.actors[0].x = 320.0f;
            state.actors[0].y = 192.0f;
            state.actors[0].width = 24.0f;
            state.actors[0].height = 24.0f;
            return Result<void>::Success();
        }
        Result<void> OnFixedTick(WorldSnapshotData& state, const SimulationInput& in,
                                 const ScriptTickOutput*) noexcept override {
            if (failTick) {
                return Result<void>::Failure(Error{ErrorCode::InternalError, StringView("IdentitySim"),
                                                   StringView("injected_sim_fail"), 1u});
            }
            if (in.primaryJustPressed) {
                state.score += 10;
            }
            return Result<void>::Success();
        }
    };

    struct FaultImportScriptHost final : IScriptHost2D {
        bool failImport = false;
        Result<void> LoadSource(StringView, StringView) noexcept override { return Result<void>::Success(); }
        Result<void> TryReload(StringView, StringView) noexcept override { return Result<void>::Success(); }
        Result<void> Reset() noexcept override { return Result<void>::Success(); }
        Result<void> Step(const ScriptTickInput&, ScriptTickOutput&) noexcept override {
            return Result<void>::Success();
        }
        Result<void> ExportState(Span<ScriptFieldKV> outFields, uint32_t& outCount) const noexcept override {
            if (outFields.Size() > 0u) {
                outFields[0] = ScriptFieldKV{1u, 42};
                outCount = 1u;
            }
            return Result<void>::Success();
        }
        Result<void> ImportState(Span<const ScriptFieldKV>) noexcept override {
            if (failImport) {
                return Result<void>::Failure(Error{ErrorCode::InternalError, StringView("ScriptHost"),
                                                   StringView("import_restore_failed"), 1u});
            }
            return Result<void>::Success();
        }
        uint32_t CurrentVersion() const noexcept override { return 1u; }
        uint32_t BindingFailureCount() const noexcept override { return 0u; }
        StringView LastDiagnostic() const noexcept override { return StringView(); }
    };

    HeapAllocator heap;
    AllocatorContext alloc = heap.Context();
    {
        auto devRes = MakeNullDevice(alloc);
        R2D_CHECK(devRes.IsOk());
        NullDevice& dev = *devRes.Value();
        IdentitySim sim;

        // 1. Default ProjectConfig is ExplicitRequired + Unspecified -> rejected with stage=driver!
        {
            ProjectConfig defCfg{};
            R2D_CHECK(defCfg.driverPolicy == DriverSelectionPolicy::ExplicitRequired);
            R2D_CHECK(defCfg.simulationMode == SimulationMode::Unspecified);
            defCfg.allocator = alloc;
            defCfg.device = &dev;
            defCfg.gameId = StringView("c22_03_default_reject");
            Runtime2DApp app;
            Result<void> r = app.Initialize(defCfg);
            R2D_CHECK(r.IsErr() && r.Code() == ErrorCode::InvalidArgument);
            R2D_CHECK(r.GetError().message.Data() != nullptr &&
                      strstr(r.GetError().message.Data(), "stage=driver_selection:") != nullptr);
            R2D_CHECK(!app.IsInitialized());

            // DefaultSandbox under default ExplicitRequired -> rejected with IncompatibleContent!
            defCfg.simulationMode = SimulationMode::DefaultSandbox;
            defCfg.simulationModeExplicit = true;
            r = app.Initialize(defCfg);
            R2D_CHECK(r.IsErr() && r.Code() == ErrorCode::IncompatibleContent);
            R2D_CHECK(r.GetError().message.Data() != nullptr &&
                      strstr(r.GetError().message.Data(), "stage=driver_selection:") != nullptr);
        }

        // 2. Explicit session identity counterexamples: empty, 64B, CRLF, embedded NUL, sessionId==0!
        {
            auto makeStrictCfg = [&]() noexcept {
                ProjectConfig cfg{};
                cfg.allocator = alloc;
                cfg.device = &dev;
                cfg.gameId = StringView("c22_03_ident_test");
                cfg.simulationMode = SimulationMode::CustomSimulation;
                cfg.simulationModeExplicit = true;
                cfg.simulation = &sim;
                cfg.enableUi = false;
                cfg.requireExplicitSessionIdentity = true;
                return cfg;
            };
            Runtime2DApp app;

            // Empty buildId
            ProjectConfig cEmpty = makeStrictCfg();
            cEmpty.sessionId = 99u;
            R2D_CHECK(app.Initialize(cEmpty).Code() == ErrorCode::InvalidArgument);

            // sessionId == 0
            ProjectConfig cZero = makeStrictCfg();
            cZero.buildId = StringView("rel-1.0");
            cZero.sessionId = 0u;
            R2D_CHECK(app.Initialize(cZero).Code() == ErrorCode::InvalidArgument);

            // 64-byte buildId (exceeds kMaxBuildIdLength=63, must reject, NEVER truncate!)
            char longBuild[65]{};
            for (uint32_t i = 0u; i < 64u; ++i) {
                longBuild[i] = 'a';
            }
            ProjectConfig cLong = makeStrictCfg();
            cLong.buildId = StringView(longBuild, 64u);
            cLong.sessionId = 100u;
            R2D_CHECK(app.Initialize(cLong).Code() == ErrorCode::InvalidArgument);

            // CRLF injection in buildId
            ProjectConfig cCrlf = makeStrictCfg();
            cCrlf.buildId = StringView("rel-1\nbad");
            cCrlf.sessionId = 101u;
            R2D_CHECK(app.Initialize(cCrlf).Code() == ErrorCode::InvalidArgument);

            // Embedded NUL byte in buildId
            const char nulBuild[7] = {'r', 'e', 'l', '\0', '1', '2', '3'};
            ProjectConfig cNul = makeStrictCfg();
            cNul.buildId = StringView(nulBuild, 7u);
            cNul.sessionId = 102u;
            R2D_CHECK(app.Initialize(cNul).Code() == ErrorCode::InvalidArgument);

            // Non-strict mode still rejects malformed buildId if caller passes one!
            ProjectConfig cBadNonStrict = makeStrictCfg();
            cBadNonStrict.requireExplicitSessionIdentity = false;
            cBadNonStrict.buildId = StringView("bad\r\nid");
            cBadNonStrict.sessionId = 103u;
            R2D_CHECK(app.Initialize(cBadNonStrict).Code() == ErrorCode::InvalidArgument);
        }

        // 3. Valid explicit identity (> 2^53 sessionId) + deep-copy buildId + monotonic clock + crash quarantine latch
        {
            uint64_t fakeClockNs = UINT64_C(5000000000); // 5000 ms
            auto clockFn = [](void* raw) noexcept -> uint64_t {
                auto* ns = static_cast<uint64_t*>(raw);
                *ns += UINT64_C(16000000); // +16 ms per sample
                return *ns;
            };

            char callerBuildBuf[32] = "rel-2026.12.16-c22-03";
            const uint64_t bigSessionId = UINT64_C(0x123456789ABCDEF1);
            FaultImportScriptHost faultScript;

            Runtime2DApp app;
            ProjectConfig cfg{};
            cfg.allocator = alloc;
            cfg.device = &dev;
            cfg.gameId = StringView("c22_03_ident_ok");
            cfg.simulationMode = SimulationMode::CustomSimulation;
            cfg.simulationModeExplicit = true;
            cfg.simulation = &sim;
            cfg.scriptHost = &faultScript;
            cfg.enableUi = false;
            cfg.monotonicClockContext = &fakeClockNs;
            cfg.monotonicClockNs = clockFn;
            cfg.buildId = StringView(callerBuildBuf);
            cfg.sessionId = bigSessionId;
            cfg.requireExplicitSessionIdentity = true;
            R2D_CHECK(app.Initialize(cfg).IsOk());

            // Overwrite caller stack buffer to prove buildId was deep-copied!
            memcpy(callerBuildBuf, "MUTATED_STACK_BUFFER!", 21u);
            R2D_CHECK(app.ActiveBuildId() == StringView("rel-2026.12.16-c22-03"));
            R2D_CHECK(app.ActiveSessionId() == bigSessionId);
            R2D_CHECK(app.CrashMarker() != nullptr);
            if (app.CrashMarker() != nullptr) {
                R2D_CHECK(app.CrashMarker()->sessionId == bigSessionId);
                R2D_CHECK(app.CrashMarker()->cleanShutdown == 0u && app.CrashMarker()->confirmedCrashFlag == 0u);
            }
            R2D_CHECK(app.FailureCapture() != nullptr && !app.FailureCapture()->HasCapturedFailure());

            // Step + render + reload level -> session identity & TryBeginSession stay singular and valid!
            R2D_CHECK(app.StepFixedTicks(2u).IsOk());
            R2D_CHECK(app.RenderFrame().IsOk());
            R2D_CHECK(app.PresentFrameId() >= 1u);
            R2D_CHECK(app.LoadLevel(2u, StringView("stage_02")).IsOk());
            R2D_CHECK(app.ActiveSessionId() == bigSessionId);
            R2D_CHECK(app.Logger() != nullptr && app.Logger()->RecordCount() > 0u);
            if (app.Logger() != nullptr && app.Logger()->RecordCount() > 0u) {
                diag::LogRecord latest{};
                R2D_CHECK(app.Logger()->CopyRecordAt(app.Logger()->RecordCount() - 1u, latest));
                R2D_CHECK(latest.timestampMs >= 5000u);
                R2D_CHECK(latest.worldKey == app.ActiveWorldKey());
                R2D_CHECK(latest.frameId == app.PresentFrameId());
            }

            // Trigger recoverable error first -> CrashMarker MUST NOT flip to confirmedCrash!
            sim.failTick = true;
            R2D_CHECK(app.StepFixedTicks(1u).IsErr());
            R2D_CHECK(!app.IsWorldQuarantined());
            R2D_CHECK(app.CrashMarker()->confirmedCrashFlag == 0u);
            R2D_CHECK(!app.FailureCapture()->HasCapturedFailure());

            // Now fail rollback restoration -> WorldQuarantine MUST latch FailureCapture + ConfirmedCrash!
            faultScript.failImport = true;
            R2D_CHECK(app.StepFixedTicks(1u).IsErr());
            R2D_CHECK(app.IsWorldQuarantined());
            R2D_CHECK(app.FailureCapture()->HasCapturedFailure());
            R2D_CHECK(app.CrashMarker()->confirmedCrashFlag == 1u);
            if (app.FailureCapture()->HasCapturedFailure()) {
                R2D_CHECK(app.FailureCapture()->WorldKey() == app.ActiveWorldKey());
                R2D_CHECK(app.FailureCapture()->BuildId() == StringView("rel-2026.12.16-c22-03"));
            }

            app.Shutdown();
        }
    }
    R2D_CHECK(heap.ActiveCount() == 0u && heap.ActiveBytes() == 0u && heap.InvalidDeallocationCount() == 0u);
}

// ============================================================================
// Test 17: C22-03 PAL LifecycleCoordinator + C11 Surface / SafeArea / Rotation
// ============================================================================
void TestC2203PalLifecycleAndCameraSafeArea() noexcept {
    printf("[Test 17] C22-03 PAL overlapping suspend/resume + C11 safeArea/rotation press cancel & first-click...\n");
    HeapAllocator heap;
    AllocatorContext alloc = heap.Context();
    {
        auto devRes = MakeNullDevice(alloc);
        R2D_CHECK(devRes.IsOk());
        NullDevice& dev = *devRes.Value();

        Runtime2DApp app;
        ProjectConfig cfg{};
        cfg.allocator = alloc;
        cfg.device = &dev;
        cfg.gameId = StringView("c22_03_pal_cam");
        test::UseArena(cfg);
        cfg.initialLocale = StringView("zh-Hans");
        cfg.width = 640u;
        cfg.height = 384u;
        cfg.dpr = 1.0f;
        cfg.enableUi = true;
        cfg.buildId = StringView("c22-03-pal-cam");
        cfg.sessionId = 777u;
        cfg.requireExplicitSessionIdentity = true;
        R2D_CHECK(app.Initialize(cfg).IsOk());

        // 1. Overlapping Blur + Hidden + PageSuspend -> SINGLE suspend & SINGLE resume!
        R2D_CHECK(app.FeedKey(KeyD, true, false, 10000u).IsOk());
        R2D_CHECK(app.StepFixedTicks(2u).IsOk());
        const uint64_t tickBeforeSuspend = app.Snapshot().simTick;
        const float xBeforeSuspend = app.Snapshot().primaryActorX;
        R2D_CHECK(app.Input()->AnyActionHeld());

        R2D_CHECK(app.SetSuspendReason(HostSuspendReason::Blur, true, 20000u).IsOk());
        R2D_CHECK(app.SetSuspendReason(HostSuspendReason::Hidden, true, 21000u).IsOk());
        R2D_CHECK(app.SetSuspendReason(HostSuspendReason::PageSuspend, true, 22000u).IsOk());
        R2D_CHECK(app.IsHostBlocked() && !app.IsFocused());
        R2D_CHECK(!app.CanAcceptUiInput() && !app.CanAcceptGameplayInput());
        R2D_CHECK(app.HostSuspendTransitionCount() == 1u);
        R2D_CHECK(app.InputReleaseTransitionCount() == 1u);
        R2D_CHECK(app.HostResumeTransitionCount() == 0u);

        // Background step suppressed + input blocked
        R2D_CHECK(app.StepFixedTicks(3u).IsOk());
        R2D_CHECK(app.Snapshot().simTick == tickBeforeSuspend);

        // Partial clears MUST NOT resume!
        R2D_CHECK(app.SetSuspendReason(HostSuspendReason::Blur, false, 30000u).IsOk());
        R2D_CHECK(app.IsHostBlocked() && app.HostResumeTransitionCount() == 0u);
        R2D_CHECK(app.SetSuspendReason(HostSuspendReason::Hidden, false, 31000u).IsOk());
        R2D_CHECK(app.IsHostBlocked() && app.HostResumeTransitionCount() == 0u);

        // ManualPaused independent of host suspend!
        app.SetPaused(true);
        R2D_CHECK(app.IsManualPaused());
        R2D_CHECK(app.SetSuspendReason(HostSuspendReason::PageSuspend, false, 32000u).IsOk());
        R2D_CHECK(!app.IsHostBlocked() && app.IsFocused() && app.HostResumeTransitionCount() == 1u);
        R2D_CHECK(app.IsManualPaused());
        R2D_CHECK(app.CanAcceptUiInput() && !app.CanAcceptGameplayInput());

        // Clicking actionBtn during ManualPaused must NOT leak into gameplay after unpause!
        const HudLayoutInfo hudPaused = app.QueryHudLayout();
        const int32_t scorePaused = app.Snapshot().score;
        R2D_CHECK(app.ClickPointer(hudPaused.actionBtn.CenterX(), hudPaused.actionBtn.CenterY(), 1u, 33000u).IsOk());
        app.SetPaused(false);
        R2D_CHECK(!app.IsManualPaused() && app.CanAcceptGameplayInput());
        R2D_CHECK(app.StepFixedTicks(2u).IsOk());
        R2D_CHECK(app.Snapshot().score == scorePaused);
        R2D_CHECK(fabsf(app.Snapshot().primaryActorX - xBeforeSuspend) < 1e-4f);
        R2D_CHECK(!app.Input()->AnyActionHeld());

        // 2. C11 Same-size SetSafeAreaInsets bumps SurfaceVersion & updates uiSafeDesignRect (WorldFullBleed_UIInset)
        const uint64_t surfV0 = app.SurfaceVersion();
        const camera::SafeAreaInsets notch{44.0f, 34.0f, 16.0f, 16.0f}; // {top, bottom, left, right}
        R2D_CHECK(app.SetSafeAreaInsets(notch).IsOk());
        const uint64_t surfV1 = app.SurfaceVersion();
        R2D_CHECK(surfV1 > surfV0);
        const camera::ScreenLayout layout1 = app.CurrentScreenLayout();
        R2D_CHECK(layout1.safePolicy == camera::SafeAreaPolicy::WorldFullBleed_UIInset);
        R2D_CHECK(fabsf(layout1.worldHostRect.size.x - 640.0f) < 1e-3f &&
                  fabsf(layout1.worldHostRect.size.y - 384.0f) < 1e-3f);
        R2D_CHECK(fabsf(layout1.uiDesignPadding.top - 44.0f) < 1e-3f &&
                  fabsf(layout1.uiDesignPadding.bottom - 34.0f) < 1e-3f);

        // 3. Rotation/surface change cancels in-progress HUD press; post-recovery first click executes ONCE!
        const HudLayoutInfo hudBeforeRot = app.QueryHudLayout();
        const int32_t scoreBeforeRot = app.Snapshot().score;
        R2D_CHECK(hudBeforeRot.actionBtn.IsEmpty() == !kTestUiBuilt);
        // Press down BEFORE rotation
        R2D_CHECK(app.FeedPointerButton(MouseLeft, true, static_cast<float>(hudBeforeRot.actionBtn.CenterX()),
                                        static_cast<float>(hudBeforeRot.actionBtn.CenterY()), 1u, 40000u)
                      .IsOk());
        // Rotate to portrait 480x800 @ DPR=2 with safe area {top, bottom, left, right}
        R2D_CHECK(app.UpdateSurface(480u, 800u, 2.0f, camera::SafeAreaInsets{40.0f, 24.0f, 12.0f, 12.0f}).IsOk());
        R2D_CHECK(app.SurfaceVersion() > surfV1);
        // Release old press at old coordinates -> MUST NOT fire action!
        R2D_CHECK(app.FeedPointerButton(MouseLeft, false, static_cast<float>(hudBeforeRot.actionBtn.CenterX()),
                                        static_cast<float>(hudBeforeRot.actionBtn.CenterY()), 1u, 41000u)
                      .IsOk());
        R2D_CHECK(app.StepFixedTicks(1u).IsOk());
        R2D_CHECK(app.Snapshot().score == scoreBeforeRot);

        // Verify world & UI coordinate mapping consistency on rotated surface
        const HudLayoutInfo hudAfterRot = app.QueryHudLayout();
        R2D_CHECK(hudAfterRot.actionBtn.IsEmpty() == !kTestUiBuilt);
        const Vec2 btnCenter(static_cast<float>(hudAfterRot.actionBtn.CenterX()),
                             static_cast<float>(hudAfterRot.actionBtn.CenterY()));
        const Result<Vec2> uiDesign = app.HostToUiDesign(btnCenter);
        const Result<Vec2> worldPt = app.ScreenToWorld(Vec2(240.0f, 400.0f));
        R2D_CHECK(uiDesign.IsOk() && worldPt.IsOk());
        if (uiDesign.IsOk()) {
            R2D_CHECK(fabsf(uiDesign.Value().x - btnCenter.x) < 1.0f &&
                      fabsf(uiDesign.Value().y - btnCenter.y) < 1.0f);
        }

        // First fresh click after rotation executes ONCE (+10 score)!
        R2D_CHECK(app.FeedPointerButton(MouseLeft, true, btnCenter.x, btnCenter.y, 1u, 42000u).IsOk());
        R2D_CHECK(app.FeedPointerButton(MouseLeft, false, btnCenter.x, btnCenter.y, 1u, 42100u).IsOk());
        R2D_CHECK(app.StepFixedTicks(1u).IsOk());
        dev.CompleteSubmissionsUpTo(dev.LastSubmittedToken().value);
        R2D_CHECK(app.Snapshot().score == scoreBeforeRot + kHudTapBonus);
        // Next step without click adds 0!
        R2D_CHECK(app.StepFixedTicks(1u).IsOk());
        dev.CompleteSubmissionsUpTo(dev.LastSubmittedToken().value);
        R2D_CHECK(app.Snapshot().score == scoreBeforeRot + kHudTapBonus);

        app.Shutdown();

        // Overflow while releasing a batch of contacts is recoverable only on
        // entry. Neither a stale error nor an unrelated failure may be ignored.
        ++cfg.sessionId;
        R2D_CHECK(app.Initialize(cfg).IsOk());
        R2D_CHECK(app.StepFixedTicks(1u).IsOk());
        dev.CompleteAllSubmissions();
        uint64_t us = 50000u;
        for (uint32_t pass = 0u; pass < 3u; ++pass) {
            const HostSuspendReason reason = pass == 0u ? HostSuspendReason::Blur :
                                             pass == 1u ? HostSuspendReason::Hidden :
                                                          HostSuspendReason::HostSuspend;
            const uint64_t tick = app.Snapshot().simTick;
            const uint64_t releases = app.InputReleaseTransitionCount();
            const uint64_t resumes = app.HostResumeTransitionCount();
            const uint32_t contacts = app.Input()->MemoryReport().captureLimit + 1u;
            for (uint32_t i = 0u; i < contacts; ++i) {
                const auto down = pass == 1u ? app.FeedPointerButton(MouseLeft, true, 90.0f, 130.0f, 1u + i, ++us)
                                            : app.FeedTouch(input::EventKind::Down, 90.0f, 130.0f, 1u + i, ++us);
                R2D_CHECK(down.IsOk());
            }
            const auto pending = app.SetSuspendReason(reason, true, ++us);
            R2D_CHECK(pending.Code() == ErrorCode::OutOfCapacity);
            R2D_CHECK(app.IsHostBlocked() && app.CanDeferInputRelease(true, pending));
            R2D_CHECK(!app.CanDeferInputRelease(false, pending));
            R2D_CHECK(!app.CanDeferInputRelease(true, Result<void>::Success()));
            R2D_CHECK(!app.CanAcceptUiInput() && !app.CanAcceptGameplayInput());
            R2D_CHECK(app.InputReleaseTransitionCount() == releases + 1u);
            if (reason == HostSuspendReason::HostSuspend) {
                R2D_CHECK(app.SetSuspendReason(HostSuspendReason::Blur, true, ++us).IsOk());
                R2D_CHECK(app.IsHostBlocked() && !app.CanDeferInputRelease(true, pending));
                R2D_CHECK(app.SetSuspendReason(reason, false, ++us).IsOk());
                R2D_CHECK(app.IsHostBlocked() && app.HostResumeTransitionCount() == resumes);
                R2D_CHECK(app.OnFocusGained(++us).IsOk());
            } else {
                R2D_CHECK(app.SetSuspendReason(reason, false, ++us).IsOk());
            }
            R2D_CHECK(!app.IsHostBlocked() && !app.CanDeferInputRelease(true, pending));
            R2D_CHECK(app.HostResumeTransitionCount() == resumes + 1u);
            R2D_CHECK(app.InputReleaseTransitionCount() == releases + 1u);
            R2D_CHECK(app.CanAcceptGameplayInput() && app.Input()->Router().CaptureCount() == 0u);
            R2D_CHECK(app.FeedKey(KeyD, true, false, ++us).IsOk());
            R2D_CHECK(app.StepFixedTicks(1u).IsOk());
            dev.CompleteAllSubmissions();
            R2D_CHECK(app.Input()->AnyActionHeld() && app.Snapshot().simTick == tick + 1u);
            R2D_CHECK(app.FeedKey(KeyD, false, false, ++us).IsOk());
            R2D_CHECK(app.StepFixedTicks(1u).IsOk());
            dev.CompleteAllSubmissions();
            R2D_CHECK(!app.Input()->AnyActionHeld());
        }
        app.Shutdown();
    }
    R2D_CHECK(heap.ActiveCount() == 0u && heap.ActiveBytes() == 0u && heap.InvalidDeallocationCount() == 0u);
}

// Test 18 subtest. Pump Down and Cancel on separate ticks so a missing release
// cannot be hidden by an Up in the same input batch.
#if defined(NOVA_RUNTIME2D_HAS_UI) && NOVA_RUNTIME2D_HAS_UI
void TestC11SafeHudReflow() noexcept {
    printf("[Test 17b] C11 real HUD inset, held pointer rollback and same-size reflow\n");
    HeapAllocator heap;
    {
        auto devRes = MakeNullDevice(heap.Context());
        R2D_CHECK(devRes.IsOk());
        if (devRes.IsErr()) return;
        auto& dev = *devRes.Value();
        Runtime2DApp app;
        ProjectConfig cfg{};
        test::UseArena(cfg);
        cfg.allocator = heap.Context();
        cfg.device = &dev;
        cfg.gameId = "safe_hud";
        cfg.initialLocale = "en-US";
        cfg.width = 800u;
        cfg.height = 480u;
        cfg.dpr = 1.0f;
        cfg.enableUi = true;
        cfg.safeAreaInsets = {18.0f, 0.0f, 0.0f, 0.0f};
        cfg.safeAreaPolicy = camera::SafeAreaPolicy::WorldFullBleed_UIInset;
        // Keep the real HUD and buttons. Anchor both edges to observe the right inset too.
        constexpr char stretch[] = "\n#hud_bar { width: auto; right: 8px; }\n";
        char css[sizeof(defaultHudRcssBytes) + sizeof(stretch)]{};
        memcpy(css, defaultHudRcssBytes, sizeof(defaultHudRcssBytes));
        memcpy(css + sizeof(defaultHudRcssBytes), stretch, sizeof(stretch));
        cfg.rcssOverrideUtf8 = StringView(css, sizeof(css) - 1u);
        const auto init = app.Initialize(cfg);
        R2D_CHECK(init.IsOk());
        if (init.IsErr()) return;
        const auto frame = [&]() {
            R2D_CHECK(app.RenderFrame().IsOk());
            dev.CompleteAllSubmissions();
        };
        frame();
        const auto target = app.ColorTexture();
        const auto hud = [&](int32_t left, int32_t top, int32_t right) {
            const auto layout = app.CurrentScreenLayout();
            R2D_CHECK(layout.worldHostRect.position.x == 0.0f && layout.worldHostRect.position.y == 0.0f);
            R2D_CHECK(layout.worldHostRect.size.x == 800.0f && layout.worldHostRect.size.y == 480.0f);
            R2D_CHECK(app.ColorTexture() == target);
            const auto boxes = app.QueryHudLayout();
            printf("  C11 bar=(%d,%d,%d) action=(%d,%d)\n", boxes.bar.x, boxes.bar.y, boxes.bar.width,
                   boxes.actionBtn.CenterX(), boxes.actionBtn.CenterY());
            R2D_CHECK(!boxes.actionBtn.IsEmpty() && boxes.bar.y == top + 8);
            R2D_CHECK(boxes.bar.x == left + 8 && boxes.bar.x + boxes.bar.width == right - 8);
            return boxes.actionBtn;
        };
        uint64_t us = 10000u;
        const auto button = [&](const HudBox& box, bool down) {
            us += 1000u;
            R2D_CHECK(app.FeedPointerButton(MouseLeft, down, static_cast<float>(box.CenterX()),
                                             static_cast<float>(box.CenterY()), 1u, us).IsOk());
        };
        const auto settled = [&](int32_t score) {
            for (int i = 0; i < 2; ++i) {
                R2D_CHECK(app.StepFixedTicks(1u).IsOk());
                dev.CompleteAllSubmissions();
                R2D_CHECK(app.Snapshot().score == score && app.PendingUiActionCount() == 0u);
                R2D_CHECK(app.Input()->Router().CaptureCount() == 0u);
            }
        };
        const auto tap = [&](const HudBox& box, bool hit) {
            const int32_t score = app.Snapshot().score;
            us += 1000u;
            const auto clicked = app.ClickPointer(box.CenterX(), box.CenterY(), 0u, us);
            R2D_CHECK(clicked.IsOk() && clicked.Value() == hit);
            settled(score + (hit ? 10 : 0));
        };

        const HudBox initial = hud(0, 18, 800);
        const auto before = app.Snapshot();
        const auto version = app.SurfaceVersion();
        const auto locale = app.LocaleGeneration();
        button(initial, true);
        R2D_CHECK(app.Input()->Router().CaptureCount() == 1u);
        R2D_CHECK(app.SetSafeAreaInsets({60.0f, 0.0f, 801.0f, 0.0f}).IsErr());
        printf("  C11 rejected surface=%" PRIu64 "->%" PRIu64 " captures=%u\n", version, app.SurfaceVersion(),
               static_cast<unsigned>(app.Input()->Router().CaptureCount()));
        R2D_CHECK(app.SurfaceVersion() == version);
        R2D_CHECK(app.Input()->Router().CaptureCount() == 1u);
        const HudBox kept = hud(0, 18, 800);
        R2D_CHECK(kept.x == initial.x && kept.y == initial.y);
        R2D_CHECK(strcmp(before.hudTitleUtf8, app.Snapshot().hudTitleUtf8) == 0);
        button(initial, false);
        settled(before.score + 10);

        button(initial, true);
        R2D_CHECK(app.SetSafeAreaInsets({60.0f, 0.0f, 0.0f, 0.0f}).IsOk());
        R2D_CHECK(app.SurfaceVersion() > version && app.Input()->Router().CaptureCount() == 0u);
        button(initial, false);
        settled(before.score + 10);
        frame();
        const HudBox lowered = hud(0, 60, 800);
        R2D_CHECK(lowered.x == initial.x && lowered.y == initial.y + 42);
        tap(initial, false);
        tap(lowered, true);

        R2D_CHECK(app.SetSafeAreaInsets({60.0f, 0.0f, 96.25f, 31.5f}).IsOk());
        frame();
        const HudBox shifted = hud(97, 60, 768);
        R2D_CHECK(shifted.x == lowered.x + 97 && shifted.y == lowered.y);
        app.SetHudLastFieldFaultForTest(true);
        const auto failed = app.SetLocale("zh-Hans");
        app.SetHudLastFieldFaultForTest(false);
        R2D_CHECK(failed.IsErr() && app.LastLocalePrepareBoundWrites() == 6u);
        R2D_CHECK(app.LocaleGeneration() == locale && app.HudLocaleAppliedGeneration() == locale);
        R2D_CHECK(strcmp(app.Snapshot().activeLocale, "en-US") == 0);
        R2D_CHECK(strcmp(app.Snapshot().hudTitleUtf8, before.hudTitleUtf8) == 0);
        // The old x now lies over HUD text. A non-button can consume the pointer,
        // but must never trigger the old action.
        const auto oldScore = app.Snapshot().score;
        button(lowered, true);
        button(lowered, false);
        settled(oldScore);
        tap(shifted, true);
        R2D_CHECK(app.SetLocale("zh-Hans").IsOk());
        frame();
        R2D_CHECK(strcmp(app.Snapshot().activeLocale, "zh-Hans") == 0);
        R2D_CHECK(strstr(app.Snapshot().hudTitleUtf8, "\xE6\x98\x9F\xE6\x9E\xA2") != nullptr);
        const HudBox localized = hud(97, 60, 768);
        R2D_CHECK(localized.x == shifted.x && localized.y == shifted.y);
        tap(shifted, true);

        // InsetAll moves and scales the world. RmlUi still reports host pixels,
        // so a button center must not be converted to world design units.
        R2D_CHECK(app.UpdateSurface(800u, 480u, 1.0f, {96.0f, 24.0f, 80.0f, 40.0f},
                                    camera::SafeAreaPolicy::InsetAll, camera::ScaleMode::Expand).IsOk());
        frame();
        const auto inset = app.CurrentScreenLayout();
        R2D_CHECK(inset.worldHostRect.position.x == 80.0f && inset.worldHostRect.position.y == 96.0f);
        R2D_CHECK(inset.worldHostRect.size.x == 680.0f && inset.worldHostRect.size.y == 360.0f);
        R2D_CHECK(inset.scaleFactor == 0.75f);
        const auto safe = inset.uiSafeLogicalRect;
        R2D_CHECK(safe.position.x == 80.0f && safe.position.y == 96.0f);
        R2D_CHECK(safe.size.x == 680.0f && safe.size.y == 360.0f);
        const auto insetHud = app.QueryHudLayout();
        R2D_CHECK(insetHud.bar.x == static_cast<int32_t>(safe.position.x) + 8);
        R2D_CHECK(insetHud.bar.y == static_cast<int32_t>(safe.position.y) + 8);
        R2D_CHECK(insetHud.bar.width == static_cast<int32_t>(safe.size.x) - 16);
        const auto action = insetHud.actionBtn;
        R2D_CHECK(action.x == initial.x + 80 && action.y == initial.y + 78);
        const Vec2 host(static_cast<float>(action.CenterX()), static_cast<float>(action.CenterY()));
        const auto design = app.HostToUiDesign(host);
        R2D_CHECK(design.IsOk() && design.Value().y < safe.position.y);
        const auto scoreAtInset = app.Snapshot().score;
        if (design.IsOk()) {
            printf("  C11 InsetAll host=(%d,%d) design=(%.2f,%.2f) scale=%.2f\n",
                   action.CenterX(), action.CenterY(), design.Value().x, design.Value().y, inset.scaleFactor);
            const auto miss = app.ClickPointer(static_cast<int32_t>(design.Value().x),
                                               static_cast<int32_t>(design.Value().y), 0u, us += 1000u);
            R2D_CHECK(miss.IsOk() && !miss.Value());
        }
        settled(scoreAtInset);
        tap(action, true);
        R2D_CHECK(app.FeedPointerMove(host.x, host.y, 1u, us += 1000u).IsOk());
        button(action, true);
        R2D_CHECK(app.Input()->Router().CaptureCount() == 1u);
        button(action, false);
        settled(scoreAtInset + 20);
        constexpr uint64_t finger = UINT64_C(0x100000029);
        R2D_CHECK(app.FeedTouch(input::EventKind::Down, host.x, host.y, finger, us += 1000u).IsOk());
        R2D_CHECK(app.Input()->Router().CaptureCount() == 1u);
        R2D_CHECK(app.FeedTouch(input::EventKind::TouchMove, host.x, host.y, finger, us += 1000u).IsOk());
        R2D_CHECK(app.FeedTouch(input::EventKind::Up, host.x, host.y, finger, us += 1000u).IsOk());
        settled(scoreAtInset + 30);
        app.Shutdown();
    }
    R2D_CHECK(heap.ActiveCount() == 0u && heap.InvalidDeallocationCount() == 0u);
}
#endif

void CheckTouchCancelAndNextHudTap(Runtime2DApp& app, NullDevice& dev) noexcept {
    const int failuresBefore = gFailures;
    const HudLayoutInfo hud = app.QueryHudLayout();
    R2D_CHECK(hud.actionBtn.IsEmpty() == !kTestUiBuilt);
    const float x = static_cast<float>(hud.actionBtn.CenterX());
    const float y = static_cast<float>(hud.actionBtn.CenterY());
    const int32_t score = app.Snapshot().score;
    constexpr uint64_t oldId = 41u;
    constexpr uint64_t newId = 42u;
    const InputSystem2D* controls = app.Input();
    R2D_CHECK(controls != nullptr);
    if (!controls) {
        return;
    }
    auto step = [&](bool pressed, int32_t expectedScore) {
        R2D_CHECK(app.StepFixedTicks(1u).IsOk());
        dev.CompleteSubmissionsUpTo(dev.LastSubmittedToken().value);
        const RuntimeSnapshot state = app.Snapshot();
        R2D_CHECK(controls->Router().CaptureCount() == (pressed ? 1u : 0u));
        R2D_CHECK(controls->BuildSimulationInput(state.simTick, static_cast<float>(kDefaultFixedDt)).pointerDown ==
                  pressed);
        R2D_CHECK(state.score == expectedScore);
        R2D_CHECK(app.PendingUiActionCount() == 0u);
    };

    R2D_CHECK(app.FeedTouchHiLo(input::EventKind::Down, x, y, oldId, 2u, 800u).IsOk());
    step(true, score);
    R2D_CHECK(app.FeedPointerCancelHiLo(oldId, x, y, 2u, 850u, true).IsOk());
    step(false, score);
    R2D_CHECK(!controls->AnyActionHeld());

    // A new contact must acquire the HUD immediately, before the stale Up.
    R2D_CHECK(app.FeedTouchHiLo(input::EventKind::Down, x, y, newId, 2u, 900u).IsOk());
    step(true, score);
    R2D_CHECK(app.FeedTouchHiLo(input::EventKind::Up, x, y, newId, 2u, 950u).IsOk());
    step(false, score + kHudTapBonus);
    R2D_CHECK(app.FeedTouchHiLo(input::EventKind::Up, x, y, oldId, 2u, 1000u).IsOk());
    step(false, score + kHudTapBonus);
    step(false, score + kHudTapBonus);
    if (gFailures == failuresBefore) {
        printf("  PASS touch_pointercancel_hud captures=1->0 pointerDown=0 nextTap=%d staleUp=0 replay=0\n", kTestUiBuilt ? 1 : 0);
    }
}

// The Web template funnels primary touch Down into the generic pointer button
// entry and forwards the actual pointer type only when cancelling.
void CheckWebTouchCancelAfterPointerButton(Runtime2DApp& app, NullDevice& dev) noexcept {
    const int failuresBefore = gFailures;
    const HudLayoutInfo hud = app.QueryHudLayout();
    const float x = static_cast<float>(hud.actionBtn.CenterX());
    const float y = static_cast<float>(hud.actionBtn.CenterY());
    const int32_t score = app.Snapshot().score;
    constexpr uint64_t id = 43u;
    const InputSystem2D* controls = app.Input();
    R2D_CHECK(controls != nullptr);
    if (!controls) {
        return;
    }
    auto step = [&]() {
        R2D_CHECK(app.StepFixedTicks(1u).IsOk());
        dev.CompleteSubmissionsUpTo(dev.LastSubmittedToken().value);
    };
    R2D_CHECK(app.FeedPointerButtonHiLo(MouseLeft, true, x, y, id, 2u, 1100u).IsOk());
    step();
    R2D_CHECK(controls->Router().CaptureCount() == 1u);
    R2D_CHECK(app.FeedPointerCancelHiLo(id, x, y, 2u, 1200u, true).IsOk());
    step();
    R2D_CHECK(controls->Router().CaptureCount() == 0u);
    R2D_CHECK(!controls->AnyActionHeld());
    R2D_CHECK(!controls->BuildSimulationInput(app.Snapshot().simTick, static_cast<float>(kDefaultFixedDt)).pointerDown);
    R2D_CHECK(app.Snapshot().score == score);
    R2D_CHECK(app.FeedPointerButtonHiLo(MouseLeft, false, x, y, id, 2u, 1300u).IsOk());
    step();
    R2D_CHECK(app.Snapshot().score == score);
    R2D_CHECK(app.FeedPointerButtonHiLo(MouseLeft, true, x, y, id, 2u, 1400u).IsOk());
    R2D_CHECK(app.FeedPointerButtonHiLo(MouseLeft, false, x, y, id, 2u, 1500u).IsOk());
    step();
    R2D_CHECK(app.Snapshot().score == score + kHudTapBonus);
    R2D_CHECK(controls->Router().CaptureCount() == 0u);
    step();
    R2D_CHECK(app.Snapshot().score == score + kHudTapBonus);
    if (gFailures == failuresBefore) {
        printf("  PASS web_pointer_button_touch_cancel captures=1->0 held=0 staleUp=0 nextTap=%d replay=0\n", kTestUiBuilt ? 1 : 0);
    }
}


// ============================================================================
// Test 18: C22-03 C14 Explicit Input Mapping + 64-bit HiLo + C16 RouteHooks
// ============================================================================
void TestC2203ExplicitInputRoutingAndWindowStack() noexcept {
    printf("[Test 18] C22-03 C14 explicit mapping / 64-bit HiLo + C16 modal barrier & press cancel...\n");

    struct InputProbeSim final : IGameSimulation {
        uint32_t primaryHits = 0u;
        Result<void> OnReset(WorldSnapshotData& state, uint32_t levelId, StringView) noexcept override {
            state.levelId = levelId == 0u ? 1u : levelId;
            state.simTick = 0u;
            state.score = 0;
            state.cameraX = 320.0f;
            state.cameraY = 192.0f;
            state.cameraZoom = 1.0f;
            state.actorCount = 0u;
            return Result<void>::Success();
        }
        Result<void> OnFixedTick(WorldSnapshotData& state, const SimulationInput& in,
                                 const ScriptTickOutput*) noexcept override {
            if (in.primaryJustPressed) {
                ++primaryHits;
                state.score += 10;
            }
            return Result<void>::Success();
        }
    };

    HeapAllocator heap;
    AllocatorContext alloc = heap.Context();
    {
        auto devRes = MakeNullDevice(alloc);
        R2D_CHECK(devRes.IsOk());
        NullDevice& dev = *devRes.Value();
        InputProbeSim sim;

        // 1. ExplicitRequired with missing/half-specified mapping -> REJECTED!
        {
            const input::ActionDef oneAction[1]{
                {kActionPrimary, input::ActionValueType::Button, input::AggregateMode::MaxMagnitude, 0u}};
            const input::InputBinding oneBinding[1]{
                {1u, kActionPrimary, input::DeviceKind::Keyboard, KeyJ, 0u, 0u, 0u, input::kNoSlot, {}}};

            Runtime2DApp app;
            ProjectConfig cfg{};
            cfg.allocator = alloc;
            cfg.device = &dev;
            cfg.gameId = StringView("c22_03_input_bad");
            cfg.simulationMode = SimulationMode::CustomSimulation;
            cfg.simulationModeExplicit = true;
            cfg.simulation = &sim;
            cfg.enableUi = false;
            cfg.inputMappingPolicy = RuntimeInputMappingPolicy::ExplicitRequired;
            R2D_CHECK(app.Initialize(cfg).Code() == ErrorCode::InvalidArgument);

            // Half-specified: actions without bindings
            cfg.customActions = Span<const input::ActionDef>(oneAction, 1u);
            R2D_CHECK(app.Initialize(cfg).Code() == ErrorCode::InvalidArgument);

            // ExplicitNoBindings with non-empty bindings -> REJECTED!
            cfg.inputMappingPolicy = RuntimeInputMappingPolicy::ExplicitNoBindings;
            cfg.customBindings = Span<const input::InputBinding>(oneBinding, 1u);
            R2D_CHECK(app.Initialize(cfg).Code() == ErrorCode::InvalidArgument);

            // ExplicitNoBindings with empty actions & bindings -> ACCEPTED!
            cfg.customActions = {};
            cfg.customBindings = {};
            R2D_CHECK(app.Initialize(cfg).IsOk());
            app.Shutdown();

            // ExplicitRequired with complete explicit custom actions & bindings -> ACCEPTED!
            cfg.inputMappingPolicy = RuntimeInputMappingPolicy::ExplicitRequired;
            cfg.customActions = Span<const input::ActionDef>(oneAction, 1u);
            cfg.customBindings = Span<const input::InputBinding>(oneBinding, 1u);
            R2D_CHECK(app.Initialize(cfg).IsOk());
            // 64-bit HiLo timestamp (> 2^32 us!)
            R2D_CHECK(app.FeedKeyHiLo(KeyJ, true, false, 2u, 1000u).IsOk());
            R2D_CHECK(app.StepFixedTicks(1u).IsOk());
            R2D_CHECK(app.Snapshot().score == 10);
            R2D_CHECK(app.FeedKeyHiLo(KeyJ, false, false, 2u, 2000u).IsOk());
            app.Shutdown();
        }

        // 2. WindowStack modal barrier callback count + secondary button isolation + drag-out & close-window cancel!
        {
            static const char* kOverlayRml =
                "<rml><head></head><body style=\"width:640px;height:384px;margin:0;padding:0;\">"
                "<div id=\"ov_panel\" style=\"position:absolute;left:200px;top:140px;width:200px;height:120px;\">"
                "<button id=\"ov_btn\" style=\"display:block;width:160px;height:40px;\">OK</button>"
                "</div></body></rml>";
            static const char* kModalRml =
                "<rml><head></head><body style=\"width:640px;height:384px;margin:0;padding:0;\">"
                "<div id=\"backdrop\" style=\"position:absolute;left:0px;top:0px;width:640px;height:384px;\"></div>"
                "<div id=\"dlg\" style=\"position:absolute;left:180px;top:120px;width:280px;height:160px;\">"
                "<button id=\"dlg_ok\" style=\"display:block;width:120px;height:40px;\">Confirm</button>"
                "</div></body></rml>";

            Runtime2DApp app;
            ProjectConfig cfg{};
            cfg.allocator = alloc;
            cfg.device = &dev;
            Runtime2DApp::UiGlyphStats unavailable{1u, 2u, 3u};
            R2D_CHECK(!app.QueryUiGlyphStats(unavailable));
            R2D_CHECK(unavailable.fullPageRebuilds == 0u && unavailable.regularWaitIdleCount == 0u &&
                      unavailable.dirtyUploads == 0u);
#if defined(NOVA_RUNTIME2D_HAS_UI) && NOVA_RUNTIME2D_HAS_UI
            R2D_CHECK(app.RegisterProjectUiFile("ui/boot.rcss", "body{}").Code() == ErrorCode::InvalidState);
#else
            R2D_CHECK(app.RegisterProjectUiFile("ui/boot.rcss", "body{}").Code() == ErrorCode::UnsupportedPlatform);
#endif
            cfg.gameId = StringView("c22_03_ws_route");
            test::UseArena(cfg);
            cfg.enableUi = true;
            R2D_CHECK(app.Initialize(cfg).IsOk());
            R2D_CHECK(app.ModalBarrierChangeCount() == 0u);

#if defined(NOVA_RUNTIME2D_HAS_UI) && NOVA_RUNTIME2D_HAS_UI
            // Project-relative UI files must be registered before the first simulation commit.
            constexpr char kLinkedRml[] =
                "<rml><head><link type=\"text/rcss\" href=\"ui/g16.rcss\"/></head>"
                "<body data-model=\"extra\"><button id=\"confirm\" data-event-click=\"confirm_action(1)\">"
                "{{ label }}</button></body></rml>";
            constexpr char kStyle[] = "#confirm { display: block; width: 96px; height: 32px; }";
            R2D_CHECK(app.RegisterProjectUiFile("ui/../escape.rml", kLinkedRml).Code() == ErrorCode::InvalidArgument);
            R2D_CHECK(app.RegisterProjectUiFile("/absolute.rml", kLinkedRml).Code() == ErrorCode::InvalidArgument);
            R2D_CHECK(app.RegisterProjectUiFile("ui/a.js", kStyle).Code() == ErrorCode::InvalidArgument);
            R2D_CHECK(app.RegisterProjectUiFile("ui/a.rml", StringView("a\0b", 3u)).Code() == ErrorCode::InvalidArgument);
            R2D_CHECK(app.RegisterProjectUiFile("ui/g16.rcss", kStyle).IsOk());
            R2D_CHECK(app.RegisterProjectUiFile("ui/g16.rml", kLinkedRml).IsOk());
            Runtime2DApp::UiGlyphStats glyphStats{};
            R2D_CHECK(app.QueryUiGlyphStats(glyphStats));
            R2D_CHECK(app.PushUiWindow("extra", kLinkedRml).IsOk());
            R2D_CHECK(app.TopUiWindowId() == "extra");
            R2D_CHECK(app.CloseUiWindow("extra").IsOk());
            constexpr char kUnsafeLink[] =
                "<rml><head><link type=\"text/rcss\" href=\"../ui/g16.rcss\"/></head><body></body></rml>";
            R2D_CHECK(app.PushUiWindow("bad_path", kUnsafeLink).IsErr());
            R2D_CHECK(app.TopUiWindowId() == "hud");
            constexpr char kRootLink[] =
                "<rml><head><link type=\"text/rcss\" href=\"/ui/g16.rcss\"/></head><body></body></rml>";
            R2D_CHECK(app.PushUiWindow("root_path", kRootLink).IsOk());
            R2D_CHECK(app.CloseUiWindow("root_path").IsOk());

            // Overlay window does NOT flip modal barrier!
            R2D_CHECK(app.PushUiWindow(StringView("ov_1"), StringView(kOverlayRml), UiLayerMode::Overlay).IsOk());
            R2D_CHECK(!app.HasActiveModalUiWindow());
            R2D_CHECK(app.ModalBarrierChangeCount() == 0u);

            // Push 1st Modal -> barrier flips ONCE (0 -> 1)
            UiWindowRequest m1{};
            m1.windowId = StringView("modal_1");
            m1.mode = UiLayerMode::Modal;
            m1.rmlContent = StringView(kModalRml);
            m1.backdropElementId = StringView("backdrop");
            m1.closeOnBackdropClick = true;
            R2D_CHECK(app.PushUiWindow(m1).IsOk());
            R2D_CHECK(app.HasActiveModalUiWindow());
            R2D_CHECK(app.ModalBarrierChangeCount() == 1u);

            // Secondary button on modal backdrop MUST NOT close modal!
            R2D_CHECK(app.FeedPointerButtonHiLo(MouseRight, true, 10.0f, 10.0f, 1u, 1u, 100u).IsOk());
            R2D_CHECK(app.FeedPointerButtonHiLo(MouseRight, false, 10.0f, 10.0f, 1u, 1u, 200u).IsOk());
            R2D_CHECK(app.HasActiveModalUiWindow() && app.UiWindowStackDepth() == 3u);

            // Push 2nd Modal on top -> barrier ALREADY active (remains 1 or updates index only when needed)
            UiWindowRequest m2 = m1;
            m2.windowId = StringView("modal_2");
            R2D_CHECK(app.PushUiWindow(m2).IsOk());
            R2D_CHECK(app.UiWindowStackDepth() == 4u && app.HasActiveModalUiWindow());

            // Back action closes modal_2 (modal_1 still active)
            const Result<bool> back1 = app.ProcessBackAction();
            R2D_CHECK(back1.IsOk() && back1.Value() && app.UiWindowStackDepth() == 3u && app.HasActiveModalUiWindow());

            // Primary click on backdrop closes modal_1 -> modal barrier drops cleanly!
            const uint64_t barrierBeforeClose = app.ModalBarrierChangeCount();
            R2D_CHECK(app.FeedPointerButtonHiLo(MouseLeft, true, 10.0f, 10.0f, 1u, 1u, 300u).IsOk());
            R2D_CHECK(app.FeedPointerButtonHiLo(MouseLeft, false, 10.0f, 10.0f, 1u, 1u, 400u).IsOk());
            R2D_CHECK(!app.HasActiveModalUiWindow() && app.UiWindowStackDepth() == 2u);
            R2D_CHECK(app.ModalBarrierChangeCount() == barrierBeforeClose + 1u);
            R2D_CHECK(app.PopUiWindow().IsOk());
            R2D_CHECK(app.UiWindowStackDepth() == 1u);
#else
            constexpr char kStyle[] = "body{}";
            R2D_CHECK(app.RegisterProjectUiFile("ui/g16.rcss", kStyle).Code() == ErrorCode::UnsupportedPlatform);
            R2D_CHECK(!app.QueryUiGlyphStats(unavailable));
            R2D_CHECK(app.PushUiWindow("overlay", kOverlayRml, UiLayerMode::Overlay).Code() ==
                      ErrorCode::UnsupportedPlatform);
            R2D_CHECK(app.PushUiWindow("modal", kModalRml, UiLayerMode::Modal).Code() ==
                      ErrorCode::UnsupportedPlatform);
            R2D_CHECK(!app.HasActiveModalUiWindow() && app.UiWindowStackDepth() == 0u);
            R2D_CHECK(app.FeedPointerButtonHiLo(MouseRight, true, 10.0f, 10.0f, 1u, 1u, 100u).IsOk());
            R2D_CHECK(app.FeedPointerButtonHiLo(MouseRight, false, 10.0f, 10.0f, 1u, 1u, 200u).IsOk());
            const auto back = app.ProcessBackAction();
            R2D_CHECK(back.IsOk() && !back.Value());
            R2D_CHECK(app.PopUiWindow().Code() == ErrorCode::UnsupportedPlatform);
            R2D_CHECK(app.ModalBarrierChangeCount() == 0u && app.TopUiWindowId().IsEmpty());
#endif

            // Generic HUD drag-out permanent click revocation + post-recovery first click!
            const HudLayoutInfo hud = app.QueryHudLayout();
            const float bx = static_cast<float>(hud.actionBtn.CenterX());
            const float by = static_cast<float>(hud.actionBtn.CenterY());
            const int32_t score0 = app.Snapshot().score;

            // Press down on actionBtn -> drag outside -> drag back -> release => 0 actions!
            R2D_CHECK(app.FeedPointerButtonHiLo(MouseLeft, true, bx, by, 1u, 2u, 100u).IsOk());
            R2D_CHECK(app.FeedPointerMoveHiLo(10.0f, 300.0f, 1u, 2u, 150u).IsOk());
            R2D_CHECK(app.FeedPointerMoveHiLo(bx, by, 1u, 2u, 180u).IsOk());
            R2D_CHECK(app.FeedPointerButtonHiLo(MouseLeft, false, bx, by, 1u, 2u, 200u).IsOk());
            R2D_CHECK(app.StepFixedTicks(1u).IsOk());
            dev.CompleteSubmissionsUpTo(dev.LastSubmittedToken().value);
            R2D_CHECK(app.Snapshot().score == score0);

            // Press down on actionBtn -> push & close overlay window -> release old press => 0 actions!
            R2D_CHECK(app.FeedPointerButtonHiLo(MouseLeft, true, bx, by, 1u, 2u, 300u).IsOk());
#if defined(NOVA_RUNTIME2D_HAS_UI) && NOVA_RUNTIME2D_HAS_UI
            R2D_CHECK(app.PushUiWindow(StringView("ov_cancel"), StringView(kOverlayRml), UiLayerMode::Overlay).IsOk());
            R2D_CHECK(app.CloseUiWindow(StringView("ov_cancel")).IsOk());
#else
            R2D_CHECK(app.PushUiWindow("ov_cancel", kOverlayRml).Code() == ErrorCode::UnsupportedPlatform);
            R2D_CHECK(app.CloseUiWindow("ov_cancel").Code() == ErrorCode::UnsupportedPlatform);
#endif
            R2D_CHECK(app.FeedPointerButtonHiLo(MouseLeft, false, bx, by, 1u, 2u, 400u).IsOk());
            R2D_CHECK(app.StepFixedTicks(1u).IsOk());
            dev.CompleteSubmissionsUpTo(dev.LastSubmittedToken().value);
            R2D_CHECK(app.Snapshot().score == score0);

            // PointerCancel also cancels press; fresh press+release executes ONCE (+10)!
            R2D_CHECK(app.FeedPointerButtonHiLo(MouseLeft, true, bx, by, 1u, 2u, 500u).IsOk());
            R2D_CHECK(app.FeedPointerCancelHiLo(1u, bx, by, 2u, 550u).IsOk());
            R2D_CHECK(app.FeedPointerButtonHiLo(MouseLeft, false, bx, by, 1u, 2u, 600u).IsOk());
            R2D_CHECK(app.StepFixedTicks(1u).IsOk());
            dev.CompleteSubmissionsUpTo(dev.LastSubmittedToken().value);
            R2D_CHECK(app.Snapshot().score == score0);

            R2D_CHECK(app.FeedPointerButtonHiLo(MouseLeft, true, bx, by, 1u, 2u, 700u).IsOk());
            R2D_CHECK(app.FeedPointerButtonHiLo(MouseLeft, false, bx, by, 1u, 2u, 750u).IsOk());
            R2D_CHECK(app.StepFixedTicks(1u).IsOk());
            dev.CompleteSubmissionsUpTo(dev.LastSubmittedToken().value);
            R2D_CHECK(app.Snapshot().score == score0 + kHudTapBonus);

            CheckTouchCancelAndNextHudTap(app, dev);
            CheckWebTouchCancelAfterPointerButton(app, dev);
#if defined(NOVA_RUNTIME2D_HAS_UI) && NOVA_RUNTIME2D_HAS_UI
            R2D_CHECK(app.RegisterProjectUiFile("ui/late.rcss", kStyle).Code() == ErrorCode::InvalidState);
#else
            R2D_CHECK(app.RegisterProjectUiFile("ui/late.rcss", kStyle).Code() == ErrorCode::UnsupportedPlatform);
#endif
            app.Shutdown();
        }
    }
    R2D_CHECK(heap.ActiveCount() == 0u && heap.ActiveBytes() == 0u && heap.InvalidDeallocationCount() == 0u);
}

// Test 19 / §5.5 #4. en-US is the end of the fallback chain, so a missing
// entry here cannot be repaired by borrowing a valid translation.
void TestHudMissingRequiredLocaleKey() noexcept {
    const int failuresBefore = gFailures;
    HeapAllocator heap;
    {
        auto devRes = MakeNullDevice(heap.Context());
        R2D_CHECK(devRes.IsOk());
        if (devRes.IsErr()) return;
        NullDevice& dev = *devRes.Value();
        ProjectConfig cfg{};
        cfg.allocator = heap.Context();
        cfg.device = &dev;
        cfg.gameId = StringView("hud_missing_required");
        test::UseArena(cfg);
        cfg.initialLocale = StringView("zh-Hans");
        cfg.enableUi = true;
        cfg.enUsCsvOverride = StringView(
            "key,text,args,note\n"
            "hud.title,Candidate,,HUD\n"
            "hud.level,Stage {level},level:number,HUD\n"
            "hud.score,Score {score},score:number,HUD\n"
            "hud.status.running,Running,,HUD\n"
            "hud.status.paused,Paused,,HUD\n"
            "hud.status.focus_lost,Focus Lost,,HUD\n"
            "hud.btn.action,Action,,HUD\n"
            "hud.btn.locale,ZH,,HUD\n"); // Only hud.btn.restart is absent.
        Runtime2DApp app;
        R2D_CHECK(app.Initialize(cfg).IsOk());
        if (!app.IsInitialized()) return;
        R2D_CHECK(app.RenderFrame().IsOk());
        dev.CompleteSubmissionsUpTo(dev.LastSubmittedToken().value);
        const RuntimeSnapshot before = app.Snapshot();
        const HudLayoutInfo layout = app.QueryHudLayout();
        const uint64_t generation = app.LocaleGeneration();
        R2D_CHECK(strcmp(before.activeLocale, "zh-Hans") == 0);
#if defined(NOVA_RUNTIME2D_HAS_UI) && NOVA_RUNTIME2D_HAS_UI
        R2D_CHECK(!layout.restartBtn.IsEmpty() && !layout.actionBtn.IsEmpty());

        R2D_CHECK(app.SetLocale(StringView("en-US")).Code() == ErrorCode::NotFound);
        R2D_CHECK(app.LastLocalePrepareBoundWrites() == 0u);
        R2D_CHECK(app.LocaleGeneration() == generation);
        R2D_CHECK(app.HudLocaleAppliedGeneration() == generation);
        R2D_CHECK(app.WindowStackLocaleAppliedGeneration() == generation);
        R2D_CHECK(app.GetLocalizedText(StringView("hud.btn.restart")) == StringView("重置"));
#else
        R2D_CHECK(layout.restartBtn.IsEmpty() && layout.actionBtn.IsEmpty());
        R2D_CHECK(app.SetLocale("en-US").IsOk());
        R2D_CHECK(app.LocaleGeneration() > generation);
        R2D_CHECK(app.HudLocaleAppliedGeneration() == app.LocaleGeneration());
        R2D_CHECK(app.WindowStackLocaleAppliedGeneration() == 0u && app.LastLocalePrepareBoundWrites() == 0u);
#endif
        R2D_CHECK(app.RenderFrame().IsOk());
        dev.CompleteSubmissionsUpTo(dev.LastSubmittedToken().value);
        const RuntimeSnapshot after = app.Snapshot();
#if defined(NOVA_RUNTIME2D_HAS_UI) && NOVA_RUNTIME2D_HAS_UI
        R2D_CHECK(after.worldStateHash == before.worldStateHash);
        R2D_CHECK(strcmp(after.activeLocale, before.activeLocale) == 0);
        R2D_CHECK(strcmp(after.hudTitleUtf8, before.hudTitleUtf8) == 0);
        R2D_CHECK(strcmp(after.hudLevelUtf8, before.hudLevelUtf8) == 0);
        R2D_CHECK(strcmp(after.hudScoreUtf8, before.hudScoreUtf8) == 0);
        R2D_CHECK(strcmp(after.hudStatusUtf8, before.hudStatusUtf8) == 0);
#else
        R2D_CHECK(StringView(after.activeLocale) == "en-US" && StringView(after.hudTitleUtf8) == "Candidate");
        R2D_CHECK(after.simTick == before.simTick && after.score == before.score);
#endif
        const HudLayoutInfo current = app.QueryHudLayout();
        const auto sameBox = [](HudBox a, HudBox b) noexcept {
            return a.x == b.x && a.y == b.y && a.width == b.width && a.height == b.height;
        };
        R2D_CHECK(sameBox(current.bar, layout.bar) && sameBox(current.title, layout.title));
        R2D_CHECK(sameBox(current.level, layout.level) && sameBox(current.score, layout.score));
        R2D_CHECK(sameBox(current.status, layout.status) && sameBox(current.actionBtn, layout.actionBtn));
        R2D_CHECK(sameBox(current.localeBtn, layout.localeBtn) && sameBox(current.restartBtn, layout.restartBtn));

        // Click the original target before any successful locale change can rebuild the HUD.
        const auto click = app.ClickPointer(layout.actionBtn.CenterX(), layout.actionBtn.CenterY(), 1u, 1000u);
        R2D_CHECK(click.IsOk() && click.Value() == kTestUiBuilt);
        R2D_CHECK(app.StepFixedTicks(1u).IsOk());
        R2D_CHECK(app.Snapshot().score == before.score + kHudTapBonus);
        R2D_CHECK(app.StepFixedTicks(1u).IsOk());
        R2D_CHECK(app.Snapshot().score == before.score + kHudTapBonus);
        R2D_CHECK(app.SetLocale(StringView("zh-Hant")).IsOk());
        R2D_CHECK(strcmp(app.Snapshot().activeLocale, "zh-Hant") == 0);
        app.Shutdown();
    }
    R2D_CHECK(heap.ActiveCount() == 0u && heap.ActiveBytes() == 0u && heap.InvalidDeallocationCount() == 0u);
    if (gFailures == failuresBefore) {
#if defined(NOVA_RUNTIME2D_HAS_UI) && NOVA_RUNTIME2D_HAS_UI
        printf("  PASS HudMissingRequiredLocaleKey: hud.btn.restart NotFound, layout retained, first click +10 once\n");
#else
        printf("  PASS text locale published without HUD-only key or action binding\n");
#endif
    }
}


// ============================================================================
// Test 19: C22-03 Joint C13/C15/C16 Checked Locale Publish & Zero-Scratch UI
// ============================================================================
void TestC2203JointLocalePublishAndZeroScratchUi() noexcept {
    printf("[Test 19] C22-03 Joint HUD+WindowStack locale transaction (7th-field fail, hidden btn, 0 scratch copy)...\n");
    TestHudMissingRequiredLocaleKey();
    HeapAllocator heap;
    AllocatorContext alloc = heap.Context();
    {
        auto devRes = MakeNullDevice(alloc);
        R2D_CHECK(devRes.IsOk());
        NullDevice& dev = *devRes.Value();

        Runtime2DApp app;
        ProjectConfig cfg{};
        cfg.allocator = alloc;
        cfg.device = &dev;
        cfg.gameId = StringView("c22_03_joint_loc");
        test::UseArena(cfg);
        cfg.initialLocale = StringView("zh-Hans");
        cfg.enableUi = true;
        R2D_CHECK(app.Initialize(cfg).IsOk());

        // 0. Zero uiScratchGraphics copy + per-chunk NotifyBatchSubmitted verification!
        R2D_CHECK(app.RenderFrame().IsOk());
        dev.CompleteSubmissionsUpTo(dev.LastSubmittedToken().value);
        Runtime2DApp::UiGlyphStats glyphs{};
        R2D_CHECK(app.QueryUiGlyphStats(glyphs) == kTestUiBuilt);
        R2D_CHECK(glyphs.regularWaitIdleCount == 0u);
        const UiRenderCostStats uiCost = app.LastUiRenderCostStats();
        printf("  ui_direct_stats directChunks=%u directCpuBytes=%llu scratchDraws=%llu scratchBytes=%llu batchNotifies=%llu pageSamples=%llu\n",
               uiCost.uiSubmittedChunksLastFrame,
               static_cast<unsigned long long>(uiCost.graphics2DDirectCpuBytes),
               static_cast<unsigned long long>(uiCost.uiScratchCopyDraws),
               static_cast<unsigned long long>(uiCost.uiScratchCopyBytes),
               static_cast<unsigned long long>(uiCost.uiBatchNotifications),
               static_cast<unsigned long long>(uiCost.uiPageSamples));
        R2D_CHECK(uiCost.uiScratchCopyBytes == 0u && uiCost.uiScratchCopyDraws == 0u);
#if defined(NOVA_RUNTIME2D_HAS_UI) && NOVA_RUNTIME2D_HAS_UI
        R2D_CHECK(uiCost.uiSubmittedChunksLastFrame > 0u && uiCost.uiBatchNotifications > 0u &&
                  uiCost.uiPageSamples > 0u);

        // Push a non-modal window with a required hit target so WindowStack participates in joint locale publish!
        static const char* kWinZh =
            "<rml><head></head><body style=\"width:640px;height:384px;margin:0;padding:0;\">"
            "<div id=\"win_box\" style=\"position:absolute;left:220px;top:160px;width:200px;height:100px;\">"
            "<button id=\"win_ok\" style=\"display:block;width:120px;height:36px;\">OK_ZH</button>"
            "</div></body></rml>";
        static const char* kWinEn =
            "<rml><head></head><body style=\"width:640px;height:384px;margin:0;padding:0;\">"
            "<div id=\"win_box\" style=\"position:absolute;left:220px;top:160px;width:200px;height:100px;\">"
            "<button id=\"win_ok\" style=\"display:block;width:120px;height:36px;\">OK_EN</button>"
            "</div></body></rml>";
        static const char* kWinHiddenOk =
            "<rml><head></head><body style=\"width:640px;height:384px;margin:0;padding:0;\">"
            "<div id=\"win_box\" style=\"position:absolute;left:220px;top:160px;width:200px;height:100px;\">"
            "<button id=\"win_ok\" style=\"display:none;width:120px;height:36px;\">HIDDEN</button>"
            "</div></body></rml>";
        const StringView reqWinHit[1]{StringView("win_ok")};
        UiWindowRequest wreq{};
        wreq.windowId = StringView("status_win");
        wreq.mode = UiLayerMode::Overlay;
        wreq.rmlContent = StringView(kWinZh);
        wreq.requiredHitElementIds = Span<const StringView>(reqWinHit, 1u);
        R2D_CHECK(app.PushUiWindow(wreq).IsOk());

        // 1. Valid joint switch zh-Hans -> en-US (HUD + WindowStack commit together!)
        UiWindowLocaleReloadItem ovEn{};
        ovEn.windowId = StringView("status_win");
        ovEn.rmlContent = StringView(kWinEn);
        ovEn.reloadDocument = true;
        ovEn.requiredHitElementIds = Span<const StringView>(reqWinHit, 1u);
        R2D_CHECK(app.SetLocaleWithWindowOverrides(StringView("en-US"),
                                                   Span<const UiWindowLocaleReloadItem>(&ovEn, 1u))
                      .IsOk());
        const uint64_t enGen = app.LocaleGeneration();
        R2D_CHECK(app.HudLocaleAppliedGeneration() == enGen);
        R2D_CHECK(app.WindowStackLocaleAppliedGeneration() == enGen);
        R2D_CHECK(app.LastLocalePrepareBoundWrites() == 7u);
        R2D_CHECK(strcmp(app.Snapshot().activeLocale, "en-US") == 0);
        R2D_CHECK(strstr(app.Snapshot().hudTitleUtf8, "Nova") != nullptr);

        // 2. Real 7th-field SetBoundText failure (after 6 real DOM writes succeed!) -> preserves en-US intact!
        app.SetHudLastFieldFaultForTest(true);
        const Result<void> fail7 = app.SetLocale(StringView("zh-Hans"));
        app.SetHudLastFieldFaultForTest(false);
        R2D_CHECK(fail7.IsErr());
        R2D_CHECK(app.LastLocalePrepareBoundWrites() == 6u);
        R2D_CHECK(app.LocaleGeneration() == enGen);
        R2D_CHECK(app.HudLocaleAppliedGeneration() == enGen);
        R2D_CHECK(app.WindowStackLocaleAppliedGeneration() == enGen);
        R2D_CHECK(strcmp(app.Snapshot().activeLocale, "en-US") == 0);
        R2D_CHECK(strstr(app.Snapshot().hudTitleUtf8, "Nova") != nullptr);

        // 3. Hidden HUD button candidate (display:none on action_btn) -> rejected by IsHitTarget!
        static const char* kHudHiddenBtnRml =
            "<rml><head><link type=\"text/rcss\" href=\"default_hud.rcss\"/></head>"
            "<body data-model=\"hud\"><div id=\"hud_bar\">"
            "<div id=\"hud_title\">{{ title_text }}</div>"
            "<div id=\"hud_level\">{{ level_text }}</div>"
            "<div id=\"hud_score\">{{ score_text }}</div>"
            "<div id=\"hud_status\">{{ status_text }}</div>"
            "<button id=\"action_btn\" style=\"display:none;\" data-event-click=\"ui_action(1)\">{{ action_label }}</button>"
            "<button id=\"locale_btn\" data-event-click=\"ui_locale(1)\">{{ locale_label }}</button>"
            "<button id=\"restart_btn\" data-event-click=\"ui_restart(1)\">{{ restart_label }}</button>"
            "</div></body></rml>";
        app.SetHudLocaleCandidateRmlOverride(StringView(kHudHiddenBtnRml));
        R2D_CHECK(app.SetLocale(StringView("zh-Hans")).IsErr());
        R2D_CHECK(app.LocaleGeneration() == enGen);
        R2D_CHECK(app.HudLocaleAppliedGeneration() == enGen);
        R2D_CHECK(app.WindowStackLocaleAppliedGeneration() == enGen);
        R2D_CHECK(strcmp(app.Snapshot().activeLocale, "en-US") == 0);

        // 4. WindowStack hidden required hit target failure -> rolls back BOTH HUD AND WindowStack!
        UiWindowLocaleReloadItem ovHidden{};
        ovHidden.windowId = StringView("status_win");
        ovHidden.rmlContent = StringView(kWinHiddenOk);
        ovHidden.reloadDocument = true;
        ovHidden.requiredHitElementIds = Span<const StringView>(reqWinHit, 1u);
        R2D_CHECK(app.SetLocaleWithWindowOverrides(StringView("zh-Hans"),
                                                   Span<const UiWindowLocaleReloadItem>(&ovHidden, 1u))
                      .IsErr());
        R2D_CHECK(app.LocaleGeneration() == enGen);
        R2D_CHECK(app.HudLocaleAppliedGeneration() == enGen);
        R2D_CHECK(app.WindowStackLocaleAppliedGeneration() == enGen);
        R2D_CHECK(strcmp(app.Snapshot().activeLocale, "en-US") == 0);

        // Close overlay so we can test HUD press cancel across locale switch & post-recovery first click!
        R2D_CHECK(app.CloseUiWindow(StringView("status_win")).IsOk());
        const HudLayoutInfo enHud = app.QueryHudLayout();
        const int32_t scoreBefore = app.Snapshot().score;
        R2D_CHECK(!enHud.actionBtn.IsEmpty());

        // Press down on actionBtn -> switch locale en-US -> zh-Hans -> release old press => 0 actions!
        R2D_CHECK(app.FeedPointerButton(MouseLeft, true, static_cast<float>(enHud.actionBtn.CenterX()),
                                        static_cast<float>(enHud.actionBtn.CenterY()), 1u, 50000u)
                      .IsOk());
        R2D_CHECK(app.SetLocale(StringView("zh-Hans")).IsOk());
        R2D_CHECK(app.LocaleGeneration() > enGen);
        R2D_CHECK(app.HudLocaleAppliedGeneration() == app.LocaleGeneration());
        R2D_CHECK(app.WindowStackLocaleAppliedGeneration() == app.LocaleGeneration());
        R2D_CHECK(app.FeedPointerButton(MouseLeft, false, static_cast<float>(enHud.actionBtn.CenterX()),
                                        static_cast<float>(enHud.actionBtn.CenterY()), 1u, 51000u)
                      .IsOk());
        R2D_CHECK(app.StepFixedTicks(1u).IsOk());
        R2D_CHECK(app.Snapshot().score == scoreBefore);

        // First fresh click after locale recovery executes ONCE (+10 score)!
        const HudLayoutInfo zhHud = app.QueryHudLayout();
        R2D_CHECK(app.FeedPointerButton(MouseLeft, true, static_cast<float>(zhHud.actionBtn.CenterX()),
                                        static_cast<float>(zhHud.actionBtn.CenterY()), 1u, 52000u)
                      .IsOk());
        R2D_CHECK(app.FeedPointerButton(MouseLeft, false, static_cast<float>(zhHud.actionBtn.CenterX()),
                                        static_cast<float>(zhHud.actionBtn.CenterY()), 1u, 52100u)
                      .IsOk());
        R2D_CHECK(app.StepFixedTicks(1u).IsOk());
        R2D_CHECK(app.Snapshot().score == scoreBefore + 10);
#else
        R2D_CHECK(uiCost.uiSubmittedChunksLastFrame == 0u && uiCost.uiBatchNotifications == 0u &&
                  uiCost.uiPageSamples == 0u && uiCost.graphics2DDirectCpuBytes == 0u);
        const auto generation = app.LocaleGeneration();
        R2D_CHECK(app.SetLocale("en-US").IsOk());
        R2D_CHECK(app.LocaleGeneration() > generation);
        R2D_CHECK(app.HudLocaleAppliedGeneration() == app.LocaleGeneration());
        R2D_CHECK(app.WindowStackLocaleAppliedGeneration() == 0u && app.LastLocalePrepareBoundWrites() == 0u);
        R2D_CHECK(strstr(app.Snapshot().hudTitleUtf8, "Nova") != nullptr);
        const uint64_t en = app.LocaleGeneration();
        const auto hash = app.ComputeWorldStateHash();
        R2D_CHECK(app.SetLocale("missing-locale").IsErr());
        R2D_CHECK(app.LocaleGeneration() == en && app.ComputeWorldStateHash() == hash);
        R2D_CHECK(app.SetLocale("zh-Hans").IsOk());
        R2D_CHECK(app.LocaleGeneration() > en && StringView(app.Snapshot().activeLocale) == "zh-Hans");
        R2D_CHECK(app.StepFixedTicks(1u).IsOk() && app.PendingUiActionCount() == 0u);
        printf("  PASS text-only locale publication and rollback, no DOM bindings or draw calls\n");
#endif
        R2D_CHECK(app.RenderFrame().IsOk());
        dev.CompleteSubmissionsUpTo(dev.LastSubmittedToken().value);
        R2D_CHECK(app.LastUiRenderCostStats().uiScratchCopyBytes == 0u);

        app.Shutdown();
    }
    R2D_CHECK(heap.ActiveCount() == 0u && heap.ActiveBytes() == 0u && heap.InvalidDeallocationCount() == 0u);
}

#include "hierarchy_visibility.inc"
#include "camera_projection.inc"

// ============================================================================
// Test 20: C22-04 Read-only StageExtract vs StageRender, Separate Visibility Tags & Extract Fault
// ============================================================================
void TestC2204ReadOnlyStageExtractAndVisibilitySeparation() {
    printf("[Test 20] C22-04 StageExtract read-only snapshot, visibility tag separation & extract fault...\n");
    TestHierarchyWorldVisibility();
    {
        HeapAllocator projectionHeap;
        auto dev = MakeNullDevice(projectionHeap.Context());
        R2D_CHECK(dev.IsOk() && CheckCameraProjection(projectionHeap.Context(), *dev.Value(), nullptr, {}).IsOk());
    }
    HeapAllocator heap;
    AllocatorContext alloc = heap.Context();
    {
        auto devRes = MakeNullDevice(alloc);
        R2D_CHECK(devRes.IsOk());
        NullDevice& dev = *devRes.Value();

        Runtime2DApp app;
        ProjectConfig cfg{};
        cfg.allocator = alloc;
        cfg.device = &dev;
        cfg.gameId = StringView("c22_04_extract");
        cfg.buildId = StringView("c22-04-build-01");
        cfg.sessionId = UINT64_C(0x2204000000000001);
        cfg.requireExplicitSessionIdentity = true;
        test::UseArena(cfg);
        cfg.enableUi = true;
        R2D_CHECK(app.Initialize(cfg).IsOk());

        // Step 3 fixed ticks via AdvanceFrame (exercises Kernel StageExtract -> StageRender).
        for (uint32_t i = 0u; i < 3u; ++i) {
            R2D_CHECK(app.AdvanceFrame(1.0 / 60.0).IsOk());
            dev.CompleteSubmissionsUpTo(dev.LastSubmittedToken().value);
        }

        const RuntimeSnapshot snapAfterSim = app.Snapshot();
        const uint64_t hashAfterSim = app.ComputeWorldStateHash();
        const uint64_t committedBefore = app.CommittedStepCount();
        const ExtractedFrameSnapshotInfo ext0 = app.LastExtractedSnapshot();
        const VisibilityPassStats fixed0 = app.LastFixedStepVisibilityStats();
        const VisibilityPassStats visual0 = app.LastVisualVisibilityStats();

        R2D_CHECK(ext0.valid);
        R2D_CHECK(ext0.worldKey == app.ActiveWorldKey());
        R2D_CHECK(ext0.simTick == snapAfterSim.simTick);
        R2D_CHECK(ext0.surfaceVersion == app.SurfaceVersion());
        R2D_CHECK(ext0.viewportWidth == kDefaultViewportWidth && ext0.viewportHeight == kDefaultViewportHeight);
        R2D_CHECK(ext0.safeAreaRect.size.x > 0.0f && ext0.safeAreaRect.size.y > 0.0f);
        R2D_CHECK(ext0.assetPublishedVersion >= 1u && ext0.assetLeaseSequence >= 1u);
        R2D_CHECK(ext0.deviceGeneration == app.ActiveDeviceGeneration() && ext0.deviceGeneration >= 1u);
        R2D_CHECK(fixed0.tag == VisibilityPassTag::FixedStepGameplay);
        R2D_CHECK(visual0.tag == VisibilityPassTag::VisualInterpolated);
        R2D_CHECK(ext0.fixedVisibility.tag == VisibilityPassTag::FixedStepGameplay);
        R2D_CHECK(ext0.visualVisibility.tag == VisibilityPassTag::VisualInterpolated);
        R2D_CHECK(ext0.stageCosts.timingAvailable);

        // Multiple display-only RenderFrame() calls must advance visual culling & extractSeq
        // WITHOUT mutating FixedStepGameplay visibility, simTick, committedStepCount, or worldStateHash!
        const uint64_t present0 = app.PresentFrameId();
        for (uint32_t f = 0u; f < 3u; ++f) {
            R2D_CHECK(app.RenderFrame().IsOk());
            dev.CompleteSubmissionsUpTo(dev.LastSubmittedToken().value);
        }
        const VisibilityPassStats fixed1 = app.LastFixedStepVisibilityStats();
        const VisibilityPassStats visual1 = app.LastVisualVisibilityStats();
        const ExtractedFrameSnapshotInfo ext1 = app.LastExtractedSnapshot();
        R2D_CHECK(app.PresentFrameId() == present0 + 3u);
        R2D_CHECK(ext1.extractSeq == ext0.extractSeq + 3u);
        R2D_CHECK(visual1.passSeq == visual0.passSeq + 3u);
        R2D_CHECK(fixed1.passSeq == fixed0.passSeq && fixed1.simTick == fixed0.simTick &&
                  fixed1.visibilityHash == fixed0.visibilityHash);
        R2D_CHECK(app.Snapshot().simTick == snapAfterSim.simTick);
        R2D_CHECK(app.CommittedStepCount() == committedBefore);
        R2D_CHECK(app.ComputeWorldStateHash() == hashAfterSim);
        R2D_CHECK(app.LastVisualActorVisibility().Size() == app.LastActorVisibility().Size());

        // Counterexample: StageExtract failure discards candidate frame, never advances presentFrameId or simTick.
        const uint64_t presentBeforeFault = app.PresentFrameId();
        const uint64_t subsBeforeFault = dev.Stats().submissionsSucceeded;
        app.SetExtractFaultForTest(true);
        R2D_CHECK(app.RenderFrame().IsErr());
        R2D_CHECK(app.PresentFrameId() == presentBeforeFault);
        R2D_CHECK(dev.Stats().submissionsSucceeded == subsBeforeFault);
        R2D_CHECK(app.Snapshot().simTick == snapAfterSim.simTick);
        R2D_CHECK(app.ComputeWorldStateHash() == hashAfterSim);

        // Recovery on next frame succeeds cleanly.
        R2D_CHECK(app.RenderFrame().IsOk());
        dev.CompleteSubmissionsUpTo(dev.LastSubmittedToken().value);
        R2D_CHECK(app.PresentFrameId() == presentBeforeFault + 1u);

        printf("  c22_04_extract seq=%llu fixedSeq=%llu visualSeq=%llu extractNs=%llu encodeNs=%llu presentNs=%llu\n",
               static_cast<unsigned long long>(ext1.extractSeq), static_cast<unsigned long long>(fixed1.passSeq),
               static_cast<unsigned long long>(visual1.passSeq),
               static_cast<unsigned long long>(ext1.stageCosts.extractDurationNs),
               static_cast<unsigned long long>(ext1.stageCosts.encodeDurationNs),
               static_cast<unsigned long long>(ext1.stageCosts.presentDurationNs));

        app.Shutdown();
    }
    R2D_CHECK(heap.ActiveCount() == 0u && heap.ActiveBytes() == 0u && heap.InvalidDeallocationCount() == 0u);
}

// ============================================================================
// Test 21: C22-04 C09 RenderGraph 7-Slot + C10 BatchFrames2D + Missing Decl / Feedback Loop / Partial Submit / Slot Full
// ============================================================================
void TestC2204RenderGraph7SlotAndBatchFramesCounterexamples() {
    {
        using namespace nova::runtime2d::detail;
        const Error slot{ErrorCode::OutOfCapacity, StringView(kFrameSlotBackpressureSource), {}, 0u};
        const Error glyph{ErrorCode::OutOfCapacity, StringView("UI.GlyphAtlas.InFlight"), {}, 0u};
        R2D_CHECK(IsPresentationBackpressure(slot) && !IsGlyphFencePending(slot));
        R2D_CHECK(IsPresentationBackpressure(glyph) && !IsFrameSlotBackpressure(glyph));
        R2D_CHECK(!IsPresentationBackpressure({ErrorCode::DeviceLost, glyph.sourceTag, {}, 0u}));
        R2D_CHECK(!IsPresentationBackpressure({ErrorCode::InvalidState, slot.sourceTag, {}, 0u}));
        R2D_CHECK(!IsPresentationBackpressure({ErrorCode::OutOfCapacity, StringView("UI.GlyphAtlas"), {}, 0u}));
        R2D_CHECK(!IsPresentationBackpressure({ErrorCode::OutOfCapacity, StringView("BatchFrames2D"), {}, 0u}));
    }
    printf("[Test 21] C22-04 RenderGraph 7-slot, BatchFrames2D & missing-decl/feedback/partial-submit counterexamples...\n");
    HeapAllocator heap;
    AllocatorContext alloc = heap.Context();
    {
        auto devRes = MakeNullDevice(alloc);
        R2D_CHECK(devRes.IsOk());
        NullDevice& dev = *devRes.Value();

        Runtime2DApp app;
        ProjectConfig cfg{};
        cfg.allocator = alloc;
        cfg.device = &dev;
        cfg.gameId = StringView("c22_04_rgraph");
        cfg.buildId = StringView("c22-04-build-02");
        cfg.sessionId = UINT64_C(0x2204000000000002);
        cfg.requireExplicitSessionIdentity = true;
        test::UseArena(cfg);
        cfg.enableUi = true;
        R2D_CHECK(app.Initialize(cfg).IsOk());

        // Warm steady-state frames: plan cache hits & bind group cache hits must rise with 0 WaitIdle.
        for (uint32_t f = 0u; f < 4u; ++f) {
            R2D_CHECK(app.RenderFrame().IsOk());
            dev.CompleteSubmissionsUpTo(dev.LastSubmittedToken().value);
        }
        const RenderGraphTelemetry telSteady = app.LastRenderGraphTelemetry();
        printf("  steady_plan hits=%llu misses=%llu invalidation=%u\n",
               static_cast<unsigned long long>(telSteady.planCacheHits),
               static_cast<unsigned long long>(telSteady.planCacheMisses), telSteady.lastInvalidationMask);
        R2D_CHECK(telSteady.enabledPassCount == 2u);
        R2D_CHECK(telSteady.dependencyEdgeCount >= 1u);
        R2D_CHECK(telSteady.planCacheHits >= 1u);
        R2D_CHECK(telSteady.bindGroupCacheLimit == 128u && telSteady.bindGroupCacheHits >= 1u);
        R2D_CHECK(telSteady.lastPresented && telSteady.lastAllSegmentsSucceeded);
        R2D_CHECK(app.Snapshot().lastRenderStats.waitIdleCalls == 0u);

        const uint64_t simBeforeFaults = app.Snapshot().simTick;

        // Counterexample A: Missing sampled texture declaration -> rejected by VerifyPassEncodedAccesses BEFORE Submit.
        const uint64_t subsA = dev.Stats().submissionsSucceeded;
        const uint64_t presA = app.PresentFrameId();
        app.SetRenderGraphFaultModeForTest(RenderGraphFaultMode::OmitSampledTextureDecl);
        R2D_CHECK(app.RenderFrame().IsErr());
        R2D_CHECK(dev.Stats().submissionsSucceeded == subsA);
        R2D_CHECK(app.PresentFrameId() == presA);
        R2D_CHECK(!app.LastRenderGraphTelemetry().lastPresented);
        R2D_CHECK(app.Snapshot().simTick == simBeforeFaults);

        // Counterexample B: Intra-pass feedback loop (attachment + sampled read of same target) -> rejected by BuildDependencyGraph.
        const uint64_t subsB = dev.Stats().submissionsSucceeded;
        const uint64_t presB = app.PresentFrameId();
        app.SetRenderGraphFaultModeForTest(RenderGraphFaultMode::InjectFeedbackLoopDecl);
        R2D_CHECK(app.RenderFrame().IsErr());
        R2D_CHECK(dev.Stats().submissionsSucceeded == subsB);
        R2D_CHECK(app.PresentFrameId() == presB);
        R2D_CHECK(!app.LastRenderGraphTelemetry().lastPresented);

        // Recovery after clearing declaration faults.
        app.SetRenderGraphFaultModeForTest(RenderGraphFaultMode::None);
        R2D_CHECK(app.RenderFrame().IsOk());
        dev.CompleteSubmissionsUpTo(dev.LastSubmittedToken().value);
        R2D_CHECK(app.PresentFrameId() == presB + 1u);

        // Positive 2-segment split via ExecuteSegmentedFrame.
        app.SetRenderGraphFaultModeForTest(RenderGraphFaultMode::ForceTwoSegmentSplit);
        R2D_CHECK(app.RenderFrame().IsOk());
        dev.CompleteSubmissionsUpTo(dev.LastSubmittedToken().value);
        const RenderGraphTelemetry telSegOk = app.LastRenderGraphTelemetry();
        R2D_CHECK(telSegOk.lastTotalSegments == 2u && telSegOk.lastSucceededSegments == 2u &&
                  telSegOk.lastAllSegmentsSucceeded && telSegOk.lastPresented);

        // Counterexample C: Multi-segment failure after segment 0 commits -> retains prefix token, forbids partial present!
        const uint64_t presC = app.PresentFrameId();
        const uint64_t subsC = dev.Stats().submissionsSucceeded;
        app.SetRenderGraphFaultModeForTest(RenderGraphFaultMode::FailSecondSegmentPreSubmit);
        R2D_CHECK(app.RenderFrame().IsErr());
        const RenderGraphTelemetry telPartial = app.LastRenderGraphTelemetry();
        R2D_CHECK(dev.Stats().submissionsSucceeded == subsC + 1u);
        R2D_CHECK(telPartial.lastTotalSegments == 2u && telPartial.lastSucceededSegments == 1u &&
                  telPartial.lastFailedSegmentIndex == 1u);
        R2D_CHECK(telPartial.lastValidPrefixToken.IsValid());
        R2D_CHECK(!telPartial.lastPresented && app.PresentFrameId() == presC);
        R2D_CHECK(app.Snapshot().simTick == simBeforeFaults);
        dev.CompleteSubmissionsUpTo(dev.LastSubmittedToken().value);

        // Recovery after partial failure.
        app.SetRenderGraphFaultModeForTest(RenderGraphFaultMode::None);
        R2D_CHECK(app.RenderFrame().IsOk());
        dev.CompleteSubmissionsUpTo(dev.LastSubmittedToken().value);
        R2D_CHECK(app.PresentFrameId() == presC + 1u);

        // Counterexample D: All 3 triple-buffered frame slots in-flight -> 4th RenderFrame rejected (allowStallReclaim=false).
        rhi::SubmissionToken firstInFlight{};
        for (uint32_t s = 0u; s < 3u; ++s) {
            R2D_CHECK(app.RenderFrame().IsOk());
            if (s == 0u) {
                firstInFlight = dev.LastSubmittedToken();
            }
        }
        const uint64_t presBusy = app.PresentFrameId();
        R2D_CHECK(app.RenderFrame().Code() == ErrorCode::OutOfCapacity);
        R2D_CHECK(app.PresentFrameId() == presBusy);
        R2D_CHECK(app.LastRenderGraphTelemetry().busyFrameRejections >= 1u);
        R2D_CHECK(!app.Snapshot().hasFatalError && app.Snapshot().simTick == simBeforeFaults);
        R2D_CHECK(app.Snapshot().lastRenderStats.waitIdleCalls == 0u);
        // Complete oldest slot -> 4th frame now succeeds cleanly with 0 WaitIdle!
        dev.CompleteSubmissionsUpTo(firstInFlight.value);
        R2D_CHECK(app.RenderFrame().IsOk());
        R2D_CHECK(app.PresentFrameId() == presBusy + 1u);
        R2D_CHECK(app.Snapshot().lastRenderStats.waitIdleCalls == 0u);

        // D2: All three slots are busy again. Each host delta commits exactly once even if presentation fails.
        const uint64_t subsBusy = dev.Stats().submissionsSucceeded;
        for (uint32_t i = 1u; i <= 2u; ++i) {
            R2D_CHECK(app.AdvanceFrame(kDefaultFixedDt).Code() == ErrorCode::OutOfCapacity);
            const RuntimeSnapshot busy = app.Snapshot();
            R2D_CHECK(!busy.hasFatalError && busy.fatalError[0] == '\0');
            R2D_CHECK(app.LastFrameReport().committedSteps == 1u);
            R2D_CHECK(busy.simTick == simBeforeFaults + i && busy.kernelTick == busy.simTick);
            R2D_CHECK(busy.lastRenderStats.waitIdleCalls == 0u);
            R2D_CHECK(dev.Stats().submissionsSucceeded == subsBusy && app.PresentFrameId() == presBusy + 1u);
            const RenderGraphTelemetry rejected = app.LastRenderGraphTelemetry();
            R2D_CHECK(!rejected.lastPresented && rejected.lastSucceededSegments == 0u);
            R2D_CHECK(!rejected.lastValidPrefixToken.IsValid());
        }
        dev.CompleteAllSubmissions();
        R2D_CHECK(app.AdvanceFrame(0.0).IsOk());
        R2D_CHECK(app.LastFrameReport().committedSteps == 0u && app.Snapshot().simTick == simBeforeFaults + 2u);
        R2D_CHECK(app.LastRenderGraphTelemetry().lastPresented && app.PresentFrameId() == presBusy + 2u);
        R2D_CHECK(app.AdvanceFrame(kDefaultFixedDt).IsOk());
        R2D_CHECK(app.Snapshot().simTick == simBeforeFaults + 3u && app.PresentFrameId() == presBusy + 3u);
        R2D_CHECK(!app.Snapshot().hasFatalError && app.Snapshot().lastRenderStats.waitIdleCalls == 0u);
        dev.CompleteAllSubmissions();

        // D3: The same error code from actual device submission must still enter the fatal path.
        dev.SimulateNextSubmitFailure(ErrorCode::OutOfCapacity);
        R2D_CHECK(app.AdvanceFrame(0.0).Code() == ErrorCode::OutOfCapacity);
        R2D_CHECK(app.Snapshot().hasFatalError && app.PresentFrameId() == presBusy + 3u);

        // Counterexample E (P1-03): 65th distinct sampled texture MUST return OutOfCapacity (never silently drop!),
        // and partial upload failure MUST NEVER leave unuploaded buffers marked validly initialized in ResourceStateTracker!
        {
            auto devLimRes = MakeNullDevice(alloc);
            R2D_CHECK(devLimRes.IsOk());
            NullDevice& devLim = *devLimRes.Value();

            Renderer2D r2d;
            Renderer2DConfig rcfg{};
            rcfg.allocator = alloc;
            rcfg.device = &devLim;
            rcfg.width = 128u;
            rcfg.height = 128u;
            R2D_CHECK(r2d.Initialize(rcfg).IsOk());

            render::Graphics2D gfx;
            render::Batcher2D b2d;
            R2D_CHECK(gfx.Initialize(alloc, 128u, 256u, 512u).IsOk());
            R2D_CHECK(b2d.Initialize(alloc, 128u, 256u, 512u).IsOk());
            r2d.ConfigureGraphics(gfx);

            // E1: Partial upload failure on fresh renderer -> must fail with 0 submissions and NOT mark buffers valid!
            gfx.BeginFrame();
            r2d.ConfigureGraphics(gfx);
            R2D_CHECK(gfx.DrawRect(Rect2(Vec2(0.0f, 0.0f), Vec2(16.0f, 16.0f)), 0xFFFFFFFFu).IsOk());
            const uint64_t subsPreMid = devLim.Stats().submissionsSucceeded;
            r2d.SetRenderGraphFaultMode(RenderGraphFaultMode::FailMidUpload);
            R2D_CHECK(r2d.RenderFrame(gfx, b2d, rhi::ColorF{0.0f, 0.0f, 0.0f, 1.0f}).Code() == ErrorCode::IOError);
            R2D_CHECK(devLim.Stats().submissionsSucceeded == subsPreMid);
            R2D_CHECK(!r2d.LastRenderGraphTelemetry().lastPresented);
            // Verify failed upload buffers are NOT marked validly initialized in ResourceStateTracker!
            const Span<const render::BatchUpload2D> failedUploads = b2d.Uploads();
            R2D_CHECK(!failedUploads.IsEmpty());
            for (size_t ui = 0u; ui < failedUploads.Size(); ++ui) {
                R2D_CHECK(!r2d.IsBufferValidInTracker(failedUploads[ui].buffer));
            }
            // Clear fault -> next frame succeeds and marks buffers valid!
            r2d.SetRenderGraphFaultMode(RenderGraphFaultMode::None);
            R2D_CHECK(r2d.RenderFrame(gfx, b2d, rhi::ColorF{0.0f, 0.0f, 0.0f, 1.0f}).IsOk());
            devLim.CompleteAllSubmissions();
            R2D_CHECK(r2d.LastRenderGraphTelemetry().lastPresented);

            // E2: Create 65 distinct sampled textures; 64 total (white + 63) succeeds, 65th (white + 64) MUST return OutOfCapacity!
            // TD-015: Upload real 2x2 RGBA8 pixels to each texture via CopyBufferToTexture so E2 tests texture capacity honestly.
            rhi::TextureHandle extraTex[64]{};
            {
                rhi::BufferDesc stBd{};
                stBd.usage = rhi::BufferUsage::CopySrc | rhi::BufferUsage::CopyDst;
                stBd.memory = rhi::MemoryType::CPUToGPU;
                stBd.size = 16u;
                Result<rhi::BufferHandle> stRes = devLim.CreateBuffer(stBd);
                R2D_CHECK(stRes.IsOk());
                const uint8_t px2x2[16] = {
                    255u, 255u, 255u, 255u, 255u, 255u, 255u, 255u,
                    255u, 255u, 255u, 255u, 255u, 255u, 255u, 255u,
                };
                if (stRes.IsOk()) {
                    R2D_CHECK(devLim.WriteBuffer(stRes.Value(), 0u, Span<const uint8_t>(px2x2, sizeof(px2x2))).IsOk());
                }
                rhi::CommandEncoder initEnc;
                R2D_CHECK(initEnc.Initialize(devLim, alloc, {}).IsOk());
                for (uint32_t ti = 0u; ti < 64u; ++ti) {
                    rhi::TextureDesc td{};
                    td.dimension = rhi::TextureDimension::Dim2D;
                    td.format = rhi::Format::RGBA8Unorm;
                    td.extent = rhi::Extent3D{2u, 2u, 1u};
                    td.mipLevels = 1u;
                    td.usage = rhi::TextureUsage::Sampled | rhi::TextureUsage::CopyDst;
                    Result<rhi::TextureHandle> th = devLim.CreateTexture(td);
                    R2D_CHECK(th.IsOk());
                    if (th.IsOk()) {
                        extraTex[ti] = th.Value();
                        if (stRes.IsOk()) {
                            rhi::BufferTextureCopy cp{};
                            cp.buffer = stRes.Value();
                            cp.bufferOffset = 0u;
                            cp.bytesPerRow = 8u;
                            cp.rowsPerImage = 2u;
                            cp.texture = extraTex[ti];
                            cp.origin = rhi::Origin3D{0u, 0u, 0u};
                            cp.extent = rhi::Extent3D{2u, 2u, 1u};
                            R2D_CHECK(initEnc.CopyBufferToTexture(cp).IsOk());
                        }
                    }
                }
                Result<rhi::CommandBuffer> initCmd = initEnc.Finish();
                R2D_CHECK(initCmd.IsOk());
                if (initCmd.IsOk()) {
                    R2D_CHECK(devLim.Submit(initCmd.Value()).IsOk());
                    R2D_CHECK(devLim.WaitIdle().IsOk());
                }
                if (stRes.IsOk()) {
                    R2D_CHECK(devLim.DestroyBuffer(stRes.Value()).IsOk());
                    devLim.Poll();
                }
            }
            // 64 distinct sampled textures (white + 63 extra) -> PASS.
            gfx.BeginFrame();
            r2d.ConfigureGraphics(gfx);
            for (uint32_t ti = 0u; ti < 63u; ++ti) {
                R2D_CHECK(gfx.DrawImage(extraTex[ti], Rect2(Vec2(static_cast<float>(ti), 0.0f), Vec2(4.0f, 4.0f)),
                                        Rect2(Vec2(0.0f, 0.0f), Vec2(1.0f, 1.0f)), 0.0f, 0.5f, 0xFFFFFFFFu)
                              .IsOk());
            }
            R2D_CHECK(r2d.RenderFrame(gfx, b2d, rhi::ColorF{0.0f, 0.0f, 0.0f, 1.0f}).IsOk());
            devLim.CompleteAllSubmissions();

            // 65 distinct sampled textures (white + 64 extra) -> MUST fail with OutOfCapacity and 0 submissions!
            gfx.BeginFrame();
            r2d.ConfigureGraphics(gfx);
            for (uint32_t ti = 0u; ti < 64u; ++ti) {
                R2D_CHECK(gfx.DrawImage(extraTex[ti], Rect2(Vec2(static_cast<float>(ti), 0.0f), Vec2(4.0f, 4.0f)),
                                        Rect2(Vec2(0.0f, 0.0f), Vec2(1.0f, 1.0f)), 0.0f, 0.5f, 0xFFFFFFFFu)
                              .IsOk());
            }
            const uint64_t subsPre65 = devLim.Stats().submissionsSucceeded;
            const uint64_t uploadPre65 = devLim.Stats().uploadBytes;
            RenderFrameStats stats65{};
            const Result<void> res65 = r2d.RenderFrame(gfx, b2d, rhi::ColorF{0.0f, 0.0f, 0.0f, 1.0f}, &stats65);
            R2D_CHECK(res65.Code() == ErrorCode::OutOfCapacity);
            R2D_CHECK(devLim.Stats().submissionsSucceeded == subsPre65);
            R2D_CHECK(devLim.Stats().uploadBytes == uploadPre65);
            R2D_CHECK(stats65.uploadBytes == 0u);
            R2D_CHECK(!r2d.LastRenderGraphTelemetry().lastPresented);

            // §2.3 Path C: Actual dimension resize invalidates any pending old-size readback request.
            r2d.RequestReadback();
            R2D_CHECK(r2d.HasPendingReadback());
            R2D_CHECK(r2d.Resize(96u, 96u).IsOk());
            R2D_CHECK(!r2d.HasPendingReadback());
            R2D_CHECK(r2d.Resize(128u, 128u).IsOk());

            // §2.3 Path A: Direct target overrideColorView renders without offscreen intermediate.
            rhi::TextureDesc directTd{};
            directTd.dimension = rhi::TextureDimension::Dim2D;
            directTd.format = rhi::Format::RGBA8Unorm;
            directTd.extent = rhi::Extent3D{128u, 128u, 1u};
            directTd.mipLevels = 1u;
            directTd.usage = rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::CopySrc;
            Result<rhi::TextureHandle> directTexRes = devLim.CreateTexture(directTd);
            R2D_CHECK(directTexRes.IsOk());
            rhi::TextureViewHandle directView{};
            if (directTexRes.IsOk()) {
                Result<rhi::TextureViewHandle> tvRes = devLim.CreateTextureView(directTexRes.Value(), {});
                R2D_CHECK(tvRes.IsOk());
                if (tvRes.IsOk()) {
                    directView = tvRes.Value();
                    gfx.BeginFrame();
                    r2d.ConfigureGraphics(gfx);
                    R2D_CHECK(gfx.DrawRect(Rect2(Vec2(4.0f, 4.0f), Vec2(16.0f, 16.0f)), 0xFF00FF00u).IsOk());
                    R2D_CHECK(r2d.RenderFrame(gfx, b2d, rhi::ColorF{0.0f, 0.0f, 0.0f, 1.0f}, nullptr, directView).IsOk());
                    devLim.CompleteAllSubmissions();
                    R2D_CHECK(r2d.LastFrameUsedDirectTarget());
                    R2D_CHECK(devLim.DestroyTextureView(directView).IsOk());
                }
                R2D_CHECK(devLim.DestroyTexture(directTexRes.Value()).IsOk());
            }

            r2d.ReleaseExternalTextureViews();
            for (uint32_t ti = 0u; ti < 64u; ++ti) {
                if (extraTex[ti].IsValid()) {
                    R2D_CHECK(devLim.DestroyTexture(extraTex[ti]).IsOk());
                }
            }
            r2d.Shutdown();
            R2D_CHECK(devLim.LiveBufferCount() == 0u && devLim.LiveTextureCount() == 0u &&
                      devLim.LiveRenderPipelineCount() == 0u);
        }

        printf("  c22_04_rgraph planHits=%llu bgHits=%llu busyRej=%llu prefixTok=%llu\n",
               static_cast<unsigned long long>(telSteady.planCacheHits),
               static_cast<unsigned long long>(telSteady.bindGroupCacheHits),
               static_cast<unsigned long long>(app.LastRenderGraphTelemetry().busyFrameRejections),
               static_cast<unsigned long long>(telPartial.lastValidPrefixToken.value));

        app.Shutdown();
    }
    R2D_CHECK(heap.ActiveCount() == 0u && heap.ActiveBytes() == 0u && heap.InvalidDeallocationCount() == 0u);
}

// ============================================================================
// Test 22: C22-04 C12 AssetManager + Hydration + CookedBundle, Stale Upload & Reader+Fence Retirement
// ============================================================================
void TestC2204AssetLeasesCookedBundleAndFenceRetirement() {
    printf("[Test 22] C22-04 C12 CookedBundle/DirectPNG unified leases, stale upload & reader+fence retirement...\n");
    HeapAllocator heap;
    AllocatorContext alloc = heap.Context();
    {
        auto devRes = MakeNullDevice(alloc);
        R2D_CHECK(devRes.IsOk());
        NullDevice& dev = *devRes.Value();

        Runtime2DApp app;
        ProjectConfig cfg{};
        cfg.allocator = alloc;
        cfg.device = &dev;
        cfg.gameId = StringView("c22_04_asset");
        cfg.buildId = StringView("c22-04-build-03");
        cfg.sessionId = UINT64_C(0x2204000000000003);
        cfg.requireExplicitSessionIdentity = true;
        test::UseArena(cfg);
        cfg.enableUi = false;
        R2D_CHECK(app.Initialize(cfg).IsOk());

        const AssetTextureStateInfo initAsset = app.AssetTextureState();
        R2D_CHECK(initAsset.sourceKind == SpriteAssetSourceKind::Procedural);
        R2D_CHECK(initAsset.publishedVersion == 1u && initAsset.leaseSequence >= 1u);

        auto makeNrg1 = [&](uint16_t w, uint16_t h, uint8_t r, uint8_t g, uint8_t b, uint8_t a) -> Array<uint8_t> {
            Array<uint8_t> buf(alloc);
            const size_t total = 8u + static_cast<size_t>(w) * static_cast<size_t>(h) * 4u;
            (void)buf.Reserve(total);
            (void)buf.TryPushBack('N');
            (void)buf.TryPushBack('R');
            (void)buf.TryPushBack('G');
            (void)buf.TryPushBack('1');
            (void)buf.TryPushBack(static_cast<uint8_t>(w & 0xFFu));
            (void)buf.TryPushBack(static_cast<uint8_t>(w >> 8u));
            (void)buf.TryPushBack(static_cast<uint8_t>(h & 0xFFu));
            (void)buf.TryPushBack(static_cast<uint8_t>(h >> 8u));
            for (uint32_t i = 0u; i < static_cast<uint32_t>(w) * static_cast<uint32_t>(h); ++i) {
                (void)buf.TryPushBack(r);
                (void)buf.TryPushBack(g);
                (void)buf.TryPushBack(b);
                (void)buf.TryPushBack(a);
            }
            return buf;
        };

        // Build 2-entry canonical CookedBundle (dep texture + root texture depending on dep).
        Array<uint8_t> depBlob = makeNrg1(4u, 4u, 10u, 20u, 30u, 255u);
        Array<uint8_t> rootBlob = makeNrg1(16u, 16u, 200u, 100u, 50u, 255u);
        char depSha[65]{};
        char rootSha[65]{};
        shader::FormatDigestHex(shader::ComputeSha256(depBlob.AsSpan()), depSha);
        shader::FormatDigestHex(shader::ComputeSha256(rootBlob.AsSpan()), rootSha);

        constexpr uint64_t kDepGuid = UINT64_C(0x0000000000000010);
        constexpr uint64_t kRootGuid = UINT64_C(0x0000000000000020);
        char manifestBuf[2048]{};
        snprintf(manifestBuf, sizeof(manifestBuf),
                 "{\"assets\":["
                 "{\"dependencies\":[],\"format\":\"RGBA8\",\"guid\":\"0000000000000010\","
                 "\"key\":\"%s\",\"sha256\":\"%s\",\"size\":%u,\"type\":\"Texture\"},"
                 "{\"dependencies\":[\"0000000000000010\"],\"format\":\"RGBA8\",\"guid\":\"0000000000000020\","
                 "\"key\":\"%s\",\"sha256\":\"%s\",\"size\":%u,\"type\":\"Texture\"}"
                 "],\"profile\":\"web_webgl2\",\"schema\":1,"
                 "\"tree\":\"0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef\"}",
                 depSha, depSha, static_cast<unsigned>(depBlob.Size()), rootSha, rootSha,
                 static_cast<unsigned>(rootBlob.Size()));

        const CookedArtifactBlob validBlobs[2] = {
            {kDepGuid, depBlob.AsSpan()},
            {kRootGuid, rootBlob.AsSpan()},
        };

        // Positive: Load valid cooked bundle -> shares AssetManager/Hydration version & lease!
        R2D_CHECK(app.LoadCookedSpriteBundle(StringView(manifestBuf), kRootGuid,
                                             Span<const CookedArtifactBlob>(validBlobs, 2u))
                      .IsOk());
        const AssetTextureStateInfo cookedState = app.AssetTextureState();
        R2D_CHECK(cookedState.sourceKind == SpriteAssetSourceKind::CookedBundle);
        R2D_CHECK(cookedState.publishedVersion == 2u);
        R2D_CHECK(cookedState.cookedClosureVerifiedCount == 2u);
        R2D_CHECK(app.Snapshot().spriteTextureWidth == 16u && app.Snapshot().spriteTextureHeight == 16u);

        // Counterexample A1: Missing dependency blob -> MUST reject (never silently fall back to bare PNG!).
        const CookedArtifactBlob missingDepBlobs[1] = {{kRootGuid, rootBlob.AsSpan()}};
        R2D_CHECK(app.LoadCookedSpriteBundle(StringView(manifestBuf), kRootGuid,
                                             Span<const CookedArtifactBlob>(missingDepBlobs, 1u))
                      .Code() == ErrorCode::MissingDependency);
        R2D_CHECK(app.AssetTextureState().publishedVersion == 2u);
        R2D_CHECK(app.AssetTextureState().rejectedCookedBundles == 1u);

        // Counterexample A2: Corrupt SHA-256 payload -> MUST reject, preserving previous cooked texture!
        Array<uint8_t> corruptRoot = makeNrg1(16u, 16u, 201u, 100u, 50u, 255u);
        const CookedArtifactBlob corruptBlobs[2] = {
            {kDepGuid, depBlob.AsSpan()},
            {kRootGuid, corruptRoot.AsSpan()},
        };
        R2D_CHECK(app.LoadCookedSpriteBundle(StringView(manifestBuf), kRootGuid,
                                             Span<const CookedArtifactBlob>(corruptBlobs, 2u))
                      .IsErr());
        R2D_CHECK(app.AssetTextureState().publishedVersion == 2u);
        R2D_CHECK(app.AssetTextureState().rejectedCookedBundles == 2u);
        R2D_CHECK(app.Snapshot().spriteTextureWidth == 16u);

        // Positive: Direct PNG load advances the EXACT SAME monotonic version & lease sequence!
        R2D_CHECK(app.LoadExternalSpriteTextureFromPngBytes(
                         Span<const uint8_t>(kZlibPaethPng8x8, sizeof(kZlibPaethPng8x8)))
                      .IsOk());
        const AssetTextureStateInfo directState = app.AssetTextureState();
        R2D_CHECK(directState.sourceKind == SpriteAssetSourceKind::DirectPng);
        R2D_CHECK(directState.publishedVersion == 3u && directState.leaseSequence > cookedState.leaseSequence);
        R2D_CHECK(app.Snapshot().spriteTextureWidth == 8u && app.Snapshot().spriteTextureHeight == 8u);

        // Counterexample B: Stale/old-generation staged upload MUST NEVER overwrite a newer published texture!
        uint8_t stalePx[4u * 4u * 4u]{};
        memset(stalePx, 42, sizeof(stalePx));
        Result<StagedSpriteUploadTicket> stagedOld =
            app.StageExternalSpriteUploadRGBA8(4u, 4u, Span<const uint8_t>(stalePx, sizeof(stalePx)));
        R2D_CHECK(stagedOld.IsOk() && stagedOld.Value().IsValid());

        uint8_t newerPx[12u * 12u * 4u]{};
        memset(newerPx, 200, sizeof(newerPx));
        R2D_CHECK(app.LoadExternalSpriteTextureRGBA8(12u, 12u, Span<const uint8_t>(newerPx, sizeof(newerPx))).IsOk());
        const uint64_t newerVer = app.AssetTextureState().publishedVersion;
        R2D_CHECK(app.Snapshot().spriteTextureWidth == 12u && app.Snapshot().spriteTextureHeight == 12u);

        dev.CompleteAllSubmissions();
        R2D_CHECK(app.FinishStagedSpriteUpload(stagedOld.Value()).Code() == ErrorCode::StaleLease);
        R2D_CHECK(app.AssetTextureState().rejectedStaleUploads >= 1u);
        R2D_CHECK(app.AssetTextureState().publishedVersion == newerVer);
        R2D_CHECK(app.Snapshot().spriteTextureWidth == 12u && app.Snapshot().spriteTextureHeight == 12u);

        // Counterexample C1: Active reader lease prevents premature reclamation of replaced texture.
        app.AcquireSpriteReaderLease();
        const uint64_t reclaimedBefore = app.AssetTextureState().reclaimedRetiredTextures;
        uint8_t nextPx[6u * 6u * 4u]{};
        memset(nextPx, 99, sizeof(nextPx));
        R2D_CHECK(app.LoadExternalSpriteTextureRGBA8(6u, 6u, Span<const uint8_t>(nextPx, sizeof(nextPx))).IsOk());
        R2D_CHECK(app.AssetTextureState().activeReaderCount == 1u);
        R2D_CHECK(app.AssetTextureState().pendingRetiredTextures >= 1u);
        R2D_CHECK(app.AssetTextureState().reclaimedRetiredTextures == reclaimedBefore);

        app.ReleaseSpriteReaderLease();
        R2D_CHECK(app.AssetTextureState().activeReaderCount == 0u);
        R2D_CHECK(app.AssetTextureState().pendingRetiredTextures == 0u);
        R2D_CHECK(app.AssetTextureState().reclaimedRetiredTextures > reclaimedBefore);

        // Counterexample C2: Pending GPU fence prevents premature reclamation even with 0 CPU readers!
        uint8_t fencedPx[10u * 10u * 4u]{};
        memset(fencedPx, 177, sizeof(fencedPx));
        Result<StagedSpriteUploadTicket> stagedFenced =
            app.StageExternalSpriteUploadRGBA8(10u, 10u, Span<const uint8_t>(fencedPx, sizeof(fencedPx)));
        R2D_CHECK(stagedFenced.IsOk());
        dev.CompleteSubmissionsUpTo(stagedFenced.Value().gpuToken.value);
        R2D_CHECK(app.RenderFrame().IsOk());
        const rhi::SubmissionToken pendingReaderFrameTok = dev.LastSubmittedToken();
        R2D_CHECK(pendingReaderFrameTok.value > stagedFenced.Value().gpuToken.value);
        const uint64_t reclaimedPreFence = app.AssetTextureState().reclaimedRetiredTextures;
        R2D_CHECK(app.FinishStagedSpriteUpload(stagedFenced.Value()).IsOk());
        R2D_CHECK(app.AssetTextureState().pendingRetiredTextures >= 1u);
        R2D_CHECK(app.AssetTextureState().reclaimedRetiredTextures == reclaimedPreFence);
        dev.CompleteSubmissionsUpTo(pendingReaderFrameTok.value);
        app.ReclaimRetiredTextures();
        R2D_CHECK(app.AssetTextureState().pendingRetiredTextures == 0u);
        R2D_CHECK(app.AssetTextureState().reclaimedRetiredTextures > reclaimedPreFence);

        // CPU publication succeeds for B before the real RHI submit is rejected.
        const int failuresBefore = gFailures;
        Array<uint8_t> pngA(alloc), pngB(alloc), pngC(alloc);
        R2D_CHECK(BuildValidPngRGBA8(alloc, 8u, 8u, 255u, 0u, 0u, 255u, pngA));
        R2D_CHECK(BuildValidPngRGBA8(alloc, 8u, 8u, 0u, 255u, 0u, 255u, pngB));
        R2D_CHECK(BuildValidPngRGBA8(alloc, 8u, 8u, 0u, 0u, 255u, 255u, pngC));
        R2D_CHECK(app.LoadExternalSpriteTextureFromPngBytes(pngA.AsSpan()).IsOk());
        R2D_CHECK(app.RenderFrame().IsOk());
        dev.CompleteAllSubmissions();
        app.ReclaimRetiredTextures();
        const auto a = app.AssetTextureState();
        dev.SimulateNextSubmitFailure();
        R2D_CHECK(app.LoadExternalSpriteTextureFromPngBytes(pngB.AsSpan()).IsErr());
        const auto b = app.AssetTextureState();
        R2D_CHECK(b.publishedVersion == a.publishedVersion && b.leaseSequence == a.leaseSequence);
        R2D_CHECK(b.pendingRetiredTextures == 0u && b.reclaimedRetiredTextures == a.reclaimedRetiredTextures);
        // A failed submission may leave a newer CPU slot than the visible lease.
        // Trim only once at a safe frame boundary, never while a reader is active.
        app.RequestAssetTrim(0u);
        R2D_CHECK(app.AssetTrimStatus().passes == 0u && app.AssetTrimStatus().pendingBytes == 0u &&
                  !app.AssetTrimStatus().renderMeasurementValid);
        app.AcquireSpriteReaderLease();
        app.RequestAssetTrim(8192u);
        app.RequestAssetTrim(32u);
        R2D_CHECK(app.RenderFrame().IsOk());
        dev.CompleteAllSubmissions();
        R2D_CHECK(app.AssetTrimStatus().pendingBytes == 8192u && app.AssetTrimStatus().passes == 0u);
        app.ReleaseSpriteReaderLease();
        R2D_CHECK(app.RenderFrame().IsOk());
        dev.CompleteAllSubmissions();
        const auto trim = app.AssetTrimStatus();
        R2D_CHECK(trim.renderMeasurementValid && trim.passes == 1u && trim.requestedBytes == 8192u && trim.pendingBytes == 0u);
        R2D_CHECK(trim.scannedSlots == 1u && trim.evictedPayloadBytes == 0u && trim.retiredLeaseBytes == 264u);
        R2D_CHECK(trim.droppedUploadScratchBytes >= 264u && trim.releasedRenderBytes == trim.droppedUploadScratchBytes);
        R2D_CHECK(trim.shortfallBytes == 8192u - trim.releasedRenderBytes);
        R2D_CHECK(app.AssetTextureState().publishedVersion == a.publishedVersion);
        R2D_CHECK(app.RenderFrame().IsOk());
        dev.CompleteAllSubmissions();
        R2D_CHECK(app.AssetTrimStatus().passes == 1u);
        app.RequestAssetTrim(16u);
        R2D_CHECK(app.RenderFrame().IsOk());
        dev.CompleteAllSubmissions();
        const auto repeatedTrim = app.AssetTrimStatus();
        R2D_CHECK(repeatedTrim.renderMeasurementValid && repeatedTrim.passes == 2u && repeatedTrim.releasedRenderBytes == 0u &&
                  repeatedTrim.droppedUploadScratchBytes == 0u && repeatedTrim.shortfallBytes == 16u);
        R2D_CHECK(app.LoadExternalSpriteTextureFromPngBytes(pngC.AsSpan()).IsOk());
        R2D_CHECK(app.RenderFrame().IsOk());
        dev.CompleteAllSubmissions();
        app.ReclaimRetiredTextures();
        const auto c = app.AssetTextureState();
        R2D_CHECK(c.publishedVersion == a.publishedVersion + 2u && c.leaseSequence == a.leaseSequence + 2u);
        R2D_CHECK(c.pendingRetiredTextures == 0u && c.reclaimedRetiredTextures == a.reclaimedRetiredTextures + 1u);
        if (gFailures == failuresBefore) {
            printf("  PASS sprite_submit_retry versionA=%llu versionC=%llu retired=1 pending=0\n",
                   static_cast<unsigned long long>(a.publishedVersion),
                   static_cast<unsigned long long>(c.publishedVersion));
        }

        printf("  c22_04_asset ver=%llu staleRej=%llu cookedRej=%llu reclaimed=%llu\n",
               static_cast<unsigned long long>(app.AssetTextureState().publishedVersion),
               static_cast<unsigned long long>(app.AssetTextureState().rejectedStaleUploads),
               static_cast<unsigned long long>(app.AssetTextureState().rejectedCookedBundles),
               static_cast<unsigned long long>(app.AssetTextureState().reclaimedRetiredTextures));

        // Recover the displayed 8x8 texture even after a different-sized request failed.
        dev.SimulateNextSubmitFailure();
        R2D_CHECK(app.LoadExternalSpriteTextureRGBA8(12u, 12u, Span<const uint8_t>(newerPx, sizeof(newerPx))).IsErr());
        app.RequestAssetTrim(UINT64_MAX);
        R2D_CHECK(app.RenderFrame().IsOk());
        dev.CompleteAllSubmissions();
        R2D_CHECK(app.AssetTrimStatus().releasedRenderBytes > 0u);
        app.OnDeviceLost();
        auto replacement = MakeNullDevice(alloc);
        R2D_CHECK(replacement.IsOk());
        R2D_CHECK(app.RebindDevice(replacement.Value().Get()).IsOk());
        R2D_CHECK(app.Snapshot().spriteTextureWidth == 8u && app.Snapshot().spriteTextureHeight == 8u &&
                  app.AssetTextureState().sourceKind == SpriteAssetSourceKind::DirectPng);
        R2D_CHECK(app.RenderFrame().IsOk());
        replacement.Value()->CompleteAllSubmissions();
        printf("  c12_trim no_pressure_passes=0 target=%llu released=%llu shortfall=%llu retry_released=%llu\n",
               static_cast<unsigned long long>(trim.requestedBytes),
               static_cast<unsigned long long>(trim.releasedRenderBytes),
               static_cast<unsigned long long>(trim.shortfallBytes),
               static_cast<unsigned long long>(repeatedTrim.releasedRenderBytes));
        app.Shutdown();
    }
    R2D_CHECK(heap.ActiveCount() == 0u && heap.ActiveBytes() == 0u && heap.InvalidDeallocationCount() == 0u);
}

// ============================================================================
// Test 23: C22-04 C08 Built-in 4 Pipelines Independent Accounting & Project Warmup Manifest
// ============================================================================
void TestC2204Builtin4PipelinesAndProjectWarmupManifest() {
    printf("[Test 23] C22-04 C08 built-in 4 pipelines, WarmupPipelineIndex & stale/missing variant rejection...\n");
    HeapAllocator heap;
    AllocatorContext alloc = heap.Context();
    {
        auto devRes = MakeNullDevice(alloc);
        R2D_CHECK(devRes.IsOk());
        NullDevice& dev = *devRes.Value();

        // Synthetic identity belongs to this NullDevice fixture only.
        dev.SetShaderCacheIdentityForTest({20054u, 8708u, StringView("1.0.0")});
        Runtime2DApp app;
        ProjectConfig cfg{};
        cfg.allocator = alloc;
        cfg.device = &dev;
        cfg.gameId = StringView("c22_04_shader");
        cfg.buildId = StringView("c22-04-build-shader");
        cfg.sessionId = UINT64_C(0x2204000000000004);
        cfg.requireExplicitSessionIdentity = true;
        test::UseArena(cfg);
        cfg.enableUi = true;
        R2D_CHECK(app.Initialize(cfg).IsOk());

        // Built-in 4 pipelines accounted independently even before any project manifest.
        const ShaderWarmupStats initWarm = app.LastShaderWarmupStats();
        R2D_CHECK(initWarm.builtinPipelinesRequired == 4u && initWarm.builtinPipelinesCreated == 4u);
        R2D_CHECK(initWarm.pipelineIndexEntries == 4u && !initWarm.projectManifestLoaded);

        R2D_CHECK(app.RenderFrame().IsOk());
        dev.CompleteSubmissionsUpTo(dev.LastSubmittedToken().value);
        const ShaderWarmupStats afterFrame = app.LastShaderWarmupStats();
        R2D_CHECK(afterFrame.pipelineIndexHits > 0u && afterFrame.pipelineIndexMisses == 0u);
        R2D_CHECK(afterFrame.builtinFrameHits[0] > 0u);
#if defined(NOVA_RUNTIME2D_HAS_UI) && NOVA_RUNTIME2D_HAS_UI
        R2D_CHECK(afterFrame.builtinFrameHits[1] > 0u || afterFrame.builtinFrameHits[3] > 0u);
#else
        R2D_CHECK(afterFrame.builtinFrameHits[1] == 0u && afterFrame.builtinFrameHits[3] == 0u);
#endif

        // Empty project manifest must NOT deduct built-in 4 pipeline accounting.
#if defined(__EMSCRIPTEN__)
#define R2D_TEST_SHADER_BACKEND "WebGL2"
#else
#define R2D_TEST_SHADER_BACKEND "Vulkan"
#endif
        static constexpr const char* kEmptyManifest =
            R"JSON({
              "schemaVersion": 1,
              "target": "web",
              "backendType": ")JSON" R2D_TEST_SHADER_BACKEND R"JSON(",
              "diskCacheHeader": {
                "gpuVendorId": 20054,
                "deviceId": 8708,
                "driverVersion": "1.0.0",
                "backendType": ")JSON" R2D_TEST_SHADER_BACKEND R"JSON(",
                "engineCacheVersion": 1,
                "buildId": "c22-04-build-shader"
              },
              "tiers": { "bootstrap": [], "scene": [], "optional": [] }
            })JSON";
        R2D_CHECK(app.LoadShaderWarmupManifest(StringView(kEmptyManifest)).IsOk());
        R2D_CHECK(app.LastShaderWarmupStats().builtinPipelinesRequired == 4u &&
                  app.LastShaderWarmupStats().builtinPipelinesCreated == 4u);

        // Counterexample A: Missing required project variant MUST be rejected!
        const StringView reqMissing[1] = {StringView("proj/missing_fx")};
        R2D_CHECK(app.LoadShaderWarmupManifest(StringView(kEmptyManifest), Span<const StringView>(reqMissing, 1u))
                      .Code() == ErrorCode::NotFound);
        R2D_CHECK(app.LastShaderWarmupStats().missingRequiredRejections == 1u);

        // Counterexample B: Stale diskCacheHeader (buildId / engineCacheVersion mismatch) MUST be rejected!
        static constexpr const char* kStaleManifest =
            R"JSON({
              "schemaVersion": 1,
              "target": "web",
              "backendType": ")JSON" R2D_TEST_SHADER_BACKEND R"JSON(",
              "diskCacheHeader": {
                "gpuVendorId": 20054,
                "deviceId": 8708,
                "driverVersion": "1.0.0",
                "backendType": ")JSON" R2D_TEST_SHADER_BACKEND R"JSON(",
                "engineCacheVersion": 99,
                "buildId": "old-stale-build"
              },
              "tiers": {
                "bootstrap": [
                  {
                    "variantKey": "proj/fx_glow",
                    "backend": ")JSON" R2D_TEST_SHADER_BACKEND R"JSON(",
                    "binaryHash": "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"
                  }
                ],
                "scene": [],
                "optional": []
              }
            })JSON";
        R2D_CHECK(app.LoadShaderWarmupManifest(StringView(kStaleManifest)).Code() == ErrorCode::VersionMismatch);
        R2D_CHECK(app.LastShaderWarmupStats().staleCacheRejections == 1u);

        // Positive: Matching manifest with required bootstrap variant succeeds and indexes into WarmupPipelineIndex!
        static constexpr const char* kValidManifest =
            R"JSON({
              "schemaVersion": 1,
              "target": "web",
              "backendType": ")JSON" R2D_TEST_SHADER_BACKEND R"JSON(",
              "diskCacheHeader": {
                "gpuVendorId": 20054,
                "deviceId": 8708,
                "driverVersion": "1.0.0",
                "backendType": ")JSON" R2D_TEST_SHADER_BACKEND R"JSON(",
                "engineCacheVersion": 1,
                "buildId": "c22-04-build-shader"
              },
              "tiers": {
                "bootstrap": [
                  {
                    "variantKey": "proj/fx_glow",
                    "backend": ")JSON" R2D_TEST_SHADER_BACKEND R"JSON(",
                    "binaryHash": "bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb"
                  }
                ],
                "scene": [],
                "optional": []
              }
            })JSON";
#undef R2D_TEST_SHADER_BACKEND
        const StringView reqPresent[1] = {StringView("proj/fx_glow")};
        R2D_CHECK(app.LoadShaderWarmupManifest(StringView(kValidManifest), Span<const StringView>(reqPresent, 1u))
                      .IsOk());
        const ShaderWarmupStats validWarm = app.LastShaderWarmupStats();
        R2D_CHECK(validWarm.projectManifestLoaded && validWarm.diskCacheCompatible);
        R2D_CHECK(validWarm.builtinPipelinesCreated == 4u && validWarm.projectEntriesTotal == 1u);
        R2D_CHECK(validWarm.pipelineIndexEntries == 5u);

        printf("  c22_04_shader builtins=%u/%u idxEntries=%u hits=%llu staleRej=%llu missRej=%llu\n",
               validWarm.builtinPipelinesCreated, validWarm.builtinPipelinesRequired, validWarm.pipelineIndexEntries,
               static_cast<unsigned long long>(validWarm.pipelineIndexHits),
               static_cast<unsigned long long>(validWarm.staleCacheRejections),
               static_cast<unsigned long long>(validWarm.missingRequiredRejections));

        app.Shutdown();
    }
    R2D_CHECK(heap.ActiveCount() == 0u && heap.ActiveBytes() == 0u && heap.InvalidDeallocationCount() == 0u);
}

// ============================================================================
// Test 24: C22-04 C18 LoadEffectFromJson + VfxOutputResourceSet + Viewport Culling + Rebuild Fail Recovery
// ============================================================================
void TestC2204VfxEffectJsonViewportCullingAndDeviceRebuildFailure() {
    printf("[Test 24] C22-04 C18 LoadEffectFromJson, viewport culling & device-lost rebuild-failure recovery...\n");
    static constexpr const char* kMultiEmitterEffectJson = R"JSON({
      "schema": 1,
      "name": "c22_04_dual_fx",
      "assetGuid": 220401,
      "emitters": [
        {
          "name": "spark_quad",
          "emitterId": 301,
          "maxParticles": 64,
          "seed": 111111,
          "streamId": 1,
          "spawnRate": 60.0,
          "lifetimeMin": 0.6,
          "lifetimeMax": 0.9,
          "velocityMin": [-10.0, -15.0, 0.0],
          "velocityMax": [10.0, -5.0, 0.0],
          "initialSizeMin": [6.0, 6.0],
          "initialSizeMax": [10.0, 10.0],
          "initialColor": "#FFE066FF",
          "outputs": [
            { "type": "canvas_quad", "canvasTarget": "world", "textureKey": "particle", "blendMode": "alpha" }
          ]
        },
        {
          "name": "glow_ring",
          "emitterId": 302,
          "maxParticles": 32,
          "seed": 222222,
          "streamId": 2,
          "spawnRate": 30.0,
          "lifetimeMin": 0.5,
          "lifetimeMax": 0.8,
          "velocityMin": [-6.0, -10.0, 0.0],
          "velocityMax": [6.0, -2.0, 0.0],
          "initialSizeMin": [8.0, 8.0],
          "initialSizeMax": [12.0, 12.0],
          "initialColor": "#66E0FFFF",
          "outputs": [
            { "type": "canvas_quad", "canvasTarget": "world", "textureKey": "particle", "blendMode": "alpha" }
          ]
        }
      ]
    })JSON";

    HeapAllocator heap;
    AllocatorContext alloc = heap.Context();
    {
        auto dev1Res = MakeNullDevice(alloc);
        R2D_CHECK(dev1Res.IsOk());
        Unique<NullDevice> dev1 = std::move(dev1Res.Value());

        Runtime2DApp app;
        ProjectConfig cfg{};
        cfg.allocator = alloc;
        cfg.device = dev1.Get();
        cfg.gameId = StringView("c22_04_vfx");
        cfg.buildId = StringView("c22-04-build-vfx");
        cfg.sessionId = UINT64_C(0x2204000000000005);
        cfg.requireExplicitSessionIdentity = true;
        test::UseArena(cfg);
        cfg.enableUi = true;
        R2D_CHECK(app.Initialize(cfg).IsOk());

        // 1. Load C18 multi-emitter effect via LoadEffectFromJson + VfxOutputResourceSet.
        R2D_CHECK(app.LoadVfxEffectJson(StringView(kMultiEmitterEffectJson), 0u).IsOk());
        const uint64_t fxHash = app.ActiveVfxEmitterHash();
        R2D_CHECK(fxHash != 0u && app.ActiveVfxEmitterName() == StringView("c22_04_dual_fx"));
        R2D_CHECK(app.LastVfxRenderStats().isMultiEmitterEffect && app.LastVfxRenderStats().emitterCount == 2u);
        R2D_CHECK(app.LastVfxRenderStats().bindingCount == 2u &&
                  app.LastVfxRenderStats().outputState == VfxOutputState::Ready);

        // Bad JSON counterexample preserves active multi-emitter effect untouched.
        R2D_CHECK(app.LoadVfxEffectJson(StringView("{invalid_json"), 0u).IsErr());
        R2D_CHECK(app.ActiveVfxEmitterHash() == fxHash && app.ActiveVfxEmitterName() == StringView("c22_04_dual_fx"));

        // 2. Step VFX in-view -> verify non-culled extraction & particle traversal.
        R2D_CHECK(app.StepFixedTicks(5u).IsOk());
        dev1->CompleteAllSubmissions();
        R2D_CHECK(app.RenderFrame().IsOk());
        dev1->CompleteAllSubmissions();
        const VfxRenderStats inViewStats = app.LastVfxRenderStats();
        R2D_CHECK(inViewStats.outputsEvaluated >= 2u && inViewStats.outputsCulled == 0u &&
                  inViewStats.particlesTraversed > 0u && inViewStats.totalUploadBytes > 0u);

        // Neither a new multi-emitter nor a replacement world may discard the live
        // output set when the final pipeline resolution fails.
        const auto liveKey = app.ActiveWorldKey();
        const auto liveHash = app.ComputeWorldStateHash();
        const auto liveSnapshot = app.Snapshot();
        // Both emitters have one in-view quad output. Count each live particle once.
        R2D_CHECK(liveSnapshot.vfxAliveParticles == inViewStats.particlesTraversed);
        for (uint32_t pass = 0u; pass < 2u; ++pass) {
            app.SetVfxRebuildFaultForTest(true);
            const auto failed = pass == 0u ? app.LoadVfxEffectJson(StringView(kMultiEmitterEffectJson), 0u)
                                           : app.Restart();
            R2D_CHECK(failed.Code() == ErrorCode::InternalError && !app.IsWorldQuarantined());
            R2D_CHECK(app.ActiveWorldKey() == liveKey && app.ComputeWorldStateHash() == liveHash);
            R2D_CHECK(app.ActiveVfxEmitterHash() == fxHash);
            R2D_CHECK(app.LastVfxRenderStats().activeDeviceGeneration == inViewStats.activeDeviceGeneration);
            R2D_CHECK(app.LastVfxRenderStats().bindingCount == 2u && app.LastVfxRenderStats().isMultiEmitterEffect);
            R2D_CHECK(app.Snapshot().vfxAliveParticles == liveSnapshot.vfxAliveParticles);
            R2D_CHECK(app.Snapshot().vfxStepCount == liveSnapshot.vfxStepCount);
            R2D_CHECK(app.RenderFrame().IsOk());
            dev1->CompleteAllSubmissions();
            R2D_CHECK(app.LastVfxRenderStats().particlesTraversed == inViewStats.particlesTraversed);
        }

        // 3. Viewport coarse culling proof: offscreen multi-emitter effect is culled with 0 particle traversal!
        {
            auto devCullRes = MakeNullDevice(alloc);
            R2D_CHECK(devCullRes.IsOk());
            NullDevice& devCull = *devCullRes.Value();

            struct StaticSim final : IGameSimulation {
                Result<void> OnReset(WorldSnapshotData& st, uint32_t lvl, StringView sc) noexcept override {
                    st.levelId = lvl;
                    st.actorCount = 1u;
                    st.actors[0].active = true;
                    st.actors[0].uuidHigh = 1u;
                    st.actors[0].uuidLow = 1u;
                    st.actors[0].x = 50000.0f;
                    st.actors[0].y = 50000.0f;
                    st.actors[0].width = 16.0f;
                    st.actors[0].height = 16.0f;
                    st.cameraX = 320.0f;
                    st.cameraY = 192.0f;
                    st.cameraZoom = 1.0f;
                    (void)sc;
                    return Result<void>::Success();
                }
                Result<void> OnFixedTick(WorldSnapshotData& st, const SimulationInput&,
                                         const ScriptTickOutput*) noexcept override {
                    st.actors[0].x = 50000.0f;
                    st.actors[0].y = 50000.0f;
                    return Result<void>::Success();
                }
            } staticSim;

            Runtime2DApp cullApp;
            ProjectConfig ccfg{};
            ccfg.allocator = alloc;
            ccfg.device = &devCull;
            ccfg.simulation = &staticSim;
            ccfg.gameId = StringView("c22_04_vfx_cull");
            ccfg.buildId = StringView("c22-04-build-cull");
            ccfg.sessionId = UINT64_C(0x2204000000000006);
            ccfg.requireExplicitSessionIdentity = true;
            ccfg.driverPolicy = DriverSelectionPolicy::ExplicitRequired;
            ccfg.simulationMode = SimulationMode::CustomSimulation;
            ccfg.simulationModeExplicit = true;
            ccfg.enableUi = false;
            R2D_CHECK(cullApp.Initialize(ccfg).IsOk());
            R2D_CHECK(cullApp.LoadVfxEffectJson(StringView(kMultiEmitterEffectJson), 0u).IsOk());
            // A same-world replacement must retire both the startup emitter and its predecessor.
            const uint64_t loaded = cullApp.ActiveVfxEmitterHash();
            R2D_CHECK(loaded != 0u);
            R2D_CHECK(cullApp.LoadVfxEffectJson(StringView(kMultiEmitterEffectJson), 0u).IsOk());
            R2D_CHECK(cullApp.LoadVfxEffectJson(StringView("{broken"), 0u).IsErr());
            R2D_CHECK(cullApp.ActiveVfxEmitterHash() == loaded);
            R2D_CHECK(cullApp.SetActiveVfxPositionForTest(50000.0f, 50000.0f).IsOk());
            R2D_CHECK(cullApp.StepFixedTicks(4u).IsOk());
            devCull.CompleteAllSubmissions();
            R2D_CHECK(cullApp.RenderFrame().IsOk());
            devCull.CompleteAllSubmissions();
            const VfxRenderStats culledStats = cullApp.LastVfxRenderStats();
            printf("  offscreen_vfx evaluated=%u culled=%u traversed=%llu\n",
                   static_cast<unsigned>(culledStats.outputsEvaluated), static_cast<unsigned>(culledStats.outputsCulled),
                   static_cast<unsigned long long>(culledStats.particlesTraversed));
            R2D_CHECK(culledStats.outputsEvaluated == 2u && culledStats.outputsCulled == 2u &&
                      culledStats.particlesTraversed == 0u);
            cullApp.Shutdown();
        }

        // 4. Real device loss (SimulateDeviceLost -> no waiting on dead GPU signals!) + rebuild failure + retry recovery.
        R2D_CHECK(app.StepFixedTicks(3u).IsOk());
        dev1->CompleteAllSubmissions();
        const RuntimeSnapshot preLossSnap = app.Snapshot();
        const uint64_t preLossHash = app.ComputeWorldStateHash();
        const uint64_t preLossCommits = app.CommittedStepCount();
        const uint32_t preLossGen = app.ActiveDeviceGeneration();
        const rhi::TextureHandle oldColorTex = app.ColorTexture();
        const rhi::TextureHandle oldSpriteTex = app.Renderer()->SpriteAtlasTexture();
        const rhi::RenderPipelineHandle oldQuadPipe = app.Renderer()->QuadAlphaPipeline();

        R2D_CHECK(app.RenderFrame().IsOk()); // intentionally leave submission uncompleted on dev1!
        dev1->SimulateDeviceLost();
        app.OnDeviceLost();
        R2D_CHECK(app.IsDeviceLost());
        R2D_CHECK(app.LastVfxRenderStats().outputState == VfxOutputState::DeviceLost);
        R2D_CHECK(app.RenderFrame().Code() == ErrorCode::DeviceLost);
        dev1.Reset();

        auto dev2Res = MakeNullDevice(alloc);
        R2D_CHECK(dev2Res.IsOk());
        Unique<NullDevice> dev2 = std::move(dev2Res.Value());

        // Counterexample: RebindDevice fails at final VFX pipeline rebuild -> stays safe & retryable, 0 duplicate sim!
        app.SetVfxRebuildFaultForTest(true);
        R2D_CHECK(app.RebindDevice(dev2.Get()).IsErr());
        R2D_CHECK(app.IsDeviceLost());
        R2D_CHECK(app.LastVfxRenderStats().outputState == VfxOutputState::DeviceLost);
        R2D_CHECK(app.Snapshot().simTick == preLossSnap.simTick);
        R2D_CHECK(app.Snapshot().vfxStepCount == preLossSnap.vfxStepCount);
        R2D_CHECK(app.CommittedStepCount() == preLossCommits);
        R2D_CHECK(app.ComputeWorldStateHash() == preLossHash);

        // Retry RebindDevice -> succeeds cleanly, advances deviceGeneration, invalidates all old-device handles!
        R2D_CHECK(app.RebindDevice(dev2.Get()).IsOk());
        R2D_CHECK(!app.IsDeviceLost());
        R2D_CHECK(app.LastVfxRenderStats().outputState == VfxOutputState::Ready);
        R2D_CHECK(app.ActiveDeviceGeneration() > preLossGen);
        R2D_CHECK(oldColorTex.DeviceEpoch() != app.ColorTexture().DeviceEpoch());
        R2D_CHECK(oldSpriteTex.DeviceEpoch() != app.Renderer()->SpriteAtlasTexture().DeviceEpoch());
        R2D_CHECK(oldQuadPipe.DeviceEpoch() != app.Renderer()->QuadAlphaPipeline().DeviceEpoch());
        R2D_CHECK(dev2->GetTextureDesc(oldColorTex).IsErr());
        R2D_CHECK(dev2->GetTextureDesc(oldSpriteTex).IsErr());
        R2D_CHECK(dev2->GetRenderPipelineInfo(oldQuadPipe).IsErr());

        const uint64_t presentPreFirst = app.PresentFrameId();
        R2D_CHECK(app.RenderFrame().IsOk());
        dev2->CompleteAllSubmissions();
        R2D_CHECK(app.PresentFrameId() == presentPreFirst + 1u);
        R2D_CHECK(app.Snapshot().simTick == preLossSnap.simTick);
        R2D_CHECK(app.Snapshot().vfxStepCount == preLossSnap.vfxStepCount);
        R2D_CHECK(app.CommittedStepCount() == preLossCommits);
        R2D_CHECK(app.ComputeWorldStateHash() == preLossHash);
        R2D_CHECK(app.LastExtractedSnapshot().deviceGeneration == app.ActiveDeviceGeneration());
        R2D_CHECK(app.LastVfxRenderStats().outputsEvaluated >= 2u);

        printf("  c22_04_vfx emitters=%u inViewTrav=%llu devGen=%u->%u recoveredSimTick=%llu\n",
               app.LastVfxRenderStats().emitterCount, static_cast<unsigned long long>(inViewStats.particlesTraversed),
               preLossGen, app.ActiveDeviceGeneration(), static_cast<unsigned long long>(app.Snapshot().simTick));

        app.Shutdown();
        R2D_CHECK(dev2->LiveBufferCount() == 0u && dev2->LiveTextureCount() == 0u &&
                  dev2->LiveRenderPipelineCount() == 0u);
    }
    R2D_CHECK(heap.ActiveCount() == 0u && heap.ActiveBytes() == 0u && heap.InvalidDeallocationCount() == 0u);
}

// Test 25 / audit §5.5 #2. Deliver the old callback both before and after
// reusing the same window ID, so a new request cannot mask an orphaned one.
void TestWindowPreparingAcrossHudRestart(Runtime2DApp& app) {
#if defined(NOVA_RUNTIME2D_HAS_UI) && NOVA_RUNTIME2D_HAS_UI
    const int failuresBefore = gFailures;
    const StringView overlay("hud_overlay_p002");
    const StringView id("async_restart_modal");
    const StringView rml("<rml><head><title>Async</title></head>"
                         "<body><button id=\"confirm\">OK</button></body></rml>");
    R2D_CHECK(app.UiWindowStackDepth() == 2u && app.TopUiWindowId() == overlay);
    const Result<uint64_t> old = BeginWindowForTest(app, id, rml);
    R2D_CHECK(old.IsOk());
    if (old.IsErr()) {
        return;
    }
    R2D_CHECK(WindowPreparingForTest(app, id));
    R2D_CHECK(!app.HasActiveModalUiWindow() && app.UiWindowStackDepth() == 2u);
    const uint64_t worldBefore = app.ActiveWorldKey();
    const HudBox restart = app.QueryHudLayout().restartBtn;
    R2D_CHECK(!restart.IsEmpty());
    const Result<bool> clicked = app.ClickPointer(restart.CenterX(), restart.CenterY(), 12u, 3000u);
    R2D_CHECK(clicked.IsOk() && clicked.Value());
    R2D_CHECK(app.StepFixedTicks(1u).IsOk());
    R2D_CHECK(app.ActiveWorldKey() != worldBefore);
    R2D_CHECK(!WindowPreparingForTest(app, id));
    const Result<void> late = CompleteWindowForTest(app, old.Value());
    R2D_CHECK(late.IsErr() && late.GetError().code == ErrorCode::StaleLease);
    R2D_CHECK(!app.HasActiveModalUiWindow() && app.UiWindowStackDepth() == 2u);
    R2D_CHECK(app.TopUiWindowId() == overlay);

    const Result<uint64_t> fresh = BeginWindowForTest(app, id, rml);
    R2D_CHECK(fresh.IsOk());
    if (fresh.IsErr()) {
        return;
    }
    R2D_CHECK(fresh.Value() != old.Value());
    const Result<void> duplicate = CompleteWindowForTest(app, old.Value());
    R2D_CHECK(duplicate.IsErr() && duplicate.GetError().code == ErrorCode::StaleLease);
    R2D_CHECK(WindowPreparingForTest(app, id));
    R2D_CHECK(CompleteWindowForTest(app, fresh.Value()).IsOk());
    R2D_CHECK(app.HasActiveModalUiWindow() && app.UiWindowStackDepth() == 3u && app.TopUiWindowId() == id);
    R2D_CHECK(app.PopUiWindow().IsOk());
    R2D_CHECK(!app.HasActiveModalUiWindow() && app.UiWindowStackDepth() == 2u && app.TopUiWindowId() == overlay);
    if (gFailures == failuresBefore) {
        printf("  PASS window_restart: Preparing -> HUD restart -> stale completion rejected twice, same ID reopened\n");
    }
#else
    const uint64_t key = app.ActiveWorldKey();
    R2D_CHECK(BeginWindowForTest(app, "async_restart_modal", "<rml/>").Code() == ErrorCode::InvalidState);
    R2D_CHECK(!WindowPreparingForTest(app, "async_restart_modal"));
    R2D_CHECK(app.Restart().IsOk() && app.ActiveWorldKey() != key);
    R2D_CHECK(CompleteWindowForTest(app, 1u).Code() == ErrorCode::InvalidState);
    R2D_CHECK(app.UiWindowStackDepth() == 0u && app.TopUiWindowId().IsEmpty());
#endif
}


// Test 25 shares its two-actor simulation, script fields and real HUD with this restore case.
template <typename Hooks, typename ScriptHost, typename Simulation>
void TestSnapshotVisibilityRollback(Runtime2DApp& app, NullDevice& device, Hooks& hooks, ScriptHost& script,
                                    Simulation& sim) {
    const int failuresBefore = gFailures;
    WorldSnapshotData candidate = app.ExportWorldSnapshot();
    R2D_CHECK(candidate.actorCount == 2u && candidate.scriptFieldCount == 2u);
    // Distinct camera, actor bounds and script state make premature publication observable.
    candidate.cameraX += 32.0f;
    candidate.actors[0].x = 1200.0f;
    const int64_t savedA = script.fieldA;
    const int64_t savedB = script.fieldB;
    device.CompleteAllSubmissions();
    R2D_CHECK(app.StepFixedTicks(1u).IsOk());
    device.CompleteAllSubmissions();
    R2D_CHECK(app.RenderFrame().IsOk());
    device.CompleteAllSubmissions();
    const uint64_t key = app.ActiveWorldKey();
    const uint64_t hash = app.ComputeWorldStateHash();
    const RuntimeSnapshot before = app.Snapshot();
    const VisibilityPassStats fixed = app.LastFixedStepVisibilityStats();
    const ExtractedFrameSnapshotInfo frame = app.LastExtractedSnapshot();
    R2D_CHECK(script.fieldA == savedA + 1 && frame.visualVisibility.visibleCount == 2u);
    ActiveSceneEntityInfo original[2]{};
    R2D_CHECK(app.QueryActiveSceneEntities(Span<ActiveSceneEntityInfo>(original, 2u)) == 2u);

    hooks.failVisibility = true;
    const Result<void> failed = app.ApplyWorldSnapshot(candidate);
    hooks.failVisibility = false;
    R2D_CHECK(failed.IsErr() && failed.GetError().sourceTag == StringView("P002Vis"));
    R2D_CHECK(app.ActiveWorldKey() == key);
    ActiveSceneEntityInfo current[2]{};
    R2D_CHECK(app.QueryActiveSceneEntities(Span<ActiveSceneEntityInfo>(current, 2u)) == 2u);
    for (uint32_t i = 0u; i < 2u; ++i) {
        R2D_CHECK(original[i].alive && current[i].alive && app.IsSceneEntityAlive(original[i].rawHandle));
        R2D_CHECK(current[i].rawHandle == original[i].rawHandle);
        R2D_CHECK(current[i].uuidHigh == original[i].uuidHigh && current[i].uuidLow == original[i].uuidLow);
    }
    R2D_CHECK(script.fieldA == savedA + 1 && script.fieldB == savedB);
    R2D_CHECK(app.ComputeWorldStateHash() == hash);
    const RuntimeSnapshot after = app.Snapshot();
    R2D_CHECK(after.cameraX == before.cameraX && after.primaryActorX == before.primaryActorX);
    R2D_CHECK(after.vfxStepCount == before.vfxStepCount && after.vfxAliveParticles == before.vfxAliveParticles);
    R2D_CHECK(StringView(after.hudScoreUtf8) == StringView(before.hudScoreUtf8));
    R2D_CHECK(app.LastFixedStepVisibilityStats().passSeq == fixed.passSeq);
    R2D_CHECK(app.LastExtractedSnapshot().extractSeq == frame.extractSeq);

    R2D_CHECK(app.RenderFrame().IsOk());
    device.CompleteAllSubmissions();
    const ExtractedFrameSnapshotInfo redraw = app.LastExtractedSnapshot();
    R2D_CHECK(redraw.valid && redraw.worldKey == key && redraw.extractSeq > frame.extractSeq);
    R2D_CHECK(redraw.visualVisibility.visibilityHash == frame.visualVisibility.visibilityHash);
    const HudLayoutInfo layout = app.QueryHudLayout();
    const uint32_t actions = sim.actionEvents;
    const Result<bool> click = app.ClickPointer(layout.actionBtn.CenterX(), layout.actionBtn.CenterY(), 12u, 3000u);
    R2D_CHECK(click.IsOk() && click.Value() == kTestUiBuilt);
    R2D_CHECK(app.StepFixedTicks(1u).IsOk());
#if defined(NOVA_RUNTIME2D_HAS_UI) && NOVA_RUNTIME2D_HAS_UI
    R2D_CHECK(app.ActiveWorldKey() == key && sim.actionEvents == actions + 1u);
    R2D_CHECK(app.Snapshot().score == before.score + 10 && script.fieldB == savedB + 10);
#else
    R2D_CHECK(app.ActiveWorldKey() == key && sim.actionEvents == actions);
    R2D_CHECK(app.Snapshot().score == before.score + 1 && script.fieldB == savedB);
    R2D_CHECK(script.fieldA == savedA + 2 && app.PendingUiActionCount() == 0u);
#endif

    R2D_CHECK(app.ApplyWorldSnapshot(candidate).IsOk());
    R2D_CHECK(app.ActiveWorldKey() != key && app.Snapshot().simTick == candidate.simTick);
    R2D_CHECK(script.fieldA == savedA && script.fieldB == savedB);
    R2D_CHECK(app.Snapshot().cameraX == candidate.cameraX && app.Snapshot().primaryActorX == candidate.actors[0].x);
    const VisibilityPassStats restored = app.LastFixedStepVisibilityStats();
    R2D_CHECK(restored.worldKey == app.ActiveWorldKey() && restored.simTick == candidate.simTick);
    R2D_CHECK(restored.visibleCount == 1u && restored.culledCount == 1u);
    R2D_CHECK(app.RenderFrame().IsOk());
    device.CompleteAllSubmissions();
    R2D_CHECK(app.LastExtractedSnapshot().worldKey == app.ActiveWorldKey());
    R2D_CHECK(app.LastVisualVisibilityStats().visibleCount == 1u);
    if (gFailures == failuresBefore) {
        printf("  PASS snapshot_visibility_rollback handles=2 redraw=1 hudActions=%u retryVisible=1 retryCulled=1\n", kTestUiBuilt ? 1u : 0u);
    }
}


// ============================================================================
// Test 25 (External Audit P0-02): In-step restart/level-load + PostUpdate failure
// transaction boundary (verifies all 7 rollback & recovery invariants + direct
// LoadLevel visibilityJobHook failure rollback).
// ============================================================================
void TestAuditP002InStepRestartPostUpdateRollback() {
    printf("[25] External Audit P0-02: in-step restart + PostUpdate failure rollback (7 invariants)\n");
    HeapAllocator heap;
    AllocatorContext alloc = heap.Context();
    {
        struct P002ScriptHost final : public IScriptHost2D {
            int64_t fieldA = 42;
            int64_t fieldB = 99;
            uint32_t stepCalls = 0u;
            uint32_t resetCalls = 0u;
            uint32_t version = 1u;
#if !defined(NOVA_RUNTIME2D_HAS_UI) || !NOVA_RUNTIME2D_HAS_UI
            // Issue the same in-step restart transaction through the public script
            // bridge when no HUD can enqueue it. Retry reissues the request.
            bool requestRestart = false;
            bool SupportsWorldContext() const noexcept override { return requestRestart; }
            Result<void> StepWorld(IScriptWorldContext& world) noexcept override { return world.RequestRestart(); }
            Result<void> ResetWorld(IScriptWorldContext&) noexcept override { return Reset(); }
#endif

            Result<void> LoadSource(StringView, StringView) noexcept override {
                ++version;
                return Result<void>::Success();
            }
            Result<void> TryReload(StringView, StringView) noexcept override {
                ++version;
                return Result<void>::Success();
            }
            Result<void> Step(const ScriptTickInput& in, ScriptTickOutput& out) noexcept override {
                ++stepCalls;
                fieldA += 1;
                if (in.uiActionClicked) {
                    fieldB += 10;
                    out.scoreDelta = 10;
                } else {
                    out.scoreDelta = 1;
                }
                out.scriptVersion = version;
                return Result<void>::Success();
            }
            Result<void> ExportState(Span<ScriptFieldKV> outFields, uint32_t& outCount) const noexcept override {
                if (outFields.Size() < 2u) {
                    return Result<void>::Failure(Error{ErrorCode::OutOfCapacity, "P002Script", "small"});
                }
                outFields[0] = ScriptFieldKV{101u, fieldA};
                outFields[1] = ScriptFieldKV{102u, fieldB};
                outCount = 2u;
                return Result<void>::Success();
            }
            Result<void> ImportState(Span<const ScriptFieldKV> fields) noexcept override {
                for (size_t i = 0u; i < fields.Size(); ++i) {
                    if (fields[i].fieldId == 101u) fieldA = fields[i].value;
                    if (fields[i].fieldId == 102u) fieldB = fields[i].value;
                }
                return Result<void>::Success();
            }
            Result<void> Reset() noexcept override {
                ++resetCalls;
                fieldA = 0;
                fieldB = 0;
                return Result<void>::Success();
            }
            uint32_t CurrentVersion() const noexcept override { return version; }
            uint32_t BindingFailureCount() const noexcept override { return 0u; }
        };

        struct P002Sim final : public IGameSimulation {
            uint32_t resetCalls = 0u;
            uint32_t tickCalls = 0u;
            uint32_t actionEvents = 0u;

            Result<void> OnReset(WorldSnapshotData& state, uint32_t levelId, StringView sceneName) noexcept override {
                ++resetCalls;
                state.levelId = levelId == 0u ? 1u : levelId;
                const size_t n =
                    sceneName.Size() < sizeof(state.sceneName) - 1u ? sceneName.Size() : sizeof(state.sceneName) - 1u;
                for (size_t i = 0u; i < n; ++i) state.sceneName[i] = sceneName.Data()[i];
                state.sceneName[n] = '\0';
                state.simTick = 0u;
                state.score = 0;
                state.levelProgress = 0;
                state.actorCount = 2u;
                for (uint32_t i = 0u; i < 2u; ++i) {
                    state.actors[i] = ActorState2D{};
                    state.actors[i].uuidHigh = UINT64_C(0xA0020000) + levelId;
                    state.actors[i].uuidLow = static_cast<uint64_t>(i + 1u);
                    state.actors[i].x = 120.0f + static_cast<float>(i) * 80.0f;
                    state.actors[i].y = 140.0f;
                    state.actors[i].width = 24.0f;
                    state.actors[i].height = 24.0f;
                    state.actors[i].active = true;
                }
                return Result<void>::Success();
            }

            Result<void> OnFixedTick(WorldSnapshotData& state, const SimulationInput& in,
                                     const ScriptTickOutput* scriptOut) noexcept override {
                ++tickCalls;
                if (scriptOut != nullptr) {
                    state.score += scriptOut->scoreDelta;
                }
                if (in.uiActionTriggered) {
                    ++actionEvents;
                    state.actionCount += 1u;
                }
                state.actors[0].x += 4.0f;
                return Result<void>::Success();
            }
        };

        struct HookState {
            bool failPostUpdate = false;
            bool failVisibility = false;
            uint32_t postUpdateCalls = 0u;
        } hooks;

        DeviceDesc ddesc{};
        Result<Unique<NullDevice>> devRes = NullDevice::Create(alloc, ddesc);
        R2D_CHECK(devRes.IsOk());
        Unique<NullDevice> dev = std::move(devRes.Value());
        P002ScriptHost scriptHost;
        P002Sim sim;
        Runtime2DApp app;

        Runtime2DConfig cfg{};
        cfg.allocator = alloc;
        cfg.device = dev.Get();
        cfg.scriptHost = &scriptHost;
#if !defined(NOVA_RUNTIME2D_HAS_UI) || !NOVA_RUNTIME2D_HAS_UI
        // Reserve the world-context adapter for the source-loaded restart hook.
        cfg.dasScriptSource = "p002_restart_bridge";
#endif
        cfg.simulation = &sim;
        cfg.gameId = StringView("audit_p0_02");
        test::UseArenaHud(cfg);
        cfg.driverPolicy = DriverSelectionPolicy::ExplicitRequired;
        cfg.simulationMode = SimulationMode::CustomSimulation;
        cfg.simulationModeExplicit = true;
        cfg.buildId = StringView("audit-p0-02-build");
        cfg.sessionId = UINT64_C(0xA002000000000001);
        cfg.requireExplicitSessionIdentity = true;
        cfg.enableUi = true;
        cfg.headless = false;
        cfg.postUpdatePluginContext = &hooks;
        cfg.postUpdatePluginHook = [](void* raw, uint64_t) noexcept -> Result<void> {
            auto* h = static_cast<HookState*>(raw);
            ++h->postUpdateCalls;
            if (h->failPostUpdate) {
                return Result<void>::Failure(Error{ErrorCode::InternalError, "P002Plugin", "injected postUpdate fail"});
            }
            return Result<void>::Success();
        };
        cfg.visibilityJobHookContext = &hooks;
        cfg.visibilityJobHook = [](void* raw, uint64_t, uint32_t) noexcept -> Result<void> {
            auto* h = static_cast<HookState*>(raw);
            if (h->failVisibility) {
                return Result<void>::Failure(Error{ErrorCode::InternalError, "P002Vis", "injected visibility fail"});
            }
            return Result<void>::Success();
        };

        R2D_CHECK(app.Initialize(cfg).IsOk());
        R2D_CHECK(app.StepFixedTicks(2u).IsOk());
        R2D_CHECK(app.RenderFrame().IsOk());
        dev->CompleteAllSubmissions();

        // Push a non-modal UI overlay window so window stack consistency with original world is verified.
        const StringView overlayRml(
            "<rml><head><title>Overlay</title></head><body><div id=\"ov_panel\">Status</div></body></rml>");
#if defined(NOVA_RUNTIME2D_HAS_UI) && NOVA_RUNTIME2D_HAS_UI
        R2D_CHECK(app.PushUiWindow(StringView("hud_overlay_p002"), overlayRml, UiLayerMode::Overlay).IsOk());
        R2D_CHECK(app.UiWindowStackDepth() == 2u);
        R2D_CHECK(app.TopUiWindowId() == StringView("hud_overlay_p002"));
#else
        R2D_CHECK(app.PushUiWindow("hud_overlay_p002", overlayRml).Code() == ErrorCode::UnsupportedPlatform);
        R2D_CHECK(app.UiWindowStackDepth() == 0u && app.TopUiWindowId().IsEmpty());
#endif

        // Capture full pre-fault snapshot across all 7 P0-02 invariants.
        const uint64_t origWorldKey = app.ActiveWorldKey();
        ActiveSceneEntityInfo origEntities[8]{};
        const uint32_t origEntityCount = app.QueryActiveSceneEntities(Span<ActiveSceneEntityInfo>(origEntities, 8u));
        R2D_CHECK(origEntityCount == 2u);
        R2D_CHECK(origEntities[0].alive && origEntities[0].rawHandle != 0u);
        R2D_CHECK(origEntities[1].alive && origEntities[1].rawHandle != 0u);

        const int64_t origFieldA = scriptHost.fieldA;
        const int64_t origFieldB = scriptHost.fieldB;
        const RuntimeSnapshot origSnap = app.Snapshot();
        const uint64_t origCommits = app.CommittedStepCount();
        const uint64_t origHash = app.ComputeWorldStateHash();
        const uint32_t origTickCalls = sim.tickCalls;
        const uint32_t origActionEvents = sim.actionEvents;

        // Trigger HUD Restart button click AND feed a key press, then inject PostUpdate plugin failure!
        const HudLayoutInfo layout = app.QueryHudLayout();
#if defined(NOVA_RUNTIME2D_HAS_UI) && NOVA_RUNTIME2D_HAS_UI
        R2D_CHECK(!layout.restartBtn.IsEmpty());
        Result<bool> clickRes = app.ClickPointer(layout.restartBtn.CenterX(), layout.restartBtn.CenterY(), 10u, 1000u);
        R2D_CHECK(clickRes.IsOk() && clickRes.Value());
#else
        R2D_CHECK(layout.restartBtn.IsEmpty() && app.PendingUiActionCount() == 0u);
        scriptHost.requestRestart = true;
#endif
        R2D_CHECK(app.FeedKey(KeySpace, true, false, 1100u).IsOk());

        hooks.failPostUpdate = true;
        const Result<void> failedStep = app.StepFixedTicks(1u);
        R2D_CHECK(failedStep.IsErr());
        R2D_CHECK(failedStep.IsErr() && failedStep.GetError().sourceTag == StringView("P002Plugin"));

        // Assert ALL 7 P0-02 invariants hold intact after PostUpdate failure during in-step restart!
        // (1) Original WorldKey unchanged
        R2D_CHECK(app.ActiveWorldKey() == origWorldKey);
        // (2) All original EntityHandles remain valid & unchanged
        R2D_CHECK(app.IsSceneEntityAlive(origEntities[0].rawHandle));
        R2D_CHECK(app.IsSceneEntityAlive(origEntities[1].rawHandle));
        ActiveSceneEntityInfo afterFailEntities[8]{};
        const uint32_t afterFailEntityCount =
            app.QueryActiveSceneEntities(Span<ActiveSceneEntityInfo>(afterFailEntities, 8u));
        R2D_CHECK(afterFailEntityCount == origEntityCount);
        R2D_CHECK(afterFailEntities[0].rawHandle == origEntities[0].rawHandle);
        R2D_CHECK(afterFailEntities[1].rawHandle == origEntities[1].rawHandle);
        // (3) Script fields preserved verbatim
        R2D_CHECK(scriptHost.fieldA == origFieldA);
        R2D_CHECK(scriptHost.fieldB == origFieldB);
        // (4) No duplicate or lost behavior events / ticks / score
        const RuntimeSnapshot afterFailSnap = app.Snapshot();
        R2D_CHECK(app.CommittedStepCount() == origCommits);
        R2D_CHECK(afterFailSnap.simTick == origSnap.simTick);
        R2D_CHECK(afterFailSnap.score == origSnap.score);
        R2D_CHECK(sim.tickCalls == origTickCalls);
        R2D_CHECK(sim.actionEvents == origActionEvents);
        R2D_CHECK(app.ComputeWorldStateHash() == origHash);
        // (5) Consumed input & staged UI restart action properly restored
#if defined(NOVA_RUNTIME2D_HAS_UI) && NOVA_RUNTIME2D_HAS_UI
        R2D_CHECK(app.PendingUiActionCount() >= 1u);
#else
        R2D_CHECK(app.PendingUiActionCount() == 0u && scriptHost.requestRestart);
#endif
        // (6) VFX & WindowStack remain consistent with original world
        R2D_CHECK(afterFailSnap.vfxStepCount == origSnap.vfxStepCount);
#if defined(NOVA_RUNTIME2D_HAS_UI) && NOVA_RUNTIME2D_HAS_UI
        R2D_CHECK(app.UiWindowStackDepth() == 2u);
        R2D_CHECK(app.TopUiWindowId() == StringView("hud_overlay_p002"));
#else
        R2D_CHECK(app.UiWindowStackDepth() == 0u && app.TopUiWindowId().IsEmpty());
#endif

        // (7) Clear fault -> next step executes the restored restart cleanly ONCE, followed by normal action!
        hooks.failPostUpdate = false;
        app.ClearLastError();
        R2D_CHECK(app.StepFixedTicks(1u).IsOk());
        const uint64_t restartedWorldKey = app.ActiveWorldKey();
        R2D_CHECK(restartedWorldKey != origWorldKey);
        R2D_CHECK(app.CommittedStepCount() == origCommits + 1u);
        R2D_CHECK(app.Snapshot().simTick == 0u);
        R2D_CHECK(app.Snapshot().score == 0);
        R2D_CHECK(scriptHost.fieldA == 0 && scriptHost.fieldB == 0);
        R2D_CHECK(app.PendingUiActionCount() == 0u);

        // Next real operation (HUD action click + step) succeeds cleanly with zero duplicate restart!
#if defined(NOVA_RUNTIME2D_HAS_UI) && NOVA_RUNTIME2D_HAS_UI
        R2D_CHECK(!layout.actionBtn.IsEmpty());
        Result<bool> actClick = app.ClickPointer(layout.actionBtn.CenterX(), layout.actionBtn.CenterY(), 11u, 2000u);
        R2D_CHECK(actClick.IsOk() && actClick.Value());
#else
        scriptHost.requestRestart = false;
        R2D_CHECK(layout.actionBtn.IsEmpty());
        const auto actClick = app.ClickPointer(20, 20, 11u, 2000u);
        R2D_CHECK(actClick.IsOk() && !actClick.Value());
#endif
        R2D_CHECK(app.StepFixedTicks(1u).IsOk());
        R2D_CHECK(app.ActiveWorldKey() == restartedWorldKey);
        R2D_CHECK(app.Snapshot().simTick == 1u);
#if defined(NOVA_RUNTIME2D_HAS_UI) && NOVA_RUNTIME2D_HAS_UI
        R2D_CHECK(app.Snapshot().score == 10);
        R2D_CHECK(sim.actionEvents == 1u);
#else
        R2D_CHECK(app.Snapshot().score == 1 && scriptHost.fieldA == 1 && scriptHost.fieldB == 0);
        R2D_CHECK(sim.actionEvents == 0u && app.PendingUiActionCount() == 0u);
#endif

        // Audit L2725 counterexample: direct LoadLevel fails cleanly if visibilityJobHook fails BEFORE Replace!
        const uint64_t keyBeforeLevelFail = app.ActiveWorldKey();
        const int64_t fieldABeforeLevelFail = scriptHost.fieldA;
        hooks.failVisibility = true;
        R2D_CHECK(app.LoadLevel(2u, StringView("stage_02")).IsErr());
        R2D_CHECK(app.ActiveWorldKey() == keyBeforeLevelFail);
        R2D_CHECK(scriptHost.fieldA == fieldABeforeLevelFail);
        hooks.failVisibility = false;
        R2D_CHECK(app.LoadLevel(2u, StringView("stage_02")).IsOk());
        R2D_CHECK(app.ActiveWorldKey() != keyBeforeLevelFail);
        R2D_CHECK(app.Snapshot().levelId == 2u);

        printf("  audit_p0_02 origKey=%llu restartedKey=%llu level2Key=%llu postUpdateCalls=%u\n",
               static_cast<unsigned long long>(origWorldKey), static_cast<unsigned long long>(restartedWorldKey),
               static_cast<unsigned long long>(app.ActiveWorldKey()), hooks.postUpdateCalls);

        TestSnapshotVisibilityRollback(app, *dev.Get(), hooks, scriptHost, sim);
        TestWindowPreparingAcrossHudRestart(app);
        app.Shutdown();
        R2D_CHECK(dev->Stats().liveResources == 0u && dev->PendingDeferredCount() == 0u);
    }
    R2D_CHECK(heap.ActiveCount() == 0u && heap.ActiveBytes() == 0u && heap.InvalidDeallocationCount() == 0u);
}

// ============================================================================
// Test 26 (External Audit P1-02): enableUi=true HUD click rollback on script
// failure and PostUpdate failure -> exact-once delivery on retry, 0 duplicates
// on next frame, plus same-step multi-click merge rule.
// ============================================================================
void TestAuditP102UiActionRollbackAndExactOnceDelivery() {
    printf("[26] External Audit P1-02: enableUi=true HUD click rollback & exact-once retry\n");
    HeapAllocator heap;
    AllocatorContext alloc = heap.Context();
    {
        struct P102ScriptHost final : public IScriptHost2D {
            bool failNextStep = false;
            int64_t uiClicks = 0;
            uint32_t version = 1u;

            Result<void> LoadSource(StringView, StringView) noexcept override {
                ++version;
                return Result<void>::Success();
            }
            Result<void> TryReload(StringView, StringView) noexcept override {
                ++version;
                return Result<void>::Success();
            }
            Result<void> Step(const ScriptTickInput& in, ScriptTickOutput& out) noexcept override {
                if (failNextStep) {
                    return Result<void>::Failure(Error{ErrorCode::InternalError, "P102Script", "injected script err"});
                }
                if (in.uiActionClicked) {
                    uiClicks += 1;
                    out.scoreDelta = 25;
                }
#if !defined(NOVA_RUNTIME2D_HAS_UI) || !NOVA_RUNTIME2D_HAS_UI
                if (in.primaryPressed) out.scoreDelta = 25;
#endif
                out.scriptVersion = version;
                return Result<void>::Success();
            }
            Result<void> ExportState(Span<ScriptFieldKV> outFields, uint32_t& outCount) const noexcept override {
                if (outFields.Size() < 1u) {
                    return Result<void>::Failure(Error{ErrorCode::OutOfCapacity, "P102Script", "small"});
                }
                outFields[0] = ScriptFieldKV{201u, uiClicks};
                outCount = 1u;
                return Result<void>::Success();
            }
            Result<void> ImportState(Span<const ScriptFieldKV> fields) noexcept override {
                for (size_t i = 0u; i < fields.Size(); ++i) {
                    if (fields[i].fieldId == 201u) uiClicks = fields[i].value;
                }
                return Result<void>::Success();
            }
            Result<void> Reset() noexcept override {
                uiClicks = 0;
                return Result<void>::Success();
            }
            uint32_t CurrentVersion() const noexcept override { return version; }
            uint32_t BindingFailureCount() const noexcept override { return 0u; }
        };

        struct P102Sim final : public IGameSimulation {
            uint32_t uiTriggerCount = 0u;
            Result<void> OnReset(WorldSnapshotData& state, uint32_t levelId, StringView sceneName) noexcept override {
                state.levelId = levelId == 0u ? 1u : levelId;
                const size_t n =
                    sceneName.Size() < sizeof(state.sceneName) - 1u ? sceneName.Size() : sizeof(state.sceneName) - 1u;
                for (size_t i = 0u; i < n; ++i) state.sceneName[i] = sceneName.Data()[i];
                state.sceneName[n] = '\0';
                state.simTick = 0u;
                state.score = 0;
                state.actionCount = 0u;
                state.actorCount = 1u;
                state.actors[0] = ActorState2D{};
                state.actors[0].uuidHigh = 0xB102u;
                state.actors[0].uuidLow = 1u;
                state.actors[0].x = 160.0f;
                state.actors[0].y = 160.0f;
                state.actors[0].width = 24.0f;
                state.actors[0].height = 24.0f;
                state.actors[0].active = true;
                return Result<void>::Success();
            }
            Result<void> OnFixedTick(WorldSnapshotData& state, const SimulationInput& in,
                                     const ScriptTickOutput* scriptOut) noexcept override {
                if (scriptOut != nullptr) state.score += scriptOut->scoreDelta;
                if (in.uiActionTriggered) {
                    ++uiTriggerCount;
                    state.actionCount += 1u;
                }
                return Result<void>::Success();
            }
        };

        bool failPostUpdate = false;
        DeviceDesc ddesc{};
        Result<Unique<NullDevice>> devRes = NullDevice::Create(alloc, ddesc);
        R2D_CHECK(devRes.IsOk());
        Unique<NullDevice> dev = std::move(devRes.Value());
        P102ScriptHost scriptHost;
        P102Sim sim;
        Runtime2DApp app;

        Runtime2DConfig cfg{};
        cfg.allocator = alloc;
        cfg.device = dev.Get();
        cfg.scriptHost = &scriptHost;
        cfg.simulation = &sim;
        cfg.gameId = StringView("audit_p1_02");
        test::UseArenaHud(cfg);
        cfg.driverPolicy = DriverSelectionPolicy::ExplicitRequired;
        cfg.simulationMode = SimulationMode::CustomSimulation;
        cfg.simulationModeExplicit = true;
        cfg.buildId = StringView("audit-p1-02-build");
        cfg.sessionId = UINT64_C(0xB102000000000001);
        cfg.requireExplicitSessionIdentity = true;
        cfg.enableUi = true;
        cfg.headless = false;
        cfg.postUpdatePluginContext = &failPostUpdate;
        cfg.postUpdatePluginHook = [](void* raw, uint64_t) noexcept -> Result<void> {
            if (*static_cast<bool*>(raw)) {
                return Result<void>::Failure(Error{ErrorCode::InternalError, "P102Plugin", "injected postUpdate fail"});
            }
            return Result<void>::Success();
        };

        R2D_CHECK(app.Initialize(cfg).IsOk());
        R2D_CHECK(app.StepFixedTicks(1u).IsOk());
        R2D_CHECK(app.RenderFrame().IsOk());
        dev->CompleteAllSubmissions();

        const HudLayoutInfo layout = app.QueryHudLayout();
#if defined(NOVA_RUNTIME2D_HAS_UI) && NOVA_RUNTIME2D_HAS_UI
        R2D_CHECK(!layout.actionBtn.IsEmpty());

        // Case 1: Click real HUD button -> inject script Step() failure -> 0 advance, 0 loss -> retry delivers ONCE!
        Result<bool> c1 = app.ClickPointer(layout.actionBtn.CenterX(), layout.actionBtn.CenterY(), 1u, 1000u);
        R2D_CHECK(c1.IsOk() && c1.Value());
        scriptHost.failNextStep = true;
        R2D_CHECK(app.StepFixedTicks(1u).IsErr());
        R2D_CHECK(app.Snapshot().simTick == 1u);
        R2D_CHECK(app.Snapshot().score == 0);
        R2D_CHECK(scriptHost.uiClicks == 0);
        R2D_CHECK(sim.uiTriggerCount == 0u);
        R2D_CHECK(app.PendingUiActionCount() == 1u);

        // A failed tick still owns its pending input. Refuse a valid resize
        // before changing the render target, the HUD or the input revision.
        const auto heldVersion = app.SurfaceVersion();
        const auto heldTarget = app.ColorTexture();
        R2D_CHECK(app.Input()->StepPhase() == input::StepPhase::RollbackPendingRetry);
        R2D_CHECK(app.Resize(800u, 480u).Code() == ErrorCode::InvalidState);
        R2D_CHECK(app.SurfaceVersion() == heldVersion && app.ColorTexture() == heldTarget);
        const auto heldButton = app.QueryHudLayout().actionBtn;
        R2D_CHECK(heldButton.x == layout.actionBtn.x && heldButton.y == layout.actionBtn.y);
        R2D_CHECK(app.Input()->StepPhase() == input::StepPhase::RollbackPendingRetry);
        R2D_CHECK(app.PendingUiActionCount() == 1u);

        scriptHost.failNextStep = false;
        app.ClearLastError();
        R2D_CHECK(app.StepFixedTicks(1u).IsOk());
        dev->CompleteAllSubmissions();
        R2D_CHECK(app.Snapshot().simTick == 2u);
        R2D_CHECK(app.Snapshot().score == 25);
        R2D_CHECK(scriptHost.uiClicks == 1);
        R2D_CHECK(sim.uiTriggerCount == 1u);
        R2D_CHECK(app.PendingUiActionCount() == 0u);

        // Next frame without new click -> 0 duplicate delivery!
        R2D_CHECK(app.StepFixedTicks(1u).IsOk());
        dev->CompleteAllSubmissions();
        R2D_CHECK(app.Snapshot().simTick == 3u);
        R2D_CHECK(app.Snapshot().score == 25);
        R2D_CHECK(scriptHost.uiClicks == 1);
        R2D_CHECK(sim.uiTriggerCount == 1u);

        R2D_CHECK(app.Input()->StepPhase() == input::StepPhase::Idle);
        R2D_CHECK(app.Resize(800u, 480u).IsOk() && app.SurfaceVersion() > heldVersion);
        R2D_CHECK(app.Resize(cfg.width, cfg.height, cfg.dpr).IsOk());

        // Case 2: Click real HUD button -> inject PostUpdate failure -> script restored & UI click preserved -> retry ONCE!
        Result<bool> c2 = app.ClickPointer(layout.actionBtn.CenterX(), layout.actionBtn.CenterY(), 2u, 2000u);
        R2D_CHECK(c2.IsOk() && c2.Value());
        failPostUpdate = true;
        R2D_CHECK(app.StepFixedTicks(1u).IsErr());
        R2D_CHECK(app.Snapshot().simTick == 3u);
        R2D_CHECK(app.Snapshot().score == 25);
        R2D_CHECK(scriptHost.uiClicks == 1);
        R2D_CHECK(app.PendingUiActionCount() == 1u);

        failPostUpdate = false;
        app.ClearLastError();
        R2D_CHECK(app.StepFixedTicks(1u).IsOk());
        dev->CompleteAllSubmissions();
        R2D_CHECK(app.Snapshot().simTick == 4u);
        R2D_CHECK(app.Snapshot().score == 50);
        R2D_CHECK(scriptHost.uiClicks == 2);
        R2D_CHECK(app.ExportWorldSnapshot().actionCount == 2u);
        R2D_CHECK(app.PendingUiActionCount() == 0u);

        // Next frame without new click -> 0 duplicate delivery!
        R2D_CHECK(app.StepFixedTicks(1u).IsOk());
        dev->CompleteAllSubmissions();
        R2D_CHECK(app.Snapshot().simTick == 5u);
        R2D_CHECK(app.Snapshot().score == 50);
        R2D_CHECK(scriptHost.uiClicks == 2);

        // Case 3: Same-step multiple clicks coalesce deterministically into 1 per-step trigger (0 leak next step).
        Result<bool> c3a = app.ClickPointer(layout.actionBtn.CenterX(), layout.actionBtn.CenterY(), 3u, 3000u);
        Result<bool> c3b = app.ClickPointer(layout.actionBtn.CenterX(), layout.actionBtn.CenterY(), 4u, 3100u);
        R2D_CHECK(c3a.IsOk() && c3a.Value() && c3b.IsOk() && c3b.Value());
        R2D_CHECK(app.StepFixedTicks(1u).IsOk());
        dev->CompleteAllSubmissions();
        R2D_CHECK(app.Snapshot().simTick == 6u);
        R2D_CHECK(app.Snapshot().score == 75);
        R2D_CHECK(scriptHost.uiClicks == 3);
        R2D_CHECK(app.StepFixedTicks(1u).IsOk());
        dev->CompleteAllSubmissions();
        R2D_CHECK(app.Snapshot().score == 75);
        R2D_CHECK(scriptHost.uiClicks == 3);

        printf("  audit_p1_02 ticks=%llu score=%d uiClicks=%lld\n",
               static_cast<unsigned long long>(app.Snapshot().simTick), app.Snapshot().score,
               static_cast<long long>(scriptHost.uiClicks));

        // Case 4: A restart received between a failed step and its retry belongs to the following step.
        const auto checkHudRetryBeforeRestart = [&]() {
            const int beforeFailures = gFailures;
            const uint64_t originalKey = app.ActiveWorldKey();
            const uint64_t commits = app.CommittedStepCount();
            const uint64_t rollbacks = app.RolledBackStepCount();
            const RuntimeSnapshot before = app.Snapshot();
            const int64_t clicks = scriptHost.uiClicks;
            const uint32_t triggers = sim.uiTriggerCount;
            const uint32_t actions = app.ExportWorldSnapshot().actionCount;
            R2D_CHECK(!layout.restartBtn.IsEmpty());
            const Result<bool> action = app.ClickPointer(layout.actionBtn.CenterX(), layout.actionBtn.CenterY(),
                                                        5u, 4000u);
            R2D_CHECK(action.IsOk() && action.Value());
            scriptHost.failNextStep = true;
            R2D_CHECK(app.StepFixedTicks(1u).Code() == ErrorCode::InternalError);
            R2D_CHECK(app.PendingUiActionCount() == 1u);
            R2D_CHECK(app.RolledBackStepCount() == rollbacks + 1u);
            R2D_CHECK(app.CommittedStepCount() == commits && app.ActiveWorldKey() == originalKey);
            R2D_CHECK(app.Snapshot().worldStateHash == before.worldStateHash);
            R2D_CHECK(scriptHost.uiClicks == clicks && sim.uiTriggerCount == triggers);

            const Result<bool> restart = app.ClickPointer(layout.restartBtn.CenterX(), layout.restartBtn.CenterY(),
                                                         6u, 5000u);
            R2D_CHECK(restart.IsOk() && restart.Value());
            R2D_CHECK(app.PendingUiActionCount() == 1u && app.ActiveWorldKey() == originalKey);
            scriptHost.failNextStep = false;
            app.ClearLastError();
            R2D_CHECK(app.StepFixedTicks(1u).IsOk());
            R2D_CHECK(app.ActiveWorldKey() == originalKey && app.CommittedStepCount() == commits + 1u);
            R2D_CHECK(app.Snapshot().simTick == before.simTick + 1u && app.Snapshot().score == before.score + 25);
            R2D_CHECK(scriptHost.uiClicks == clicks + 1 && sim.uiTriggerCount == triggers + 1u);
            R2D_CHECK(app.ExportWorldSnapshot().actionCount == actions + 1u);

            R2D_CHECK(app.StepFixedTicks(1u).IsOk());
            const uint64_t restartedKey = app.ActiveWorldKey();
            R2D_CHECK(restartedKey != originalKey && app.CommittedStepCount() == commits + 2u);
            R2D_CHECK(app.Snapshot().simTick == 0u && app.Snapshot().score == 0);
            R2D_CHECK(app.ExportWorldSnapshot().actionCount == 0u && scriptHost.uiClicks == 0);
            R2D_CHECK(app.PendingUiActionCount() == 0u);

            R2D_CHECK(app.StepFixedTicks(1u).IsOk());
            R2D_CHECK(app.ActiveWorldKey() == restartedKey && app.CommittedStepCount() == commits + 3u);
            R2D_CHECK(app.Snapshot().simTick == 1u && app.Snapshot().score == 0);
            R2D_CHECK(scriptHost.uiClicks == 0 && sim.uiTriggerCount == triggers + 1u);
            R2D_CHECK(app.PendingUiActionCount() == 0u);
            dev->CompleteAllSubmissions();
            if (gFailures == beforeFailures) {
                printf("  PASS hud_retry_before_restart actionCommits=1 restartCommits=1 duplicates=0\n");
            }
        };
        checkHudRetryBeforeRestart();
#else
        R2D_CHECK(layout.actionBtn.IsEmpty() && layout.restartBtn.IsEmpty());
        // HUD gestures are unavailable. A real keyboard edge must still
        // survive script and PostUpdate failures and commit exactly once.
        for (uint32_t i = 0u; i < 2u; ++i) {
            const auto before = app.Snapshot();
            const auto key = app.ActiveWorldKey();
            const auto commits = app.CommittedStepCount();
            const auto rollbacks = app.RolledBackStepCount();
            const uint64_t time = 1000u + i * 1000u;
            R2D_CHECK(app.FeedKey(KeyJ, true, false, time).IsOk());
            scriptHost.failNextStep = i == 0u;
            failPostUpdate = i == 1u;
            const auto failed = app.StepFixedTicks(1u);
            R2D_CHECK(failed.Code() == ErrorCode::InternalError);
            R2D_CHECK(failed.GetError().sourceTag == (i == 0u ? "P102Script" : "P102Plugin"));
            R2D_CHECK(app.RolledBackStepCount() == rollbacks + 1u && app.CommittedStepCount() == commits);
            R2D_CHECK(app.Snapshot().worldStateHash == before.worldStateHash && app.ActiveWorldKey() == key);
            R2D_CHECK(app.Snapshot().simTick == before.simTick && app.Snapshot().score == before.score);
            R2D_CHECK(app.PendingUiActionCount() == 0u && scriptHost.uiClicks == 0 && sim.uiTriggerCount == 0u);
            R2D_CHECK(app.FeedKey(KeyJ, false, false, time + 100u).IsOk());
            failPostUpdate = scriptHost.failNextStep = false;
            app.ClearLastError();
            R2D_CHECK(app.StepFixedTicks(1u).IsOk());
            dev->CompleteAllSubmissions();
            R2D_CHECK(app.Snapshot().score == before.score + 25 && app.Snapshot().simTick == before.simTick + 1u);
            R2D_CHECK(app.ActiveWorldKey() == key && app.CommittedStepCount() == commits + 1u);
            R2D_CHECK(app.StepFixedTicks(1u).IsOk());
            dev->CompleteAllSubmissions();
            R2D_CHECK(app.Snapshot().score == before.score + 25 && app.Snapshot().simTick == before.simTick + 2u);
            R2D_CHECK(!app.Input()->AnyActionHeld() && app.PendingUiActionCount() == 0u);
        }
        const auto world = app.ActiveWorldKey();
        for (uint32_t i = 0u; i < 2u; ++i) {
            const auto click = app.ClickPointer(20, 20, i + 1u, 3000u + 100u * i);
            R2D_CHECK(click.IsOk() && !click.Value());
        }
        R2D_CHECK(app.StepFixedTicks(1u).IsOk());
        dev->CompleteAllSubmissions();
        R2D_CHECK(app.PendingUiActionCount() == 0u && scriptHost.uiClicks == 0 && sim.uiTriggerCount == 0u);
        R2D_CHECK(app.ActiveWorldKey() == world && app.ExportWorldSnapshot().actionCount == 0u);
        printf("  audit_p1_02 keyboard retries=2 no HUD clicks or restarts\n");
#endif


        app.Shutdown();
        R2D_CHECK(dev->Stats().liveResources == 0u && dev->PendingDeferredCount() == 0u);
    }
    R2D_CHECK(heap.ActiveCount() == 0u && heap.ActiveBytes() == 0u && heap.InvalidDeallocationCount() == 0u);
}

// ============================================================================
// Test 27 (C22-05): Same-build end-to-end chain across NullDevice and WebGL2:
//   Launch -> Step -> Real C24-01 AI Probe GPU observation (FrozenLayout /
//   stateHash / observation failure doesn't advance sim / stale frameId &
//   cross-Reset rejection) -> Real device loss & rebuild -> In-flight GPU
//   readback + PAL AsyncReadQueue + JobSystem ticket at Shutdown() ->
//   Idempotent Shutdown() -> Same-process re-Initialize() with 0 stale
//   callbacks & 0 cross-session leaks.
// ============================================================================
void TestC2205EndToEndLifecycleProbeDeviceLossAndReentry() {
    printf("[27] C22-05: end-to-end launch->step->AI Probe->device loss->in-flight shutdown->re-init\n");
    HeapAllocator heap;
    AllocatorContext alloc = heap.Context();
    {
        struct LifecycleSim final : public IGameSimulation {
            Result<void> OnReset(WorldSnapshotData& state, uint32_t levelId, StringView sceneName) noexcept override {
                state.levelId = levelId == 0u ? 1u : levelId;
                const size_t n =
                    sceneName.Size() < sizeof(state.sceneName) - 1u ? sceneName.Size() : sizeof(state.sceneName) - 1u;
                for (size_t i = 0u; i < n; ++i) state.sceneName[i] = sceneName.Data()[i];
                state.sceneName[n] = '\0';
                state.simTick = 0u;
                state.score = 0;
                state.actorCount = 1u;
                state.actors[0] = ActorState2D{};
                state.actors[0].uuidHigh = UINT64_C(0xC2205000) + levelId;
                state.actors[0].uuidLow = 1u;
                state.actors[0].x = 200.0f;
                state.actors[0].y = 180.0f;
                state.actors[0].width = 32.0f;
                state.actors[0].height = 32.0f;
                state.actors[0].active = true;
                return Result<void>::Success();
            }
            Result<void> OnFixedTick(WorldSnapshotData& state, const SimulationInput&,
                                     const ScriptTickOutput*) noexcept override {
                state.score += 5;
                state.actors[0].x += 2.0f;
                return Result<void>::Success();
            }
        };

        struct AsyncProbeCbState {
            uint32_t invoked = 0u;
            uint32_t bytesReceived = 0u;
            ErrorCode lastErr = ErrorCode::Ok;
            uint64_t lastSession = 0u;
        };
        auto asyncCb = [](void* raw, RuntimeAsyncReadTicket ticket, ErrorCode err,
                          Span<const uint8_t> bytes) noexcept {
            auto* st = static_cast<AsyncProbeCbState*>(raw);
            ++st->invoked;
            st->lastErr = err;
            st->bytesReceived += static_cast<uint32_t>(bytes.Size());
            st->lastSession = ticket.session;
        };

        DeviceDesc ddesc{};
        Result<Unique<NullDevice>> dev1Res = NullDevice::Create(alloc, ddesc);
        Result<Unique<NullDevice>> dev2Res = NullDevice::Create(alloc, ddesc);
        R2D_CHECK(dev1Res.IsOk() && dev2Res.IsOk());
        Unique<NullDevice> dev1 = std::move(dev1Res.Value());
        Unique<NullDevice> dev2 = std::move(dev2Res.Value());

        LifecycleSim sim;
        Runtime2DApp app;

        // ---- Session 1 ----
        Runtime2DConfig cfg1{};
        cfg1.allocator = alloc;
        cfg1.device = dev1.Get();
        cfg1.simulation = &sim;
        cfg1.gameId = StringView("c22_05_lifecycle");
        test::UseArenaHud(cfg1);
        cfg1.driverPolicy = DriverSelectionPolicy::ExplicitRequired;
        cfg1.simulationMode = SimulationMode::CustomSimulation;
        cfg1.simulationModeExplicit = true;
        cfg1.buildId = StringView("r2d-dev-c22-05");
        cfg1.sessionId = UINT64_C(0xC220500000000001);
        cfg1.requireExplicitSessionIdentity = true;
        cfg1.enableUi = true;
        cfg1.headless = false;

        R2D_CHECK(app.Initialize(cfg1).IsOk());
        R2D_CHECK(app.StepFixedTicks(3u).IsOk());
        R2D_CHECK(app.RenderFrame().IsOk());
        dev1->CompleteAllSubmissions();

        // Emit & verify Development activeModules report.
        const ActiveModulesReport devModsBefore = app.QueryActiveModules();
        R2D_CHECK(!devModsBefore.shippingProfile);
        R2D_CHECK(devModsBefore.buildProfile == 1u);
#if defined(NOVA_RUNTIME2D_HAS_AI_PROBE) && NOVA_RUNTIME2D_HAS_AI_PROBE
        R2D_CHECK(devModsBefore.aiProbeCompiled);
#else
        R2D_CHECK(!devModsBefore.aiProbeCompiled);
#endif
        R2D_CHECK(!devModsBefore.aiProbeActive);
        R2D_CHECK(devModsBefore.debugDrawCompiled);
        R2D_CHECK(devModsBefore.scopedCpuZoneCompiled);
        R2D_CHECK(devModsBefore.palAsyncReadQueue);
#if defined(NOVA_RUNTIME2D_HAS_UI) && NOVA_RUNTIME2D_HAS_UI
        R2D_CHECK(devModsBefore.uiSystem && devModsBefore.uiWindowStack);
#else
        R2D_CHECK(!devModsBefore.uiSystem && !devModsBefore.uiWindowStack);
#endif

        // Attach REAL C24-01 AI Probe observation.
#if defined(NOVA_RUNTIME2D_HAS_AI_PROBE) && NOVA_RUNTIME2D_HAS_AI_PROBE
        R2D_CHECK(app.EnableDevObservation(UINT64_C(0xC2205D01)).IsOk());
        const ActiveModulesReport devMods = app.QueryActiveModules();
        R2D_CHECK(devMods.aiProbeActive);
#else
        R2D_CHECK(app.EnableDevObservation(UINT64_C(0xC2205D01)).Code() == ErrorCode::UnsupportedPlatform);
        const ActiveModulesReport devMods = app.QueryActiveModules();
        R2D_CHECK(!devMods.aiProbeCompiled && !devMods.aiProbeActive);
#endif

        const uint64_t tickBeforeObs = app.Snapshot().simTick;
        const uint64_t commitsBeforeObs = app.CommittedStepCount();
        const uint64_t hashBeforeObs = app.ComputeWorldStateHash();
        const uint64_t session1WorldKey = app.ActiveWorldKey();

        // NullDevice has no hardware source. The WebGL2 companion exercises the full
        // C22-05 GPU ticket lifecycle, including faults, reset, loss and shutdown.
        R2D_CHECK(app.BeginDevGpuObservation(640u).Code() == ErrorCode::UnsupportedPlatform);
        R2D_CHECK(app.Snapshot().simTick == tickBeforeObs);
        R2D_CHECK(app.CommittedStepCount() == commitsBeforeObs);
        R2D_CHECK(app.ComputeWorldStateHash() == hashBeforeObs);
        R2D_CHECK(app.ActiveWorldKey() == session1WorldKey);
        R2D_CHECK(app.Restart().IsOk());
        R2D_CHECK(app.RenderFrame().IsOk());
        dev1->CompleteAllSubmissions();
        R2D_CHECK(app.ActiveWorldKey() != session1WorldKey);
        R2D_CHECK(app.BeginDevGpuObservation(640u).Code() == ErrorCode::UnsupportedPlatform);

        const uint32_t devGenBeforeLoss = app.ActiveDeviceGeneration();
        dev1->SimulateDeviceLost(ErrorCode::DeviceLost);
        app.OnDeviceLost();
        R2D_CHECK(app.IsDeviceLost());

        R2D_CHECK(app.RebindDevice(dev2.Get()).IsOk());
        R2D_CHECK(app.ActiveDeviceGeneration() > devGenBeforeLoss);
        R2D_CHECK(app.RenderFrame().IsOk());
        dev2->CompleteAllSubmissions();
        R2D_CHECK(app.BeginDevGpuObservation(640u).Code() == ErrorCode::UnsupportedPlatform);

        // Readback, asynchronous reads and a world ticket remain pending at shutdown.
        app.RequestReadback();

        AsyncProbeCbState cb1{};
        Result<RuntimeAsyncReadTicket> asyncTicket1 =
            app.SubmitAsyncRead(StringView("res://assets/inflight_s1.bin"), 64u, &cb1, asyncCb);
        R2D_CHECK(asyncTicket1.IsOk() && asyncTicket1.Value().IsValid());
        R2D_CHECK(app.AsyncReadMetrics().activeSlots == 1u);

        Result<RuntimeWorldTicket> worldTicket1 = app.BeginWorldJobTicket();
        R2D_CHECK(worldTicket1.IsOk() && worldTicket1.Value().IsValid());

        const uint64_t s1LastWorldKey = app.ActiveWorldKey();
        const uint64_t s1LogCount = app.Logger() != nullptr ? app.Logger()->TotalEmitted() : 0u;
        R2D_CHECK(s1LogCount > 0u);

        const auto boolStr = [](bool v) noexcept -> const char* { return v ? "true" : "false"; };
        printf("DEV_ACTIVE_MODULES={\"buildProfile\":\"Development\",\"shippingProfile\":%s,"
               "\"aiProbeCompiled\":%s,\"aiProbeActive\":%s,\"debugDrawCompiled\":%s,"
               "\"scopedCpuZoneCompiled\":%s,\"uiSystem\":%s,\"uiWindowStack\":%s,"
               "\"rhiDevice\":%s,\"renderGraph\":%s,\"renderer2D\":%s,\"shaderLibrary\":%s,"
               "\"assetManager\":%s,\"palAsyncReadQueue\":%s,\"vfxSystem\":%s}\n",
               boolStr(devMods.shippingProfile), boolStr(devMods.aiProbeCompiled), boolStr(devMods.aiProbeActive),
               boolStr(devMods.debugDrawCompiled), boolStr(devMods.scopedCpuZoneCompiled), boolStr(devMods.uiSystem),
               boolStr(devMods.uiWindowStack), boolStr(devMods.rhiDevice), boolStr(devMods.renderGraph),
               boolStr(devMods.renderer2D), boolStr(devMods.shaderLibrary), boolStr(devMods.assetManager),
               boolStr(devMods.palAsyncReadQueue), boolStr(devMods.vfxSystem));

        // Call Shutdown() with in-flight work, then repeat Shutdown() idempotently!
        app.Shutdown();
        app.Shutdown();
        app.Shutdown();
        R2D_CHECK(!app.IsInitialized());
        R2D_CHECK(cb1.invoked == 0u);
        R2D_CHECK(dev2->Stats().liveResources == 0u && dev2->PendingDeferredCount() == 0u);

        // ---- Session 2: Same-process re-Initialize() ----
        Runtime2DConfig cfg2 = cfg1;
        cfg2.device = dev2.Get();
        cfg2.sessionId = UINT64_C(0xC220500000000002);
        cfg2.buildId = StringView("r2d-dev-c22-05-s2");
        R2D_CHECK(app.Initialize(cfg2).IsOk());
        R2D_CHECK(app.ActiveSessionId() == cfg2.sessionId);
        R2D_CHECK(app.ActiveBuildId() == cfg2.buildId);
        R2D_CHECK(app.ActiveWorldKey() != s1LastWorldKey);
        R2D_CHECK(app.CrashMarker() != nullptr && app.CrashMarker()->sessionId == cfg2.sessionId);
        R2D_CHECK(app.PendingUiActionCount() == 0u);
        R2D_CHECK(app.Renderer() != nullptr && !app.Renderer()->HasPendingReadback());
        // Old session events must NOT leak into new session!
        R2D_CHECK(app.Logger() != nullptr && app.Logger()->TotalEmitted() < s1LogCount);

        // Stale callbacks from Session 1 must produce ZERO writes / ZERO side effects in Session 2!
        const uint8_t stalePayload[4] = {0xDEu, 0xADu, 0xBEu, 0xEFu};
        R2D_CHECK(!app.CompleteAsyncReadProducerForTest(asyncTicket1.Value(), ErrorCode::Ok,
                                                        Span<const uint8_t>(stalePayload, 4u)));
        app.PumpAsyncReads();
        R2D_CHECK(cb1.invoked == 0u && cb1.bytesReceived == 0u);
        R2D_CHECK(app.CompleteWorldJobTicket(worldTicket1.Value()).IsErr());
        R2D_CHECK(app.CompleteDevGpuObservation(DevObservationTicket{}).IsErr());

        // Fresh async read in Session 2 succeeds cleanly ONCE.
        AsyncProbeCbState cb2{};
        Result<RuntimeAsyncReadTicket> asyncTicket2 =
            app.SubmitAsyncRead(StringView("res://assets/fresh_s2.bin"), 4u, &cb2, asyncCb);
        R2D_CHECK(asyncTicket2.IsOk() && asyncTicket2.Value().session == cfg2.sessionId);
        const uint8_t freshPayload[4] = {1u, 2u, 3u, 4u};
        R2D_CHECK(app.CompleteAsyncReadProducerForTest(asyncTicket2.Value(), ErrorCode::Ok,
                                                       Span<const uint8_t>(freshPayload, 4u)));
        app.PumpAsyncReads();
        R2D_CHECK(cb2.invoked == 1u && cb2.bytesReceived == 4u && cb2.lastErr == ErrorCode::Ok);

        // World-switch retirement in Session 2: async read submitted before LoadLevel is retired and dropped!
        AsyncProbeCbState cb3{};
        Result<RuntimeAsyncReadTicket> asyncTicket3 =
            app.SubmitAsyncRead(StringView("res://assets/stale_world.bin"), 4u, &cb3, asyncCb);
        R2D_CHECK(asyncTicket3.IsOk());
        R2D_CHECK(app.LoadLevel(2u, StringView("stage_02")).IsOk());
        (void)app.CompleteAsyncReadProducerForTest(asyncTicket3.Value(), ErrorCode::Ok,
                                                   Span<const uint8_t>(freshPayload, 4u));
        app.PumpAsyncReads();
        R2D_CHECK(cb3.invoked == 0u && app.AsyncReadMetrics().lateRetiredDrops >= 1u);

        R2D_CHECK(app.StepFixedTicks(2u).IsOk());
        R2D_CHECK(app.RenderFrame().IsOk());
        dev2->CompleteAllSubmissions();

        app.Shutdown();
        app.Shutdown();
        R2D_CHECK(dev2->Stats().liveResources == 0u && dev2->PendingDeferredCount() == 0u);

        // Reopening a runtime can legitimately reuse the external session ID.
        // Keep the first world and request sequence identical, then vary the older runtime's step count.
        Runtime2DConfig repeated{};
        repeated.allocator = alloc;
        repeated.device = dev2.Get();
        repeated.gameId = StringView("c22_05_reentry");
        repeated.enableUi = false;
        test::UseArena(repeated);
        enum class Reentry { AutoToExplicit, SameInstance, NewInstance, BothLive, UnevenSteps };
        constexpr Reentry modes[] = {Reentry::AutoToExplicit, Reentry::SameInstance, Reentry::NewInstance,
                                     Reentry::BothLive, Reentry::UnevenSteps};
        for (Reentry kind : modes) {
            Runtime2DApp other;
            AsyncProbeCbState before{}, after{};
            R2D_CHECK(app.Initialize(repeated).IsOk());
            repeated.sessionId = app.ActiveSessionId();
            repeated.buildId = StringView("r2d-reentry");
            if (kind == Reentry::UnevenSteps) {
                R2D_CHECK(app.StepFixedTicks(1u).IsOk());
                dev2->CompleteAllSubmissions();
            }
            R2D_CHECK(app.Restart().IsOk());
            auto oldJob = app.BeginWorldJobTicket();
            auto oldRead = app.SubmitAsyncRead("res://assets/reentry.bin", 4u, &before, asyncCb);
            R2D_CHECK(oldJob.IsOk() && oldRead.IsOk());
            if (kind != Reentry::BothLive) {
                app.Shutdown();
            }
            Runtime2DApp& next = (kind == Reentry::NewInstance || kind == Reentry::BothLive) ? other : app;
            R2D_CHECK(next.Initialize(repeated).IsOk());
            R2D_CHECK(next.ActiveSessionId() == repeated.sessionId && next.Restart().IsOk());
            auto newJob = next.BeginWorldJobTicket();
            auto newRead = next.SubmitAsyncRead("res://assets/reentry.bin", 4u, &after, asyncCb);
            R2D_CHECK(newJob.IsOk() && newRead.IsOk());
            R2D_CHECK(newJob.Value().worldKey == oldJob.Value().worldKey);
            R2D_CHECK(newRead.Value().version != oldRead.Value().version);
            R2D_CHECK(next.CompleteWorldJobTicket(oldJob.Value()).IsErr());
            R2D_CHECK(!next.CancelAsyncRead(oldRead.Value()));
            R2D_CHECK(!next.CompleteAsyncRead(oldRead.Value(), ErrorCode::Ok, {stalePayload, 4u}));
            next.PumpAsyncReads();
            R2D_CHECK(after.invoked == 0u && before.invoked == 0u);
            R2D_CHECK(next.CompleteWorldJobTicket(newJob.Value()).IsOk());
            R2D_CHECK(next.CompleteAsyncRead(newRead.Value(), ErrorCode::Ok, {freshPayload, 4u}));
            next.PumpAsyncReads();
            R2D_CHECK(after.invoked == 1u && after.bytesReceived == 4u && after.lastErr == ErrorCode::Ok);
            if (kind == Reentry::BothLive) {
                R2D_CHECK(app.CompleteWorldJobTicket(oldJob.Value()).IsOk());
                R2D_CHECK(app.CompleteAsyncRead(oldRead.Value(), ErrorCode::Ok, {freshPayload, 4u}));
                app.PumpAsyncReads();
                R2D_CHECK(before.invoked == 1u);
            }
            other.Shutdown();
            app.Shutdown();
            R2D_CHECK(dev2->Stats().liveResources == 0u && dev2->PendingDeferredCount() == 0u);
        }

        printf("  c22_05_e2e nullGpuRejected=1 lateDrops=%llu\n",
               static_cast<unsigned long long>(cb3.invoked == 0u ? 1u : 0u));
    }
    R2D_CHECK(heap.ActiveCount() == 0u && heap.ActiveBytes() == 0u && heap.InvalidDeallocationCount() == 0u);
}

// ============================================================================
// Test 28 (C22-05): Partial startup failure at every major stage -> reverse-order
// unwind with 0 leaks, 0 live GPU resources, 0 pending deferred, followed by
// clean launch, DrainRetainedMemory, CrashMarker clean end & teardown.
// ============================================================================
void TestC2205PartialStartupFailureReverseUnwindAndZeroLeaks() {
    printf("[28] C22-05: partial startup failure reverse unwind + OOM + full teardown zero residuals\n");
    HeapAllocator devHeap;
    HeapAllocator appHeap;
    AllocatorContext devAlloc = devHeap.Context();
    AllocatorContext alloc = appHeap.Context();
    {
        struct FailInitSim final : public IGameSimulation {
            bool failReset = false;
            Result<void> OnReset(WorldSnapshotData& state, uint32_t levelId, StringView sceneName) noexcept override {
                if (failReset) {
                    return Result<void>::Failure(Error{ErrorCode::InternalError, "InitSim", "injected reset fail"});
                }
                state.levelId = levelId == 0u ? 1u : levelId;
                const size_t n =
                    sceneName.Size() < sizeof(state.sceneName) - 1u ? sceneName.Size() : sizeof(state.sceneName) - 1u;
                for (size_t i = 0u; i < n; ++i) state.sceneName[i] = sceneName.Data()[i];
                state.sceneName[n] = '\0';
                state.simTick = 0u;
                state.actorCount = 1u;
                state.actors[0] = ActorState2D{};
                state.actors[0].uuidHigh = 0xD280u;
                state.actors[0].uuidLow = 1u;
                state.actors[0].x = 100.0f;
                state.actors[0].y = 100.0f;
                state.actors[0].width = 16.0f;
                state.actors[0].height = 16.0f;
                state.actors[0].active = true;
                return Result<void>::Success();
            }
            Result<void> OnFixedTick(WorldSnapshotData&, const SimulationInput&,
                                     const ScriptTickOutput*) noexcept override {
                return Result<void>::Success();
            }
        };

        struct FailScriptHost final : public IScriptHost2D {
            bool failLoad = false;
            Result<void> LoadSource(StringView, StringView) noexcept override {
                if (failLoad) {
                    return Result<void>::Failure(Error{ErrorCode::InvalidArgument, "InitScript", "injected load fail"});
                }
                return Result<void>::Success();
            }
            Result<void> TryReload(StringView, StringView) noexcept override { return Result<void>::Success(); }
            Result<void> Step(const ScriptTickInput&, ScriptTickOutput&) noexcept override {
                return Result<void>::Success();
            }
            Result<void> ExportState(Span<ScriptFieldKV>, uint32_t& outCount) const noexcept override {
                outCount = 0u;
                return Result<void>::Success();
            }
            Result<void> ImportState(Span<const ScriptFieldKV>) noexcept override { return Result<void>::Success(); }
            Result<void> Reset() noexcept override { return Result<void>::Success(); }
            uint32_t CurrentVersion() const noexcept override { return 1u; }
            uint32_t BindingFailureCount() const noexcept override { return 0u; }
        };

        DeviceDesc ddesc{};
        Result<Unique<NullDevice>> devRes = NullDevice::Create(devAlloc, ddesc);
        R2D_CHECK(devRes.IsOk());
        Unique<NullDevice> dev = std::move(devRes.Value());
        FailInitSim sim;
        FailScriptHost scriptHost;
        Runtime2DApp app;

        auto makeBaseCfg = [&]() noexcept {
            Runtime2DConfig c{};
            c.allocator = alloc;
            c.device = dev.Get();
            c.simulation = &sim;
            c.scriptHost = &scriptHost;
            c.gameId = StringView("c22_05_partial_init");
            test::UseArenaHud(c);
            c.driverPolicy = DriverSelectionPolicy::ExplicitRequired;
            c.simulationMode = SimulationMode::CustomSimulation;
            c.simulationModeExplicit = true;
            c.buildId = StringView("r2d-partial-init");
            c.sessionId = UINT64_C(0xC220500000000101);
            c.requireExplicitSessionIdentity = true;
            c.enableUi = true;
            c.headless = false;
            return c;
        };

        auto checkClean = [&](const char* tag) noexcept {
            const uint64_t a = appHeap.ActiveCount();
            if (a != 0u) {
                printf("  [diag] stage=%s appHeap.ActiveCount=%llu bytes=%llu\n", tag,
                       static_cast<unsigned long long>(a), static_cast<unsigned long long>(appHeap.ActiveBytes()));
            }
            R2D_CHECK(!app.IsInitialized());
            R2D_CHECK(dev->Stats().liveResources == 0u && dev->PendingDeferredCount() == 0u);
            R2D_CHECK(a == 0u);
        };

        // Stage 0: invalid sessionId (0) rejected before allocation.
        {
            Runtime2DConfig c = makeBaseCfg();
            c.sessionId = 0u;
            R2D_CHECK(app.Initialize(c).IsErr());
            checkClean("stage0_invalid_session");
        }

        // Stage 2: bad external PNG bytes after Renderer2D created -> reverse unwind 0 leaks.
        {
            const uint8_t badPng[] = {'N', 'O', 'T', '_', 'P', 'N', 'G'};
            Runtime2DConfig c = makeBaseCfg();
            c.externalSpritePngBytes = Span<const uint8_t>(badPng, sizeof(badPng));
            R2D_CHECK(app.Initialize(c).IsErr());
            checkClean("stage2_bad_png");
        }

        // Stage 7: invalid initialLocale after UI + WindowStack + VFX + Renderer init -> reverse unwind 0 leaks.
        {
            Runtime2DConfig c = makeBaseCfg();
            c.initialLocale = StringView("zz-INVALID");
            R2D_CHECK(app.Initialize(c).IsErr());
            checkClean("stage7_bad_locale");
        }

        // Stage 8: script LoadSource fails after UI + Locale init -> reverse unwind 0 leaks.
        {
            scriptHost.failLoad = true;
            Runtime2DConfig c = makeBaseCfg();
            c.dasScriptSource = StringView("broken_script");
            R2D_CHECK(app.Initialize(c).IsErr());
            scriptHost.failLoad = false;
            checkClean("stage8_bad_script");
        }

        // Stage 10a: initial OnReset fails after Kernel + Plugins init -> reverse unwind 0 leaks.
        {
            sim.failReset = true;
            Runtime2DConfig c = makeBaseCfg();
            R2D_CHECK(app.Initialize(c).IsErr());
            sim.failReset = false;
            checkClean("stage10a_bad_reset");
        }

        // Stage 10b: initial visibilityJobHook fails at final LoadLevel step -> reverse unwind 0 leaks.
        {
            bool failVis = true;
            Runtime2DConfig c = makeBaseCfg();
            c.visibilityJobHookContext = &failVis;
            c.visibilityJobHook = [](void* raw, uint64_t, uint32_t) noexcept -> Result<void> {
                return *static_cast<bool*>(raw)
                           ? Result<void>::Failure(Error{ErrorCode::InternalError, "InitVis", "fail"})
                           : Result<void>::Success();
            };
            R2D_CHECK(app.Initialize(c).IsErr());
            checkClean("stage10b_bad_vis");
        }

        // OOM injection at progressive allocation counts during Initialize -> reverse unwind 0 leaks!
        struct OomAllocState {
            AllocatorContext base{};
            uint32_t allocIndex = 0u;
            uint32_t failAt = 0u;
            void* firstPtr = nullptr;
            uint32_t denyDeallocBudget = 0u;
            bool denyFirstPtrFree = false;
        };
        auto oomAlloc = [](void* raw, size_t size, size_t align) noexcept -> void* {
            auto* s = static_cast<OomAllocState*>(raw);
            ++s->allocIndex;
            if (s->failAt != 0u && s->allocIndex == s->failAt) {
                return nullptr;
            }
            void* p = s->base.allocate(s->base.state, size, align);
            if (s->allocIndex == 1u && p != nullptr) {
                s->firstPtr = p;
            }
            return p;
        };
        auto oomDealloc = [](void* raw, void* ptr, size_t size, size_t align) noexcept -> bool {
            auto* s = static_cast<OomAllocState*>(raw);
            if (s->denyFirstPtrFree && s->firstPtr != nullptr && ptr == s->firstPtr) {
                return false;
            }
            if (s->denyDeallocBudget > 0u) {
                --s->denyDeallocBudget;
                return false;
            }
            return s->base.deallocate(s->base.state, ptr, size, align);
        };

        const uint32_t oomPoints[] = {1u, 3u, 6u, 12u, 24u};
        for (uint32_t failPt : oomPoints) {
            OomAllocState oomState{alloc, 0u, failPt, nullptr, 0u, false};
            AllocatorContext oomCtx{&oomState, oomAlloc, oomDealloc, 8800u + failPt};
            Runtime2DConfig c = makeBaseCfg();
            c.allocator = oomCtx;
            c.sessionId = UINT64_C(0xC220500000000200) + failPt;
            R2D_CHECK(app.Initialize(c).IsErr());
            char oomTag[32]{};
            snprintf(oomTag, sizeof(oomTag), "oom_%u", failPt);
            checkClean(oomTag);
        }

        // Finally: clean Initialize + Step + Render + outer Runtime2DAppImpl retention via DrainRetainedMemory +
        // CrashMarker clean end + 0 leaks!
        {
            OomAllocState retState{alloc, 0u, 0u, nullptr, 0u, false};
            AllocatorContext retCtx{&retState, oomAlloc, oomDealloc, 8900u};
            Runtime2DConfig c = makeBaseCfg();
            c.allocator = retCtx;
            c.sessionId = UINT64_C(0xC220500000000301);
            R2D_CHECK(app.Initialize(c).IsOk());
            R2D_CHECK(retState.firstPtr != nullptr);
            R2D_CHECK(app.StepFixedTicks(2u).IsOk());
            R2D_CHECK(app.RenderFrame().IsOk());
            dev->CompleteAllSubmissions();
            R2D_CHECK(app.CrashMarker() != nullptr && app.CrashMarker()->active);

            // Reject the outer Runtime2DAppImpl free during first Shutdown -> retains raw storage safely!
            retState.denyFirstPtrFree = true;
            app.Shutdown();
            R2D_CHECK(app.HasRetainedMemory());
            R2D_CHECK(!app.IsInitialized());
            // Re-init must be refused while retained storage is pending.
            R2D_CHECK(app.Initialize(c).Code() == ErrorCode::InvalidState);

            // Re-enable outer free -> DrainRetainedMemory reclaims m_retainedImplStorage ONCE -> 0 leaks!
            retState.denyFirstPtrFree = false;
            R2D_CHECK(app.DrainRetainedMemory());
            R2D_CHECK(!app.HasRetainedMemory());
            app.Shutdown();
            checkClean("retained_drain");
        }

        printf("  c22_05_partial_init stages_tested=11 oom_points=5 retained_drain=ok\n");
    }
    R2D_CHECK(appHeap.ActiveCount() == 0u && appHeap.ActiveBytes() == 0u && appHeap.InvalidDeallocationCount() == 0u);
    R2D_CHECK(devHeap.ActiveCount() == 0u && devHeap.ActiveBytes() == 0u && devHeap.InvalidDeallocationCount() == 0u);
}
#if defined(__GNUC__) || defined(__clang__)
#define R2D_NOINLINE __attribute__((noinline))
#elif defined(_MSC_VER)
#define R2D_NOINLINE __declspec(noinline)
#else
#define R2D_NOINLINE
#endif

#if defined(NOVA_RUNTIME2D_HAS_DASCRIPT) && (NOVA_RUNTIME2D_HAS_DASCRIPT == 1)
#if defined(NOVA_RUNTIME2D_HAS_UI) && NOVA_RUNTIME2D_HAS_UI
#include "paused_ui.inc"
#endif
#include "restart_heaps.inc"
#endif

// ============================================================================
// Test 29 (TD-015): True written byte/subresource range tracking (buffers & textures)
// ============================================================================
void TestTd015ExactWrittenRangeTracking() {
    printf("[Test 29] TD-015 exact written byte/subresource range tracking (48B vs 96B, partial tex, rebind)...\n");
    HeapAllocator heap;
    AllocatorContext alloc = heap.Context();
    {
        auto devRes = MakeNullDevice(alloc);
        R2D_CHECK(devRes.IsOk());
        NullDevice& dev = *devRes.Value();

        Renderer2D r2d;
        Renderer2DConfig rcfg{};
        rcfg.allocator = alloc;
        rcfg.device = &dev;
        rcfg.width = 128u;
        rcfg.height = 128u;
        R2D_CHECK(r2d.Initialize(rcfg).IsOk());

        render::Graphics2D gfx;
        render::Batcher2D b2d;
        R2D_CHECK(gfx.Initialize(alloc, 128u, 256u, 512u).IsOk());
        R2D_CHECK(b2d.Initialize(alloc, 128u, 256u, 512u).IsOk());

        auto uploadTexRegion = [&](NullDevice& d, rhi::TextureHandle tex, uint32_t x, uint32_t y, uint32_t w,
                                   uint32_t h) noexcept -> bool {
            const uint32_t bytes = w * h * 4u;
            rhi::BufferDesc stDesc{};
            stDesc.usage = rhi::BufferUsage::CopySrc | rhi::BufferUsage::CopyDst;
            stDesc.memory = rhi::MemoryType::CPUToGPU;
            stDesc.size = bytes;
            Result<rhi::BufferHandle> st = d.CreateBuffer(stDesc);
            if (st.IsErr()) return false;
            Array<uint8_t> px(alloc);
            if (!px.Reserve(bytes)) {
                (void)d.DestroyBuffer(st.Value());
                return false;
            }
            for (uint32_t i = 0u; i < bytes; ++i) (void)px.TryPushBack(0xFFu);
            Result<void> step = d.WriteBuffer(st.Value(), 0u, px.AsSpan());
            if (step.IsOk()) {
                rhi::CommandEncoder enc;
                step = enc.Initialize(d, alloc, {});
                if (step.IsOk()) {
                    rhi::BufferTextureCopy cp{};
                    cp.buffer = st.Value();
                    cp.bufferOffset = 0u;
                    cp.bytesPerRow = w * 4u;
                    cp.rowsPerImage = h;
                    cp.texture = tex;
                    cp.origin = rhi::Origin3D{x, y, 0u};
                    cp.extent = rhi::Extent3D{w, h, 1u};
                    step = enc.CopyBufferToTexture(cp);
                }
                if (step.IsOk()) {
                    Result<rhi::CommandBuffer> cmd = enc.Finish();
                    if (cmd.IsErr()) {
                        step = cmd.GetError();
                    } else {
                        Result<rhi::SubmissionToken> sub = d.Submit(cmd.Value());
                        if (sub.IsErr()) {
                            step = sub.GetError();
                        } else {
                            step = d.WaitIdle();
                        }
                    }
                } else {
                    enc.Abort();
                }
            }
            (void)d.DestroyBuffer(st.Value());
            d.Poll();
            return step.IsOk();
        };

        // 1. External 4 KiB index buffer written ONLY [0, 48) (12 uint32 indices):
        //    - Reading 48 B (12 uint32 indices) MUST PASS.
        //    - Reading 96 B (24 uint32 indices) MUST FAIL before first WriteBuffer/Submit/Present!
        rhi::BufferDesc vbDesc{};
        vbDesc.usage = rhi::BufferUsage::Vertex | rhi::BufferUsage::CopyDst;
        vbDesc.memory = rhi::MemoryType::CPUToGPU;
        vbDesc.size = 4096u;
        Result<rhi::BufferHandle> extVbRes = dev.CreateBuffer(vbDesc);
        R2D_CHECK(extVbRes.IsOk());
        rhi::BufferDesc ibDesc{};
        ibDesc.usage = rhi::BufferUsage::Index | rhi::BufferUsage::CopyDst;
        ibDesc.memory = rhi::MemoryType::CPUToGPU;
        ibDesc.size = 4096u;
        Result<rhi::BufferHandle> extIbRes = dev.CreateBuffer(ibDesc);
        R2D_CHECK(extIbRes.IsOk());

        // Write 12 vertices (240 B) to extVb and ONLY 48 B (12 uint32 indices) to extIb.
        render::Vertex2D verts[12]{};
        for (uint32_t i = 0u; i < 12u; ++i) {
            verts[i].x = static_cast<float>(i * 4u);
            verts[i].y = static_cast<float>((i % 3u) * 8u);
            verts[i].colorRGBA = 0xFFFFFFFFu;
        }
        uint32_t idx12[12] = {0u, 1u, 2u, 3u, 4u, 5u, 6u, 7u, 8u, 9u, 10u, 11u};
        static_assert(sizeof(idx12) == 48u);
        R2D_CHECK(dev.WriteBuffer(extVbRes.Value(), 0u,
                                  Span<const uint8_t>(reinterpret_cast<const uint8_t*>(verts), sizeof(verts)))
                      .IsOk());
        R2D_CHECK(dev.WriteBuffer(extIbRes.Value(), 0u,
                                  Span<const uint8_t>(reinterpret_cast<const uint8_t*>(idx12), sizeof(idx12)))
                      .IsOk());

        // 1a. Try reading 96 B (24 uint32 indices) when only 48 B written -> MUST BE REJECTED with 0 writes / 0 submits!
        gfx.BeginFrame();
        r2d.ConfigureGraphics(gfx);
        render::Mesh2DData mesh96{};
        mesh96.vertexBuffer = extVbRes.Value();
        mesh96.indexBuffer = extIbRes.Value();
        mesh96.vertexCount = 12u;
        mesh96.indexCount = 24u;
        mesh96.indexOffset = 0u;
        mesh96.indexFormat = rhi::IndexFormat::Uint32;
        R2D_CHECK(gfx.DrawMesh(mesh96).IsOk());
        const uint64_t upBefore96 = dev.Stats().uploadBytes;
        const uint64_t subBefore96 = dev.Stats().submissionsSucceeded;
        RenderFrameStats st96{};
        R2D_CHECK(r2d.RenderFrame(gfx, b2d, rhi::ColorF{0.0f, 0.0f, 0.0f, 1.0f}, &st96).IsErr());
        R2D_CHECK(dev.Stats().uploadBytes == upBefore96);
        R2D_CHECK(dev.Stats().submissionsSucceeded == subBefore96);
        R2D_CHECK(st96.uploadBytes == 0u);
        R2D_CHECK(!r2d.LastRenderGraphTelemetry().lastPresented);

        // 1b. Read ONLY the covered 48 B (12 uint32 indices) -> MUST PASS!
        gfx.BeginFrame();
        r2d.ConfigureGraphics(gfx);
        render::Mesh2DData mesh48 = mesh96;
        mesh48.indexCount = 12u;
        R2D_CHECK(gfx.DrawMesh(mesh48).IsOk());
        R2D_CHECK(r2d.RenderFrame(gfx, b2d, rhi::ColorF{0.0f, 0.0f, 0.0f, 1.0f}).IsOk());
        dev.CompleteAllSubmissions();
        R2D_CHECK(r2d.LastRenderGraphTelemetry().lastPresented);

        // 1c. Write the second 48 B ([48, 96)) -> now 96 B read MUST PASS!
        R2D_CHECK(dev.WriteBuffer(extIbRes.Value(), 48u,
                                  Span<const uint8_t>(reinterpret_cast<const uint8_t*>(idx12), sizeof(idx12)))
                      .IsOk());
        gfx.BeginFrame();
        r2d.ConfigureGraphics(gfx);
        R2D_CHECK(gfx.DrawMesh(mesh96).IsOk());
        R2D_CHECK(r2d.RenderFrame(gfx, b2d, rhi::ColorF{0.0f, 0.0f, 0.0f, 1.0f}).IsOk());
        dev.CompleteAllSubmissions();
        R2D_CHECK(r2d.LastRenderGraphTelemetry().lastPresented);

        // 1d. Partial external vertex buffer (60 B = 3 Vertex2D written in 4 KiB buffer):
        //     - 3 vertices (60 B) PASSES; 6 vertices (120 B) REJECTED with 0 writes / 0 submits!
        Result<rhi::BufferHandle> extVbPartial = dev.CreateBuffer(vbDesc);
        R2D_CHECK(extVbPartial.IsOk());
        R2D_CHECK(dev.WriteBuffer(extVbPartial.Value(), 0u,
                                  Span<const uint8_t>(reinterpret_cast<const uint8_t*>(verts), 3u * sizeof(render::Vertex2D)))
                      .IsOk());
        gfx.BeginFrame();
        r2d.ConfigureGraphics(gfx);
        render::Mesh2DData meshVbOver = mesh48;
        meshVbOver.vertexBuffer = extVbPartial.Value();
        meshVbOver.vertexCount = 6u;
        meshVbOver.indexCount = 3u;
        R2D_CHECK(gfx.DrawMesh(meshVbOver).IsOk());
        const uint64_t upBeforeVbOver = dev.Stats().uploadBytes;
        const uint64_t subBeforeVbOver = dev.Stats().submissionsSucceeded;
        R2D_CHECK(r2d.RenderFrame(gfx, b2d, rhi::ColorF{0.0f, 0.0f, 0.0f, 1.0f}).IsErr());
        R2D_CHECK(dev.Stats().uploadBytes == upBeforeVbOver);
        R2D_CHECK(dev.Stats().submissionsSucceeded == subBeforeVbOver);

        gfx.BeginFrame();
        r2d.ConfigureGraphics(gfx);
        render::Mesh2DData meshVbOk = meshVbOver;
        meshVbOk.vertexCount = 3u;
        R2D_CHECK(gfx.DrawMesh(meshVbOk).IsOk());
        R2D_CHECK(r2d.RenderFrame(gfx, b2d, rhi::ColorF{0.0f, 0.0f, 0.0f, 1.0f}).IsOk());
        dev.CompleteAllSubmissions();

        // 2. External texture: created-only REJECTED, missing-1-row partial upload REJECTED, full coverage PASSES!
        rhi::TextureDesc extTd{};
        extTd.dimension = rhi::TextureDimension::Dim2D;
        extTd.format = rhi::Format::RGBA8Unorm;
        extTd.extent = rhi::Extent3D{4u, 4u, 1u};
        extTd.mipLevels = 1u;
        extTd.usage = rhi::TextureUsage::Sampled | rhi::TextureUsage::CopyDst;
        Result<rhi::TextureHandle> extTexRes = dev.CreateTexture(extTd);
        R2D_CHECK(extTexRes.IsOk());

        // 2a. Created-only texture -> REJECTED with 0 writes / 0 submits!
        gfx.BeginFrame();
        r2d.ConfigureGraphics(gfx);
        R2D_CHECK(gfx.DrawImage(extTexRes.Value(), Rect2(Vec2(0.0f, 0.0f), Vec2(8.0f, 8.0f)),
                                Rect2(Vec2(0.0f, 0.0f), Vec2(1.0f, 1.0f)), 0.0f, 0.5f, 0xFFFFFFFFu)
                      .IsOk());
        const uint64_t upTex0 = dev.Stats().uploadBytes;
        const uint64_t subTex0 = dev.Stats().submissionsSucceeded;
        R2D_CHECK(r2d.RenderFrame(gfx, b2d, rhi::ColorF{0.0f, 0.0f, 0.0f, 1.0f}).IsErr());
        R2D_CHECK(dev.Stats().uploadBytes == upTex0);
        R2D_CHECK(dev.Stats().submissionsSucceeded == subTex0);

        // 2b. Partial upload missing last row (rows 0..2 of 4) -> REJECTED with 0 writes / 0 submits!
        R2D_CHECK(uploadTexRegion(dev, extTexRes.Value(), 0u, 0u, 4u, 3u));
        const uint64_t upTexPart = dev.Stats().uploadBytes;
        const uint64_t subTexPart = dev.Stats().submissionsSucceeded;
        R2D_CHECK(r2d.RenderFrame(gfx, b2d, rhi::ColorF{0.0f, 0.0f, 0.0f, 1.0f}).IsErr());
        R2D_CHECK(dev.Stats().uploadBytes == upTexPart);
        R2D_CHECK(dev.Stats().submissionsSucceeded == subTexPart);

        // 2c. Complete the missing row (row 3) -> PASSES!
        R2D_CHECK(uploadTexRegion(dev, extTexRes.Value(), 0u, 3u, 4u, 1u));
        R2D_CHECK(r2d.RenderFrame(gfx, b2d, rhi::ColorF{0.0f, 0.0f, 0.0f, 1.0f}).IsOk());
        dev.CompleteAllSubmissions();

        // 2d. TD-015 CopyBufferToBuffer propagation (no false 96 B validity laundering!):
        //     4 KiB source with ONLY [0, 48) written -> CopyBufferToBuffer(src, 0, dst, 0, 96):
        //     - Reading 96 B from dst MUST FAIL before any device write/submit.
        //     - Reading 48 B from dst MUST PASS.
        //     - Completing [48, 96) in src and re-copying 96 B -> reading 96 B MUST PASS.
        auto submitCopyB2B = [&](NullDevice& d, rhi::BufferHandle src, uint64_t srcOff, rhi::BufferHandle dst,
                                 uint64_t dstOff, uint64_t sz) noexcept -> bool {
            rhi::CommandEncoder enc;
            Result<void> step = enc.Initialize(d, alloc, {});
            if (step.IsOk()) {
                step = enc.CopyBufferToBuffer(src, srcOff, dst, dstOff, sz);
            }
            if (step.IsOk()) {
                Result<rhi::CommandBuffer> cmd = enc.Finish();
                if (cmd.IsErr()) {
                    step = cmd.GetError();
                } else {
                    Result<rhi::SubmissionToken> sub = d.Submit(cmd.Value());
                    if (sub.IsErr()) {
                        step = sub.GetError();
                    } else {
                        step = d.WaitIdle();
                    }
                }
            } else {
                enc.Abort();
            }
            d.Poll();
            return step.IsOk();
        };

        auto submitCopyB2T = [&](NullDevice& d, rhi::BufferHandle src, uint64_t srcOff, rhi::TextureHandle dst,
                                 uint32_t w, uint32_t h) noexcept -> bool {
            rhi::CommandEncoder enc;
            Result<void> step = enc.Initialize(d, alloc, {});
            if (step.IsOk()) {
                rhi::BufferTextureCopy cp{};
                cp.buffer = src;
                cp.bufferOffset = srcOff;
                cp.bytesPerRow = w * 4u;
                cp.rowsPerImage = h;
                cp.texture = dst;
                cp.origin = rhi::Origin3D{0u, 0u, 0u};
                cp.extent = rhi::Extent3D{w, h, 1u};
                step = enc.CopyBufferToTexture(cp);
            }
            if (step.IsOk()) {
                Result<rhi::CommandBuffer> cmd = enc.Finish();
                if (cmd.IsErr()) {
                    step = cmd.GetError();
                } else {
                    Result<rhi::SubmissionToken> sub = d.Submit(cmd.Value());
                    if (sub.IsErr()) {
                        step = sub.GetError();
                    } else {
                        step = d.WaitIdle();
                    }
                }
            } else {
                enc.Abort();
            }
            d.Poll();
            return step.IsOk();
        };

        rhi::BufferDesc copySrcDesc{};
        copySrcDesc.usage = rhi::BufferUsage::CopySrc | rhi::BufferUsage::CopyDst;
        copySrcDesc.memory = rhi::MemoryType::CPUToGPU;
        copySrcDesc.size = 4096u;
        Result<rhi::BufferHandle> copySrcRes = dev.CreateBuffer(copySrcDesc);
        Result<rhi::BufferHandle> copyDst48Res = dev.CreateBuffer(ibDesc);
        Result<rhi::BufferHandle> copyDst96Res = dev.CreateBuffer(ibDesc);
        R2D_CHECK(copySrcRes.IsOk() && copyDst48Res.IsOk() && copyDst96Res.IsOk());

        // Write ONLY [0, 48) into copySrc.
        R2D_CHECK(dev.WriteBuffer(copySrcRes.Value(), 0u,
                                  Span<const uint8_t>(reinterpret_cast<const uint8_t*>(idx12), sizeof(idx12)))
                      .IsOk());

        // Positive 48 B copy: dst48 receives [0, 48) -> reading 48 B succeeds, 96 B fails.
        R2D_CHECK(submitCopyB2B(dev, copySrcRes.Value(), 0u, copyDst48Res.Value(), 0u, 48u));
        R2D_CHECK(dev.IsBufferRangeWritten(copyDst48Res.Value(), 0u, 48u));
        R2D_CHECK(!dev.IsBufferRangeWritten(copyDst48Res.Value(), 0u, 96u));
        gfx.BeginFrame();
        r2d.ConfigureGraphics(gfx);
        render::Mesh2DData meshCopy48 = mesh48;
        meshCopy48.indexBuffer = copyDst48Res.Value();
        meshCopy48.indexCount = 12u;
        R2D_CHECK(gfx.DrawMesh(meshCopy48).IsOk());
        R2D_CHECK(r2d.RenderFrame(gfx, b2d, rhi::ColorF{0.0f, 0.0f, 0.0f, 1.0f}).IsOk());
        dev.CompleteAllSubmissions();
        R2D_CHECK(r2d.LastRenderGraphTelemetry().lastPresented);

        // Independent uninitialized dst96: CopyBufferToBuffer(src, 0, dst96, 0, 96) when src only has [0, 48):
        // MUST NOT launder [48, 96) as valid!
        R2D_CHECK(submitCopyB2B(dev, copySrcRes.Value(), 0u, copyDst96Res.Value(), 0u, 96u));
        R2D_CHECK(dev.IsBufferRangeWritten(copyDst96Res.Value(), 0u, 48u));
        R2D_CHECK(!dev.IsBufferRangeWritten(copyDst96Res.Value(), 0u, 96u));

        gfx.BeginFrame();
        r2d.ConfigureGraphics(gfx);
        render::Mesh2DData meshCopy96 = mesh96;
        meshCopy96.indexBuffer = copyDst96Res.Value();
        meshCopy96.indexCount = 24u;
        R2D_CHECK(gfx.DrawMesh(meshCopy96).IsOk());
        const uint64_t upCopy96 = dev.Stats().uploadBytes;
        const uint64_t subCopy96 = dev.Stats().submissionsSucceeded;
        RenderFrameStats stCopy96{};
        R2D_CHECK(r2d.RenderFrame(gfx, b2d, rhi::ColorF{0.0f, 0.0f, 0.0f, 1.0f}, &stCopy96).IsErr());
        R2D_CHECK(dev.Stats().uploadBytes == upCopy96);
        R2D_CHECK(dev.Stats().submissionsSucceeded == subCopy96);
        R2D_CHECK(stCopy96.uploadBytes == 0u);
        R2D_CHECK(!r2d.LastRenderGraphTelemetry().lastPresented);

        // Reading only the propagated 48 B from copyDst96 MUST SUCCEED.
        gfx.BeginFrame();
        r2d.ConfigureGraphics(gfx);
        render::Mesh2DData meshCopy96Half = meshCopy96;
        meshCopy96Half.indexCount = 12u;
        R2D_CHECK(gfx.DrawMesh(meshCopy96Half).IsOk());
        R2D_CHECK(r2d.RenderFrame(gfx, b2d, rhi::ColorF{0.0f, 0.0f, 0.0f, 1.0f}).IsOk());
        dev.CompleteAllSubmissions();
        R2D_CHECK(r2d.LastRenderGraphTelemetry().lastPresented);

        // Complete [48, 96) in copySrc, re-copy 96 B to copyDst96 -> reading 96 B MUST SUCCEED!
        R2D_CHECK(dev.WriteBuffer(copySrcRes.Value(), 48u,
                                  Span<const uint8_t>(reinterpret_cast<const uint8_t*>(idx12), sizeof(idx12)))
                      .IsOk());
        R2D_CHECK(submitCopyB2B(dev, copySrcRes.Value(), 0u, copyDst96Res.Value(), 0u, 96u));
        R2D_CHECK(dev.IsBufferRangeWritten(copyDst96Res.Value(), 0u, 96u));
        gfx.BeginFrame();
        r2d.ConfigureGraphics(gfx);
        R2D_CHECK(gfx.DrawMesh(meshCopy96).IsOk());
        R2D_CHECK(r2d.RenderFrame(gfx, b2d, rhi::ColorF{0.0f, 0.0f, 0.0f, 1.0f}).IsOk());
        dev.CompleteAllSubmissions();
        R2D_CHECK(r2d.LastRenderGraphTelemetry().lastPresented);

        // 2e. TD-015 in-stream order distinction (copy-before-write vs write-before-copy) & texture copy propagation:
        Result<rhi::BufferHandle> stageMidBad = dev.CreateBuffer(copySrcDesc);
        Result<rhi::BufferHandle> dstOrderBad = dev.CreateBuffer(ibDesc);
        Result<rhi::BufferHandle> stageMidGood = dev.CreateBuffer(copySrcDesc);
        Result<rhi::BufferHandle> dstOrderGood = dev.CreateBuffer(ibDesc);
        R2D_CHECK(stageMidBad.IsOk() && dstOrderBad.IsOk() && stageMidGood.IsOk() && dstOrderGood.IsOk());

        // Single stream: copy(stageMidBad -> dstOrderBad) BEFORE filling stageMidBad -> dstOrderBad stays invalid!
        {
            rhi::CommandEncoder enc;
            R2D_CHECK(enc.Initialize(dev, alloc, {}).IsOk());
            R2D_CHECK(enc.CopyBufferToBuffer(stageMidBad.Value(), 0u, dstOrderBad.Value(), 0u, 96u).IsOk());
            R2D_CHECK(enc.CopyBufferToBuffer(copySrcRes.Value(), 0u, stageMidBad.Value(), 0u, 96u).IsOk());
            Result<rhi::CommandBuffer> cmd = enc.Finish();
            R2D_CHECK(cmd.IsOk());
            R2D_CHECK(dev.Submit(cmd.Value()).IsOk());
            R2D_CHECK(dev.WaitIdle().IsOk());
            dev.Poll();
        }
        R2D_CHECK(dev.IsBufferRangeWritten(stageMidBad.Value(), 0u, 96u));
        R2D_CHECK(!dev.IsBufferRangeWritten(dstOrderBad.Value(), 0u, 96u));
        gfx.BeginFrame();
        r2d.ConfigureGraphics(gfx);
        render::Mesh2DData meshOrderBad = mesh96;
        meshOrderBad.indexBuffer = dstOrderBad.Value();
        R2D_CHECK(gfx.DrawMesh(meshOrderBad).IsOk());
        const uint64_t upOrderBad = dev.Stats().uploadBytes;
        const uint64_t subOrderBad = dev.Stats().submissionsSucceeded;
        R2D_CHECK(r2d.RenderFrame(gfx, b2d, rhi::ColorF{0.0f, 0.0f, 0.0f, 1.0f}).IsErr());
        R2D_CHECK(dev.Stats().uploadBytes == upOrderBad);
        R2D_CHECK(dev.Stats().submissionsSucceeded == subOrderBad);

        // Single stream: fill stageMidGood FIRST, THEN copy(stageMidGood -> dstOrderGood) -> dstOrderGood valid!
        {
            rhi::CommandEncoder enc;
            R2D_CHECK(enc.Initialize(dev, alloc, {}).IsOk());
            R2D_CHECK(enc.CopyBufferToBuffer(copySrcRes.Value(), 0u, stageMidGood.Value(), 0u, 96u).IsOk());
            R2D_CHECK(enc.CopyBufferToBuffer(stageMidGood.Value(), 0u, dstOrderGood.Value(), 0u, 96u).IsOk());
            Result<rhi::CommandBuffer> cmd = enc.Finish();
            R2D_CHECK(cmd.IsOk());
            R2D_CHECK(dev.Submit(cmd.Value()).IsOk());
            R2D_CHECK(dev.WaitIdle().IsOk());
            dev.Poll();
        }
        R2D_CHECK(dev.IsBufferRangeWritten(dstOrderGood.Value(), 0u, 96u));
        gfx.BeginFrame();
        r2d.ConfigureGraphics(gfx);
        render::Mesh2DData meshOrderGood = mesh96;
        meshOrderGood.indexBuffer = dstOrderGood.Value();
        R2D_CHECK(gfx.DrawMesh(meshOrderGood).IsOk());
        R2D_CHECK(r2d.RenderFrame(gfx, b2d, rhi::ColorF{0.0f, 0.0f, 0.0f, 1.0f}).IsOk());
        dev.CompleteAllSubmissions();

        // External texture copy propagation: unwritten / partial staging buffer & copy-before-fill MUST NOT validate!
        rhi::BufferDesc texStageDesc{};
        texStageDesc.usage = rhi::BufferUsage::CopySrc | rhi::BufferUsage::CopyDst;
        texStageDesc.memory = rhi::MemoryType::CPUToGPU;
        texStageDesc.size = 64u; // 4x4 RGBA8
        Result<rhi::TextureHandle> copyTexRes = dev.CreateTexture(extTd);
        Result<rhi::TextureHandle> copyTexDirectRes = dev.CreateTexture(extTd);
        Result<rhi::BufferHandle> texStageUninit = dev.CreateBuffer(texStageDesc);
        Result<rhi::BufferHandle> texStagePartial = dev.CreateBuffer(texStageDesc);
        Result<rhi::BufferHandle> texStageFull = dev.CreateBuffer(texStageDesc);
        Result<rhi::BufferHandle> texStageOrderBad = dev.CreateBuffer(texStageDesc);
        Result<rhi::BufferHandle> texStageOrderGood = dev.CreateBuffer(texStageDesc);
        R2D_CHECK(copyTexRes.IsOk() && copyTexDirectRes.IsOk() && texStageUninit.IsOk() && texStagePartial.IsOk() &&
                  texStageFull.IsOk() && texStageOrderBad.IsOk() && texStageOrderGood.IsOk());

        uint8_t fullPixels[64]{};
        memset(fullPixels, 0xCC, sizeof(fullPixels));
        R2D_CHECK(dev.WriteBuffer(texStageFull.Value(), 0u, Span<const uint8_t>(fullPixels, sizeof(fullPixels))).IsOk());

        // Copy from unwritten staging buffer -> texture stays invalid!
        R2D_CHECK(submitCopyB2T(dev, texStageUninit.Value(), 0u, copyTexRes.Value(), 4u, 4u));
        R2D_CHECK(!dev.IsTextureSubresourceWritten(copyTexRes.Value(), 0u, 0u));
        gfx.BeginFrame();
        r2d.ConfigureGraphics(gfx);
        R2D_CHECK(gfx.DrawImage(copyTexRes.Value(), Rect2(Vec2(0.0f, 0.0f), Vec2(8.0f, 8.0f)),
                                Rect2(Vec2(0.0f, 0.0f), Vec2(1.0f, 1.0f)), 0.0f, 0.5f, 0xFFFFFFFFu)
                      .IsOk());
        const uint64_t upTexUninit = dev.Stats().uploadBytes;
        const uint64_t subTexUninit = dev.Stats().submissionsSucceeded;
        R2D_CHECK(r2d.RenderFrame(gfx, b2d, rhi::ColorF{0.0f, 0.0f, 0.0f, 1.0f}).IsErr());
        R2D_CHECK(dev.Stats().uploadBytes == upTexUninit);
        R2D_CHECK(dev.Stats().submissionsSucceeded == subTexUninit);

        // Copy from partial staging buffer (only 32 of 64 B written) -> texture stays invalid!
        R2D_CHECK(dev.WriteBuffer(texStagePartial.Value(), 0u, Span<const uint8_t>(fullPixels, 32u)).IsOk());
        R2D_CHECK(submitCopyB2T(dev, texStagePartial.Value(), 0u, copyTexRes.Value(), 4u, 4u));
        R2D_CHECK(!dev.IsTextureSubresourceWritten(copyTexRes.Value(), 0u, 0u));
        const uint64_t upTexPartialCopy = dev.Stats().uploadBytes;
        const uint64_t subTexPartialCopy = dev.Stats().submissionsSucceeded;
        R2D_CHECK(r2d.RenderFrame(gfx, b2d, rhi::ColorF{0.0f, 0.0f, 0.0f, 1.0f}).IsErr());
        R2D_CHECK(dev.Stats().uploadBytes == upTexPartialCopy);
        R2D_CHECK(dev.Stats().submissionsSucceeded == subTexPartialCopy);

        // Single stream copy-before-fill to texture -> texture stays invalid!
        {
            rhi::CommandEncoder enc;
            R2D_CHECK(enc.Initialize(dev, alloc, {}).IsOk());
            rhi::BufferTextureCopy cp{};
            cp.buffer = texStageOrderBad.Value();
            cp.bufferOffset = 0u;
            cp.bytesPerRow = 16u;
            cp.rowsPerImage = 4u;
            cp.texture = copyTexRes.Value();
            cp.origin = rhi::Origin3D{0u, 0u, 0u};
            cp.extent = rhi::Extent3D{4u, 4u, 1u};
            R2D_CHECK(enc.CopyBufferToTexture(cp).IsOk());
            R2D_CHECK(enc.CopyBufferToBuffer(texStageFull.Value(), 0u, texStageOrderBad.Value(), 0u, 64u).IsOk());
            Result<rhi::CommandBuffer> cmd = enc.Finish();
            R2D_CHECK(cmd.IsOk());
            R2D_CHECK(dev.Submit(cmd.Value()).IsOk());
            R2D_CHECK(dev.WaitIdle().IsOk());
            dev.Poll();
        }
        R2D_CHECK(!dev.IsTextureSubresourceWritten(copyTexRes.Value(), 0u, 0u));
        const uint64_t upTexOrderBad = dev.Stats().uploadBytes;
        const uint64_t subTexOrderBad = dev.Stats().submissionsSucceeded;
        R2D_CHECK(r2d.RenderFrame(gfx, b2d, rhi::ColorF{0.0f, 0.0f, 0.0f, 1.0f}).IsErr());
        R2D_CHECK(dev.Stats().uploadBytes == upTexOrderBad);
        R2D_CHECK(dev.Stats().submissionsSucceeded == subTexOrderBad);

        // Single stream fill-before-copy to texture -> texture becomes valid and Renderer2D PASSES!
        {
            rhi::CommandEncoder enc;
            R2D_CHECK(enc.Initialize(dev, alloc, {}).IsOk());
            R2D_CHECK(enc.CopyBufferToBuffer(texStageFull.Value(), 0u, texStageOrderGood.Value(), 0u, 64u).IsOk());
            rhi::BufferTextureCopy cp{};
            cp.buffer = texStageOrderGood.Value();
            cp.bufferOffset = 0u;
            cp.bytesPerRow = 16u;
            cp.rowsPerImage = 4u;
            cp.texture = copyTexRes.Value();
            cp.origin = rhi::Origin3D{0u, 0u, 0u};
            cp.extent = rhi::Extent3D{4u, 4u, 1u};
            R2D_CHECK(enc.CopyBufferToTexture(cp).IsOk());
            Result<rhi::CommandBuffer> cmd = enc.Finish();
            R2D_CHECK(cmd.IsOk());
            R2D_CHECK(dev.Submit(cmd.Value()).IsOk());
            R2D_CHECK(dev.WaitIdle().IsOk());
            dev.Poll();
        }
        R2D_CHECK(dev.IsTextureSubresourceWritten(copyTexRes.Value(), 0u, 0u));
        R2D_CHECK(r2d.RenderFrame(gfx, b2d, rhi::ColorF{0.0f, 0.0f, 0.0f, 1.0f}).IsOk());
        dev.CompleteAllSubmissions();

        // Direct full write into texStagePartial ([32, 64)) before CopyBufferToTexture -> valid!
        R2D_CHECK(dev.WriteBuffer(texStagePartial.Value(), 32u, Span<const uint8_t>(fullPixels + 32u, 32u)).IsOk());
        R2D_CHECK(submitCopyB2T(dev, texStagePartial.Value(), 0u, copyTexDirectRes.Value(), 4u, 4u));
        R2D_CHECK(dev.IsTextureSubresourceWritten(copyTexDirectRes.Value(), 0u, 0u));
        gfx.BeginFrame();
        r2d.ConfigureGraphics(gfx);
        R2D_CHECK(gfx.DrawImage(copyTexDirectRes.Value(), Rect2(Vec2(0.0f, 0.0f), Vec2(8.0f, 8.0f)),
                                Rect2(Vec2(0.0f, 0.0f), Vec2(1.0f, 1.0f)), 0.0f, 0.5f, 0xFFFFFFFFu)
                      .IsOk());
        R2D_CHECK(r2d.RenderFrame(gfx, b2d, rhi::ColorF{0.0f, 0.0f, 0.0f, 1.0f}).IsOk());
        dev.CompleteAllSubmissions();

        r2d.ReleaseExternalTextureViews();
        R2D_CHECK(dev.DestroyBuffer(copySrcRes.Value()).IsOk());
        R2D_CHECK(dev.DestroyBuffer(copyDst48Res.Value()).IsOk());
        R2D_CHECK(dev.DestroyBuffer(copyDst96Res.Value()).IsOk());
        R2D_CHECK(dev.DestroyBuffer(stageMidBad.Value()).IsOk());
        R2D_CHECK(dev.DestroyBuffer(dstOrderBad.Value()).IsOk());
        R2D_CHECK(dev.DestroyBuffer(stageMidGood.Value()).IsOk());
        R2D_CHECK(dev.DestroyBuffer(dstOrderGood.Value()).IsOk());
        R2D_CHECK(dev.DestroyBuffer(texStageUninit.Value()).IsOk());
        R2D_CHECK(dev.DestroyBuffer(texStagePartial.Value()).IsOk());
        R2D_CHECK(dev.DestroyBuffer(texStageFull.Value()).IsOk());
        R2D_CHECK(dev.DestroyBuffer(texStageOrderBad.Value()).IsOk());
        R2D_CHECK(dev.DestroyBuffer(texStageOrderGood.Value()).IsOk());
        R2D_CHECK(dev.DestroyTexture(copyTexRes.Value()).IsOk());
        R2D_CHECK(dev.DestroyTexture(copyTexDirectRes.Value()).IsOk());

        // 3. New device rebuild (RebindDevice): unuploaded texture on fresh device MUST be rejected!
        auto dev2Res = MakeNullDevice(alloc);
        R2D_CHECK(dev2Res.IsOk());
        NullDevice& dev2 = *dev2Res.Value();
        r2d.ReleaseExternalTextureViews();
        R2D_CHECK(dev.DestroyBuffer(extVbRes.Value()).IsOk());
        R2D_CHECK(dev.DestroyBuffer(extIbRes.Value()).IsOk());
        R2D_CHECK(dev.DestroyBuffer(extVbPartial.Value()).IsOk());
        R2D_CHECK(dev.DestroyTexture(extTexRes.Value()).IsOk());
        R2D_CHECK(r2d.RebindDevice(&dev2).IsOk());

        Result<rhi::TextureHandle> freshTex = dev2.CreateTexture(extTd);
        R2D_CHECK(freshTex.IsOk());
        gfx.BeginFrame();
        r2d.ConfigureGraphics(gfx);
        R2D_CHECK(gfx.DrawImage(freshTex.Value(), Rect2(Vec2(0.0f, 0.0f), Vec2(8.0f, 8.0f)),
                                Rect2(Vec2(0.0f, 0.0f), Vec2(1.0f, 1.0f)), 0.0f, 0.5f, 0xFFFFFFFFu)
                      .IsOk());
        const uint64_t upRebind = dev2.Stats().uploadBytes;
        const uint64_t subRebind = dev2.Stats().submissionsSucceeded;
        R2D_CHECK(r2d.RenderFrame(gfx, b2d, rhi::ColorF{0.0f, 0.0f, 0.0f, 1.0f}).IsErr());
        R2D_CHECK(dev2.Stats().uploadBytes == upRebind);
        R2D_CHECK(dev2.Stats().submissionsSucceeded == subRebind);

        R2D_CHECK(uploadTexRegion(dev2, freshTex.Value(), 0u, 0u, 4u, 4u));
        R2D_CHECK(r2d.RenderFrame(gfx, b2d, rhi::ColorF{0.0f, 0.0f, 0.0f, 1.0f}).IsOk());
        dev2.CompleteAllSubmissions();

        r2d.ReleaseExternalTextureViews();
        R2D_CHECK(dev2.DestroyTexture(freshTex.Value()).IsOk());
        r2d.Shutdown();
        R2D_CHECK(dev.LiveBufferCount() == 0u && dev.LiveTextureCount() == 0u);
        R2D_CHECK(dev2.LiveBufferCount() == 0u && dev2.LiveTextureCount() == 0u);
    }
    R2D_CHECK(heap.ActiveCount() == 0u && heap.ActiveBytes() == 0u && heap.InvalidDeallocationCount() == 0u);
}

// ============================================================================
// Test 30 (TD-014): Whole-frame preflight, zero writes/submits on bad tail & zero double-upload
// ============================================================================
void TestTd014WholeFramePreflightAndNoDoubleUpload() {
    printf("[Test 30] TD-014 whole-frame preflight, zero writes/submits on bad tail & zero double-upload...\n");
    HeapAllocator heap;
    AllocatorContext alloc = heap.Context();
    {
        // Use a device with bounded 64 KiB UploadRing (large enough for 96x96 sprite init = 36 KiB,
        // small enough that 1500 quads = 72 KiB exceeds UploadRing budget deterministically!).
        rhi::DeviceDesc ddesc{};
        ddesc.backend = rhi::BackendType::Null;
        ddesc.uploadRingBytes = 64u * 1024u;
        Result<Unique<NullDevice>> devRes = NullDevice::Create(alloc, ddesc);
        R2D_CHECK(devRes.IsOk());
        NullDevice& dev = *devRes.Value();

        Renderer2D r2d;
        Renderer2DConfig rcfg{};
        rcfg.allocator = alloc;
        rcfg.device = &dev;
        rcfg.width = 128u;
        rcfg.height = 128u;
        R2D_CHECK(r2d.Initialize(rcfg).IsOk());

        render::Graphics2D gfx;
        render::Batcher2D b2d;
        R2D_CHECK(gfx.Initialize(alloc, 2048u, 256u, 512u).IsOk());
        R2D_CHECK(b2d.Initialize(alloc, 2048u, 256u, 512u).IsOk());

        // 1. Hot-path exact single-upload verification (NO double-upload between autoFlushPlannedUploads & preSubmitFn).
        gfx.BeginFrame();
        r2d.ConfigureGraphics(gfx);
        R2D_CHECK(gfx.DrawRect(Rect2(Vec2(4.0f, 4.0f), Vec2(16.0f, 16.0f)), 0xFF00FF00u).IsOk());
        const uint64_t upBefore1 = dev.Stats().uploadBytes;
        RenderFrameStats st1{};
        R2D_CHECK(r2d.RenderFrame(gfx, b2d, rhi::ColorF{0.0f, 0.0f, 0.0f, 1.0f}, &st1).IsOk());
        dev.CompleteAllSubmissions();
        const uint64_t deltaUp1 = dev.Stats().uploadBytes - upBefore1;
        uint64_t expectedUp1 = 0u;
        for (size_t i = 0u; i < b2d.Uploads().Size(); ++i) {
            expectedUp1 += static_cast<uint64_t>(b2d.Uploads()[i].bytes.Size());
        }
        R2D_CHECK(expectedUp1 > 0u);
        R2D_CHECK(deltaUp1 == expectedUp1);
        R2D_CHECK(st1.uploadBytes == expectedUp1);

        // 2. Predictable bad tail (2-segment frame whose planned uploads exceed 64 KiB UploadRing capacity):
        //    Whole-frame preflight MUST reject with 0 WriteBuffer / 0 uploadBytes / 0 Submit / 0 Present / 0 leaked reservation!
        gfx.BeginFrame();
        r2d.ConfigureGraphics(gfx);
        for (uint32_t q = 0u; q < 1500u; ++q) {
            R2D_CHECK(gfx.DrawRect(Rect2(Vec2(static_cast<float>(q % 64u), static_cast<float>(q / 64u)),
                                         Vec2(2.0f, 2.0f)),
                                   0xFFFFFFFFu)
                          .IsOk());
        }
        r2d.SetRenderGraphFaultMode(RenderGraphFaultMode::ForceTwoSegmentSplit);
        const uint64_t upBeforeOver = dev.Stats().uploadBytes;
        const uint64_t subBeforeOver = dev.Stats().submissionsSucceeded;
        const uint64_t presBeforeOver = dev.Stats().swapchainPresents;
        RenderFrameStats stOver{};
        const Result<void> overRes = r2d.RenderFrame(gfx, b2d, rhi::ColorF{0.0f, 0.0f, 0.0f, 1.0f}, &stOver);
        R2D_CHECK(overRes.Code() == ErrorCode::OutOfCapacity);
        R2D_CHECK(dev.Stats().uploadBytes == upBeforeOver);
        R2D_CHECK(dev.Stats().submissionsSucceeded == subBeforeOver);
        R2D_CHECK(dev.Stats().swapchainPresents == presBeforeOver);
        R2D_CHECK(stOver.uploadBytes == 0u);
        R2D_CHECK(!r2d.LastRenderGraphTelemetry().lastPresented);

        // Verify NO preflight reservation leaked: immediate next valid 2-segment frame MUST succeed!
        gfx.BeginFrame();
        r2d.ConfigureGraphics(gfx);
        R2D_CHECK(gfx.DrawRect(Rect2(Vec2(8.0f, 8.0f), Vec2(16.0f, 16.0f)), 0xFF0000FFu).IsOk());
        R2D_CHECK(r2d.RenderFrame(gfx, b2d, rhi::ColorF{0.0f, 0.0f, 0.0f, 1.0f}).IsOk());
        dev.CompleteAllSubmissions();
        R2D_CHECK(r2d.LastRenderGraphTelemetry().lastTotalSegments == 2u);
        R2D_CHECK(r2d.LastRenderGraphTelemetry().lastSucceededSegments == 2u);
        R2D_CHECK(r2d.LastRenderGraphTelemetry().lastPresented);

        // 3. Mid-execution failure (segment 0 commits, segment 1 fails pre-submit):
        //    Retains segment 0 prefix token, forbids partial present, pins in-flight slot until fence completes!
        r2d.SetRenderGraphFaultMode(RenderGraphFaultMode::FailSecondSegmentPreSubmit);
        const uint64_t subBeforeMid = dev.Stats().submissionsSucceeded;
        R2D_CHECK(r2d.RenderFrame(gfx, b2d, rhi::ColorF{0.0f, 0.0f, 0.0f, 1.0f}).IsErr());
        const RenderGraphTelemetry telMid = r2d.LastRenderGraphTelemetry();
        R2D_CHECK(dev.Stats().submissionsSucceeded == subBeforeMid + 1u);
        R2D_CHECK(telMid.lastSucceededSegments == 1u && telMid.lastFailedSegmentIndex == 1u);
        R2D_CHECK(telMid.lastValidPrefixToken.IsValid());
        R2D_CHECK(!telMid.lastPresented);
        // Complete prefix token & clear fault -> recovery frame succeeds cleanly!
        dev.CompleteSubmissionsUpTo(telMid.lastValidPrefixToken.value);
        r2d.SetRenderGraphFaultMode(RenderGraphFaultMode::None);
        R2D_CHECK(r2d.RenderFrame(gfx, b2d, rhi::ColorF{0.0f, 0.0f, 0.0f, 1.0f}).IsOk());
        dev.CompleteAllSubmissions();
        R2D_CHECK(r2d.LastRenderGraphTelemetry().lastPresented);

        r2d.Shutdown();
        R2D_CHECK(dev.LiveBufferCount() == 0u && dev.LiveTextureCount() == 0u);
    }
    R2D_CHECK(heap.ActiveCount() == 0u && heap.ActiveBytes() == 0u && heap.InvalidDeallocationCount() == 0u);
}

// ============================================================================
// Test 31 (TD-016): Transactional window-stack operations on step/PostUpdate failure
// ============================================================================
#if defined(NOVA_RUNTIME2D_HAS_UI) && NOVA_RUNTIME2D_HAS_UI
void TestTd016TransactionalWindowStackOperations() {
    printf("[Test 31] TD-016 transactional window-stack ops (duplicate ID, 2 windows + Modal + PostUpdate fail)...\n");
    HeapAllocator heap;
    AllocatorContext alloc = heap.Context();
    {
        struct Td016ScriptHost final : public IScriptHost2D {
            enum class Mode : uint8_t {
                Idle = 0u,
                SingleValidPush,
                DupIdInOneStep,
                TwoDistinctModalAndVfx,
                OpenShopModal,
                CloseReopenShopMissingRml,
                CloseReopenShopValid,
            };
            Mode mode = Mode::Idle;
            int64_t uiActionFires = 0;
            int64_t shopValidCommits = 0;
            uint32_t lastSeenReceiptCount = 0u;
            IScriptWorldContext::PresentationReceiptSummary lastSeenReceipt0{};
            uint32_t version = 1u;

            Result<void> LoadSource(StringView, StringView) noexcept override {
                ++version;
                return Result<void>::Success();
            }
            Result<void> TryReload(StringView, StringView) noexcept override {
                ++version;
                return Result<void>::Success();
            }
            Result<void> Step(const ScriptTickInput&, ScriptTickOutput& out) noexcept override {
                out.scriptVersion = version;
                return Result<void>::Success();
            }
            Result<void> ExportState(Span<ScriptFieldKV> outFields, uint32_t& outCount) const noexcept override {
                if (outFields.Size() < 2u) {
                    return Result<void>::Failure(Error{ErrorCode::OutOfCapacity, "TD016", "small"});
                }
                outFields[0] = ScriptFieldKV{301u, uiActionFires};
                outFields[1] = ScriptFieldKV{302u, shopValidCommits};
                outCount = 2u;
                return Result<void>::Success();
            }
            Result<void> ImportState(Span<const ScriptFieldKV> fields) noexcept override {
                for (size_t i = 0u; i < fields.Size(); ++i) {
                    if (fields[i].fieldId == 301u) uiActionFires = fields[i].value;
                    if (fields[i].fieldId == 302u) shopValidCommits = fields[i].value;
                }
                return Result<void>::Success();
            }
            Result<void> Reset() noexcept override {
                uiActionFires = 0;
                shopValidCommits = 0;
                lastSeenReceiptCount = 0u;
                lastSeenReceipt0 = IScriptWorldContext::PresentationReceiptSummary{};
                return Result<void>::Success();
            }
            uint32_t CurrentVersion() const noexcept override { return version; }
            uint32_t BindingFailureCount() const noexcept override { return 0u; }
            uint64_t BoundTypeGuid() const noexcept override { return UINT64_C(0x7D01600000000001); }
            bool SupportsWorldContext() const noexcept override { return true; }
            Result<void> ResetWorld(IScriptWorldContext& world) noexcept override {
                uiActionFires = 0;
                shopValidCommits = 0;
                lastSeenReceiptCount = 0u;
                lastSeenReceipt0 = IScriptWorldContext::PresentationReceiptSummary{};
                Result<void> r = world.WriteFieldI64(BoundTypeGuid(), 301u, 0);
                if (r.IsErr()) return r;
                return world.WriteFieldI64(BoundTypeGuid(), 302u, 0);
            }
            Result<void> StepWorld(IScriptWorldContext& world) noexcept override {
                lastSeenReceiptCount = world.ActivePresentationReceiptCount();
                lastSeenReceipt0 = IScriptWorldContext::PresentationReceiptSummary{};
                if (lastSeenReceiptCount > 0u) {
                    (void)world.ReadActivePresentationReceiptAt(0u, lastSeenReceipt0);
                }

                const Result<int64_t> prevFires = world.ReadFieldI64(BoundTypeGuid(), 301u, 0);
                if (prevFires.IsErr()) return prevFires.GetError();
                const int64_t nextFires = prevFires.Value() + static_cast<int64_t>(world.UiActionEventCount());
                Result<void> wf = world.WriteFieldI64(BoundTypeGuid(), 301u, nextFires);
                if (wf.IsErr()) return wf;
                uiActionFires = nextFires;
                static constexpr char kWinARml[] =
                    "<rml><head><title>WinA</title></head><body><div id=\"a\">WinA</div></body></rml>";
                static constexpr char kWinBRml[] =
                    "<rml><head><title>WinB</title></head><body><div id=\"b\">WinB</div></body></rml>";
                static constexpr char kShopModalRml[] =
                    "<rml><head></head><body><input id=\"shop_input\" type=\"text\"/></body></rml>";
                static constexpr char kShopOverlayRml[] =
                    "<rml><head><title>ShopV2</title></head><body><div id=\"shop_v2\">ShopV2</div></body></rml>";

                if (mode == Mode::SingleValidPush) {
                    ScriptUiWindowCommand cmd{};
                    cmd.kind = ScriptUiWindowCommandKind::Push;
                    cmd.layerMode = UiLayerMode::Overlay;
                    cmd.windowId = StringView("td016_single");
                    cmd.rmlAssetOrContent = StringView(kWinARml);
                    cmd.isInlineRml = true;
                    Result<void> r = world.StageUiWindowCommand(cmd);
                    if (r.IsErr()) return r;
                    return world.StageUiBindInt32(StringView("hud"), StringView("score"), 111);
                }
                if (mode == Mode::DupIdInOneStep) {
                    ScriptUiWindowCommand cmd1{};
                    cmd1.kind = ScriptUiWindowCommandKind::Push;
                    cmd1.layerMode = UiLayerMode::Modal;
                    cmd1.windowId = StringView("td016_dup");
                    cmd1.rmlAssetOrContent = StringView(kWinARml);
                    cmd1.isInlineRml = true;
                    Result<void> r = world.StageUiWindowCommand(cmd1);
                    if (r.IsErr()) return r;
                    r = world.StageUiBindInt32(StringView("hud"), StringView("score"), 777);
                    if (r.IsErr()) return r;
                    ScriptUiWindowCommand cmd2 = cmd1;
                    cmd2.layerMode = UiLayerMode::Overlay;
                    cmd2.rmlAssetOrContent = StringView(kWinBRml);
                    return world.StageUiWindowCommand(cmd2);
                }
                if (mode == Mode::TwoDistinctModalAndVfx) {
                    ScriptUiWindowCommand cmdA{};
                    cmdA.kind = ScriptUiWindowCommandKind::Push;
                    cmdA.layerMode = UiLayerMode::Overlay;
                    cmdA.windowId = StringView("td016_win_a");
                    cmdA.rmlAssetOrContent = StringView(kWinARml);
                    cmdA.isInlineRml = true;
                    Result<void> r = world.StageUiWindowCommand(cmdA);
                    if (r.IsErr()) return r;
                    ScriptUiWindowCommand cmdB{};
                    cmdB.kind = ScriptUiWindowCommandKind::Push;
                    cmdB.layerMode = UiLayerMode::Modal;
                    cmdB.windowId = StringView("td016_win_b");
                    cmdB.rmlAssetOrContent = StringView(kWinBRml);
                    cmdB.isInlineRml = true;
                    r = world.StageUiWindowCommand(cmdB);
                    if (r.IsErr()) return r;
                    r = world.StageUiBindInt32(StringView("hud"), StringView("score"), 999);
                    if (r.IsErr()) return r;
                    ScriptVfxEventRequest vfx{};
                    vfx.x = 64.0f;
                    vfx.y = 64.0f;
                    vfx.burstCount = 4u;
                    return world.StageVfxEvent(vfx);
                }
                if (mode == Mode::OpenShopModal) {
                    ScriptUiWindowCommand cmd{};
                    cmd.kind = ScriptUiWindowCommandKind::Push;
                    cmd.layerMode = UiLayerMode::Modal;
                    cmd.windowId = StringView("shop_w");
                    cmd.rmlAssetOrContent = StringView(kShopModalRml);
                    cmd.defaultFocusElementId = StringView("shop_input");
                    cmd.isInlineRml = true;
                    return world.StageUiWindowCommand(cmd);
                }
                if (mode == Mode::CloseReopenShopMissingRml) {
                    const Result<int64_t> prevShop = world.ReadFieldI64(BoundTypeGuid(), 302u, 0);
                    if (prevShop.IsErr()) return prevShop.GetError();
                    Result<void> r = world.WriteFieldI64(BoundTypeGuid(), 302u, prevShop.Value() + 1);
                    if (r.IsErr()) return r;
                    shopValidCommits = prevShop.Value() + 1;

                    ScriptUiWindowCommand closeCmd{};
                    closeCmd.kind = ScriptUiWindowCommandKind::Close;
                    closeCmd.windowId = StringView("shop_w");
                    r = world.StageUiWindowCommand(closeCmd);
                    if (r.IsErr()) return r;

                    ScriptUiWindowCommand reopenCmd{};
                    reopenCmd.kind = ScriptUiWindowCommandKind::Push;
                    reopenCmd.layerMode = UiLayerMode::Overlay;
                    reopenCmd.windowId = StringView("shop_w");
                    reopenCmd.rmlAssetOrContent = StringView("ui/nonexistent_td016_shop.rml");
                    reopenCmd.isInlineRml = false;
                    r = world.StageUiWindowCommand(reopenCmd);
                    if (r.IsErr()) return r;

                    ScriptVfxEventRequest vfx{};
                    vfx.x = 32.0f;
                    vfx.y = 32.0f;
                    vfx.burstCount = 4u;
                    r = world.StageVfxEvent(vfx);
                    if (r.IsErr()) return r;

                    ScriptPresentationCmd presCmd{};
                    presCmd.opcode = ScriptUnifiedOpCode::PresQualityRequestTier;
                    presCmd.u32C = 1u;
                    Result<uint32_t> pr = world.StagePresentationCommand(presCmd);
                    return pr.IsOk() ? Result<void>::Success() : pr.GetError();
                }
                if (mode == Mode::CloseReopenShopValid) {
                    const Result<int64_t> prevShop = world.ReadFieldI64(BoundTypeGuid(), 302u, 0);
                    if (prevShop.IsErr()) return prevShop.GetError();
                    Result<void> r = world.WriteFieldI64(BoundTypeGuid(), 302u, prevShop.Value() + 1);
                    if (r.IsErr()) return r;
                    shopValidCommits = prevShop.Value() + 1;

                    ScriptUiWindowCommand closeCmd{};
                    closeCmd.kind = ScriptUiWindowCommandKind::Close;
                    closeCmd.windowId = StringView("shop_w");
                    r = world.StageUiWindowCommand(closeCmd);
                    if (r.IsErr()) return r;

                    ScriptUiWindowCommand reopenCmd{};
                    reopenCmd.kind = ScriptUiWindowCommandKind::Push;
                    reopenCmd.layerMode = UiLayerMode::Overlay;
                    reopenCmd.windowId = StringView("shop_w");
                    reopenCmd.rmlAssetOrContent = StringView(kShopOverlayRml);
                    reopenCmd.isInlineRml = true;
                    r = world.StageUiWindowCommand(reopenCmd);
                    if (r.IsErr()) return r;

                    r = world.StageUiBindInt32(StringView("hud"), StringView("score"), 4242);
                    if (r.IsErr()) return r;

                    ScriptVfxEventRequest vfx{};
                    vfx.x = 48.0f;
                    vfx.y = 48.0f;
                    vfx.burstCount = 4u;
                    r = world.StageVfxEvent(vfx);
                    if (r.IsErr()) return r;

                    ScriptPresentationCmd presCmd{};
                    presCmd.opcode = ScriptUnifiedOpCode::PresQualityRequestTier;
                    presCmd.u32C = 1u;
                    Result<uint32_t> pr = world.StagePresentationCommand(presCmd);
                    return pr.IsOk() ? Result<void>::Success() : pr.GetError();
                }
                return Result<void>::Success();
            }
        };

        struct PostHookCtx {
            bool failPostUpdate = false;
        } hookCtx{};

        auto devRes = MakeNullDevice(alloc);
        R2D_CHECK(devRes.IsOk());
        NullDevice& dev = *devRes.Value();

        Td016ScriptHost scriptHost{};
        Runtime2DApp app;
        Runtime2DConfig cfg{};
        cfg.allocator = alloc;
        cfg.device = &dev;
        cfg.scriptHost = &scriptHost;
        cfg.enableCompatibilityEmitter = true; // TD016 explicitly targets the default emitter.
        cfg.gameId = StringView("td016_tx_ui");
        cfg.buildId = StringView("td016-build");
        cfg.sessionId = UINT64_C(0x0016000000000001);
        cfg.requireExplicitSessionIdentity = true;
        test::UseArenaHud(cfg);
        cfg.driverPolicy = DriverSelectionPolicy::ExplicitRequired;
        cfg.simulationMode = SimulationMode::ScriptDriven;
        cfg.simulationModeExplicit = true;
        cfg.enableUi = true;
        cfg.postUpdatePluginContext = &hookCtx;
        cfg.postUpdatePluginHook = [](void* raw, uint64_t) noexcept -> Result<void> {
            auto* c = static_cast<PostHookCtx*>(raw);
            if (c->failPostUpdate) {
                return Result<void>::Failure(Error{ErrorCode::InternalError, "TD016Post", "injected postUpdate fail"});
            }
            return Result<void>::Success();
        };
        R2D_CHECK(app.Initialize(cfg).IsOk());
        R2D_CHECK(app.StepFixedTicks(1u).IsOk());
        R2D_CHECK(app.RenderFrame().IsOk());
        dev.CompleteAllSubmissions();

        // Baseline: single valid PushWindow commits cleanly.
        const uint32_t baseDepth = app.UiWindowStackDepth();
        scriptHost.mode = Td016ScriptHost::Mode::SingleValidPush;
        R2D_CHECK(app.StepFixedTicks(1u).IsOk());
        R2D_CHECK(app.UiWindowStackDepth() == baseDepth + 1u);
        R2D_CHECK(app.TopUiWindowId() == StringView("td016_single"));
        R2D_CHECK(app.CloseUiWindow(StringView("td016_single")).IsOk());
        R2D_CHECK(app.UiWindowStackDepth() == baseDepth);

        // Case A: Duplicate same-ID windows in one step -> 2nd fails, 1st rolled back with 0 stack/modal/sim changes!
        const RuntimeSnapshot snapA = app.Snapshot();
        const uint64_t hashA = app.ComputeWorldStateHash();
        const uint32_t depthA = app.UiWindowStackDepth();
        const bool modalA = app.HasActiveModalUiWindow();
        const uint64_t commitsA = app.CommittedStepCount();
        scriptHost.mode = Td016ScriptHost::Mode::DupIdInOneStep;
        R2D_CHECK(app.StepFixedTicks(1u).IsErr());
        R2D_CHECK(app.UiWindowStackDepth() == depthA);
        R2D_CHECK(app.HasActiveModalUiWindow() == modalA);
        R2D_CHECK(app.Snapshot().simTick == snapA.simTick);
        R2D_CHECK(app.CommittedStepCount() == commitsA);
        R2D_CHECK(app.ComputeWorldStateHash() == hashA);
        app.ClearLastError();

        // Finish the frozen empty candidate from A first. A click collected after
        // that failure belongs to a later tick and must never be merged into it.
        scriptHost.mode = Td016ScriptHost::Mode::Idle;
        dev.CompleteAllSubmissions();
        R2D_CHECK(app.StepFixedTicks(1u).IsOk());
        R2D_CHECK(app.Snapshot().simTick == snapA.simTick + 1u);
        R2D_CHECK(app.CommittedStepCount() == commitsA + 1u);
        R2D_CHECK(app.UiWindowStackDepth() == depthA);
        R2D_CHECK(app.PendingUiActionCount() == 0u);
        dev.CompleteAllSubmissions();

        // Case B: Feed a real HUD action click, stage 2 distinct windows (Overlay + Modal) + binding + VFX,
        //         then inject PostUpdate failure -> full rollback of stack, modal barrier, bindings, VFX, and input!
        const HudLayoutInfo hud = app.QueryHudLayout();
        R2D_CHECK(!hud.actionBtn.IsEmpty());
        Result<bool> clicked = app.ClickPointer(hud.actionBtn.CenterX(), hud.actionBtn.CenterY(), 20u, 1000u);
        R2D_CHECK(clicked.IsOk() && clicked.Value());

        const RuntimeSnapshot snapB = app.Snapshot();
        const uint64_t hashB = app.ComputeWorldStateHash();
        const uint32_t depthB = app.UiWindowStackDepth();
        const bool modalB = app.HasActiveModalUiWindow();
        const int64_t firesB = scriptHost.uiActionFires;
        scriptHost.mode = Td016ScriptHost::Mode::TwoDistinctModalAndVfx;
        hookCtx.failPostUpdate = true;
        R2D_CHECK(app.StepFixedTicks(1u).IsErr());

        R2D_CHECK(app.UiWindowStackDepth() == depthB);
        R2D_CHECK(app.HasActiveModalUiWindow() == modalB);
        R2D_CHECK(app.Snapshot().simTick == snapB.simTick);
        R2D_CHECK(app.Snapshot().vfxStepCount == snapB.vfxStepCount);
        R2D_CHECK(app.ComputeWorldStateHash() == hashB);
        R2D_CHECK(scriptHost.uiActionFires == firesB);
        R2D_CHECK(app.PendingUiActionCount() >= 1u);

        // Clear fault and replay -> restored input fires EXACTLY ONCE, and both windows + modal barrier commit!
        hookCtx.failPostUpdate = false;
        app.ClearLastError();
        R2D_CHECK(app.StepFixedTicks(1u).IsOk());
        R2D_CHECK(scriptHost.uiActionFires == firesB + 1);
        R2D_CHECK(app.PendingUiActionCount() == 0u);
        R2D_CHECK(app.UiWindowStackDepth() == depthB + 2u);
        R2D_CHECK(app.HasActiveModalUiWindow());
        R2D_CHECK(app.TopUiWindowId() == StringView("td016_win_b"));

        // Next valid step with no new input -> fires 0 additional times!
        scriptHost.mode = Td016ScriptHost::Mode::Idle;
        R2D_CHECK(app.StepFixedTicks(1u).IsOk());
        R2D_CHECK(scriptHost.uiActionFires == firesB + 1);

        // Case C (TD-016): Same-step CloseWindow("shop_w") + PushWindow("shop_w", nonExistentRmlPath) + VFX/presentation:
        //   MUST be rejected in Prepare/FixedStep while leaving original "shop_w" alive with original focus/modal state,
        //   0 simTick/committedStepCount/vfxStepCount/presentation receipt advancement, and subsequent valid step commits ONCE!
        R2D_CHECK(app.CloseUiWindow(StringView("td016_win_b")).IsOk());
        R2D_CHECK(app.CloseUiWindow(StringView("td016_win_a")).IsOk());
        R2D_CHECK(app.UiWindowStackDepth() == baseDepth && !app.HasActiveModalUiWindow());

        dev.CompleteAllSubmissions();
        scriptHost.mode = Td016ScriptHost::Mode::OpenShopModal;
        R2D_CHECK(app.StepFixedTicks(1u).IsOk());
        R2D_CHECK(app.UiWindowStackDepth() == baseDepth + 1u);
        R2D_CHECK(app.TopUiWindowId() == StringView("shop_w"));
        R2D_CHECK(app.HasActiveModalUiWindow());
        R2D_CHECK(app.WantsTextInput());

        const RuntimeSnapshot snapC = app.Snapshot();
        const uint64_t hashC = app.ComputeWorldStateHash();
        const uint32_t depthC = app.UiWindowStackDepth();
        const bool modalC = app.HasActiveModalUiWindow();
        const uint64_t barrierC = app.ModalBarrierChangeCount();
        const bool wantsTextC = app.WantsTextInput();
        const uint64_t commitsC = app.CommittedStepCount();
        const uint64_t rollbacksC = app.RolledBackStepCount();
        const int64_t shopCommitsBefore = scriptHost.shopValidCommits;

        dev.CompleteAllSubmissions();
        scriptHost.mode = Td016ScriptHost::Mode::CloseReopenShopMissingRml;
        R2D_CHECK(app.StepFixedTicks(1u).IsErr());
        R2D_CHECK(!app.IsWorldQuarantined());
        R2D_CHECK(!WindowPreparingForTest(app, StringView("shop_w")));
        R2D_CHECK(app.UiWindowStackDepth() == depthC);
        R2D_CHECK(app.TopUiWindowId() == StringView("shop_w"));
        R2D_CHECK(app.HasActiveModalUiWindow() == modalC);
        R2D_CHECK(app.ModalBarrierChangeCount() == barrierC);
        R2D_CHECK(app.WantsTextInput() == wantsTextC);
        R2D_CHECK(app.IsFocused());
        R2D_CHECK(app.Snapshot().simTick == snapC.simTick);
        R2D_CHECK(app.CommittedStepCount() == commitsC);
        R2D_CHECK(app.RolledBackStepCount() == rollbacksC + 1u);
        R2D_CHECK(app.Snapshot().vfxStepCount == snapC.vfxStepCount);
        R2D_CHECK(app.ComputeWorldStateHash() == hashC);
        R2D_CHECK(scriptHost.shopValidCommits == shopCommitsBefore);

        // Clear error and run valid same-step close+reopen -> previous failed step published 0 receipts,
        // and this valid step commits cleanly ONCE!
        app.ClearLastError();
        dev.CompleteAllSubmissions();
        scriptHost.mode = Td016ScriptHost::Mode::CloseReopenShopValid;
        R2D_CHECK(app.StepFixedTicks(1u).IsOk());
        R2D_CHECK(scriptHost.lastSeenReceiptCount == 0u);
        R2D_CHECK(app.UiWindowStackDepth() == depthC);
        R2D_CHECK(app.TopUiWindowId() == StringView("shop_w"));
        R2D_CHECK(!app.HasActiveModalUiWindow());
        R2D_CHECK(app.ModalBarrierChangeCount() == barrierC + 1u);
        R2D_CHECK(!app.WantsTextInput());
        R2D_CHECK(app.Snapshot().simTick == snapC.simTick + 1u);
        R2D_CHECK(app.CommittedStepCount() == commitsC + 1u);
        R2D_CHECK(app.Snapshot().vfxStepCount == snapC.vfxStepCount + 1u);
        R2D_CHECK(scriptHost.shopValidCommits == shopCommitsBefore + 1);

        // Next idle step verifies exact-once publication of the 1 valid presentation receipt and zero replay!
        dev.CompleteAllSubmissions();
        scriptHost.mode = Td016ScriptHost::Mode::Idle;
        R2D_CHECK(app.StepFixedTicks(1u).IsOk());
        R2D_CHECK(scriptHost.lastSeenReceiptCount == 1u);
        R2D_CHECK(scriptHost.lastSeenReceipt0.status ==
                  static_cast<int32_t>(nova::presentation::contract::ReceiptStatus::Published));
        R2D_CHECK(scriptHost.lastSeenReceipt0.errorCode == 0u);
        R2D_CHECK(scriptHost.shopValidCommits == shopCommitsBefore + 1);
        R2D_CHECK(app.CloseUiWindow(StringView("shop_w")).IsOk());
        R2D_CHECK(app.UiWindowStackDepth() == baseDepth);

        dev.CompleteAllSubmissions();
        const Result<void> finalRender = app.RenderFrame();
        R2D_CHECK(finalRender.IsOk());
        dev.CompleteAllSubmissions();
        app.Shutdown();
        R2D_CHECK(dev.Stats().liveResources == 0u && dev.PendingDeferredCount() == 0u);
    }
    R2D_CHECK(heap.ActiveCount() == 0u && heap.ActiveBytes() == 0u && heap.InvalidDeallocationCount() == 0u);
}
#endif

// ============================================================================
// Test 32 (TD-020): Path A single physical pass merging via RecordDraws + Path B/C boundaries
// ============================================================================
void TestTd020PhysicalPassMergingAndBoundaries() {
    printf("[Test 32] TD-020 Path A single physical render pass merging + Path B blur & Path C readback boundaries...\n");
    HeapAllocator heap;
    AllocatorContext alloc = heap.Context();
    {
        auto devRes = MakeNullDevice(alloc);
        R2D_CHECK(devRes.IsOk());
        NullDevice& dev = *devRes.Value();

        Renderer2D r2d;
        Renderer2DConfig rcfg{};
        rcfg.allocator = alloc;
        rcfg.device = &dev;
        rcfg.width = 128u;
        rcfg.height = 128u;
        R2D_CHECK(r2d.Initialize(rcfg).IsOk());

        render::Graphics2D gfx;
        render::Batcher2D b2d;
        R2D_CHECK(gfx.Initialize(alloc, 128u, 256u, 512u).IsOk());
        R2D_CHECK(b2d.Initialize(alloc, 128u, 256u, 512u).IsOk());

        // 1. Formal Renderer2D::RenderFrame Path A: ClearTargetPass + Batch2DPass MUST merge into 1 physical pass!
        gfx.BeginFrame();
        r2d.ConfigureGraphics(gfx);
        R2D_CHECK(gfx.DrawRect(Rect2(Vec2(8.0f, 8.0f), Vec2(32.0f, 32.0f)), 0xFF00FF00u).IsOk());
        R2D_CHECK(gfx.DrawRect(Rect2(Vec2(48.0f, 8.0f), Vec2(32.0f, 32.0f)), 0xFFFF0000u).IsOk());

        const uint64_t rpBeforeA = dev.Stats().renderPasses;
        const uint64_t subBeforeA = dev.Stats().submissionsSucceeded;
        const uint64_t drawBeforeA = dev.Stats().drawCalls;
        R2D_CHECK(r2d.RenderFrame(gfx, b2d, rhi::ColorF{0.1f, 0.2f, 0.3f, 1.0f}).IsOk());
        dev.CompleteAllSubmissions();
        R2D_CHECK(dev.Stats().renderPasses == rpBeforeA + 1u);
        R2D_CHECK(dev.Stats().submissionsSucceeded == subBeforeA + 1u);
        R2D_CHECK(dev.Stats().drawCalls > drawBeforeA);
        R2D_CHECK(r2d.LastRenderGraphTelemetry().enabledPassCount == 2u);
        R2D_CHECK(r2d.LastRenderGraphTelemetry().lastPresented);

        // 2. Two-segment split cleanly cuts merge at SegmentBoundary (2 physical render passes, 2 submits).
        r2d.SetRenderGraphFaultMode(RenderGraphFaultMode::ForceTwoSegmentSplit);
        const uint64_t rpBeforeSeg = dev.Stats().renderPasses;
        const uint64_t subBeforeSeg = dev.Stats().submissionsSucceeded;
        R2D_CHECK(r2d.RenderFrame(gfx, b2d, rhi::ColorF{0.1f, 0.2f, 0.3f, 1.0f}).IsOk());
        dev.CompleteAllSubmissions();
        R2D_CHECK(dev.Stats().renderPasses == rpBeforeSeg + 2u);
        R2D_CHECK(dev.Stats().submissionsSucceeded == subBeforeSeg + 2u);
        r2d.SetRenderGraphFaultMode(RenderGraphFaultMode::None);

        // 3. Path A (blur OFF -> cull 2 blur passes, merge Clear+World+HUD into 1 physical pass),
        //    Path B (blur ON -> SampledDependency cuts blur boundaries, 0 blur passes culled),
        //    Path C (world screenshot cuts ReadbackBoundary before HUD; full screenshot runs after HUD).
        rhi::TextureDesc td{};
        td.dimension = rhi::TextureDimension::Dim2D;
        td.format = rhi::Format::RGBA8Unorm;
        td.extent = rhi::Extent3D{64u, 64u, 1u};
        td.mipLevels = 1u;
        td.usage = rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::Sampled | rhi::TextureUsage::CopySrc;
        Result<rhi::TextureHandle> sceneTex = dev.CreateTexture(td);
        Result<rhi::TextureHandle> blurTexA = dev.CreateTexture(td);
        Result<rhi::TextureHandle> blurTexB = dev.CreateTexture(td);
        R2D_CHECK(sceneTex.IsOk() && blurTexA.IsOk() && blurTexB.IsOk());
        Result<rhi::TextureViewHandle> sceneView = dev.CreateTextureView(sceneTex.Value(), {});
        Result<rhi::TextureViewHandle> blurViewA = dev.CreateTextureView(blurTexA.Value(), {});
        Result<rhi::TextureViewHandle> blurViewB = dev.CreateTextureView(blurTexB.Value(), {});
        R2D_CHECK(sceneView.IsOk() && blurViewA.IsOk() && blurViewB.IsOk());

        struct MergeTestState {
            rhi::TextureHandle sceneTex{};
            rhi::TextureViewHandle sceneView{};
            rhi::TextureHandle blurTexA{};
            rhi::TextureViewHandle blurViewA{};
            rhi::TextureHandle blurTexB{};
            rhi::TextureViewHandle blurViewB{};
            bool blurActive = false;
            bool worldReadback = false;
            bool fullReadback = false;
            uint32_t worldExecOrder = 0u;
            uint32_t hudExecOrder = 0u;
            uint32_t readbackExecOrder = 0u;
            uint32_t execSeq = 0u;
        } mstate{sceneTex.Value(), sceneView.Value(), blurTexA.Value(), blurViewA.Value(),
                 blurTexB.Value(), blurViewB.Value()};

        class MergeColorPass final : public render::IRenderPass {
        public:
            MergeColorPass(const char* name, render::PassSlot slot, MergeTestState* st, rhi::LoadOp loadOp,
                           bool isWorld, bool isHud, bool isBlurDown, bool isBlurUp) noexcept
                : m_name(name),
                  m_slot(slot),
                  m_st(st),
                  m_loadOp(loadOp),
                  m_isWorld(isWorld),
                  m_isHud(isHud),
                  m_isBlurDown(isBlurDown),
                  m_isBlurUp(isBlurUp) {}
            StringView Name() const override { return StringView(m_name); }
            render::PassSlot Slot() const override { return m_slot; }
            render::PassFlags Flags(const render::RenderContext&) const override {
                if (m_isBlurDown || m_isBlurUp) {
                    return render::PassFlags::AllowCulling | render::PassFlags::AllowPassMerge;
                }
                return render::PassFlags::AllowPassMerge;
            }
            bool DescribeRenderPass(const render::RenderContext&,
                                    render::RenderPassAttachmentDesc& outDesc) const override {
                outDesc = render::RenderPassAttachmentDesc{};
                outDesc.colorAttachmentCount = 1u;
                outDesc.colorAttachments[0].view =
                    m_isBlurDown ? m_st->blurViewA : (m_isBlurUp ? m_st->blurViewB : m_st->sceneView);
                outDesc.colorAttachments[0].loadOp = m_loadOp;
                outDesc.colorAttachments[0].storeOp = rhi::StoreOp::Store;
                outDesc.surfaceExtent = rhi::Extent2D{64u, 64u};
                outDesc.renderArea = rhi::Rect2D{0, 0, 64u, 64u};
                return true;
            }
            Result<void> DescribeUses(const render::RenderContext&, render::PassUsageList& out) const override {
                if (m_isBlurDown) {
                    Result<void> r = out.Add(render::PassUsage::SampledTextureRead(m_st->sceneTex.value));
                    if (r.IsErr()) return r;
                    return out.Add(render::PassUsage::TransientColorAttachmentClear(m_st->blurTexA.value));
                }
                if (m_isBlurUp) {
                    Result<void> r = out.Add(render::PassUsage::SampledTextureRead(m_st->blurTexA.value));
                    if (r.IsErr()) return r;
                    return out.Add(render::PassUsage::TransientColorAttachmentClear(m_st->blurTexB.value));
                }
                if (m_isHud && m_st->blurActive) {
                    Result<void> r = out.Add(render::PassUsage::SampledTextureRead(m_st->blurTexB.value));
                    if (r.IsErr()) return r;
                }
                if (m_loadOp == rhi::LoadOp::Clear) {
                    return out.Add(render::PassUsage::ColorAttachmentClear(m_st->sceneTex.value));
                }
                return out.Add(render::PassUsage::ColorAttachmentLoad(m_st->sceneTex.value));
            }
            Result<void> Execute(render::RenderContext& ctx) override {
                if (!ctx.encoder->InRenderPass()) {
                    return Result<void>::Failure(Error{ErrorCode::InvalidState, "TD020", "expected graph-owned pass"});
                }
                if (m_isWorld) m_st->worldExecOrder = ++m_st->execSeq;
                if (m_isHud) m_st->hudExecOrder = ++m_st->execSeq;
                return Result<void>::Success();
            }

        private:
            const char* m_name = "";
            render::PassSlot m_slot = render::PassSlot::PreWorld2D;
            MergeTestState* m_st = nullptr;
            rhi::LoadOp m_loadOp = rhi::LoadOp::Load;
            bool m_isWorld = false;
            bool m_isHud = false;
            bool m_isBlurDown = false;
            bool m_isBlurUp = false;
        };

        class ScreenshotPass final : public render::IRenderPass {
        public:
            ScreenshotPass(const char* name, render::PassSlot slot, MergeTestState* st, bool isWorldShot) noexcept
                : m_name(name), m_slot(slot), m_st(st), m_isWorldShot(isWorldShot) {}
            StringView Name() const override { return StringView(m_name); }
            render::PassSlot Slot() const override { return m_slot; }
            bool IsEnabled(const render::RenderContext&) const override {
                return m_isWorldShot ? m_st->worldReadback : m_st->fullReadback;
            }
            render::PassFlags Flags(const render::RenderContext&) const override {
                return render::PassFlags::Readback;
            }
            Result<void> DescribeUses(const render::RenderContext&, render::PassUsageList& out) const override {
                return out.Add(render::PassUsage::ReadbackTextureRead(m_st->sceneTex.value));
            }
            Result<void> Execute(render::RenderContext&) override {
                m_st->readbackExecOrder = ++m_st->execSeq;
                return Result<void>::Success();
            }

        private:
            const char* m_name = "";
            render::PassSlot m_slot = render::PassSlot::PostProcess;
            MergeTestState* m_st = nullptr;
            bool m_isWorldShot = false;
        };

        MergeColorPass clearP("TD020.Clear", render::PassSlot::PreWorld2D, &mstate, rhi::LoadOp::Clear, false, false,
                              false, false);
        MergeColorPass worldP("TD020.World", render::PassSlot::World2DTransparent, &mstate, rhi::LoadOp::Load, true,
                              false, false, false);
        ScreenshotPass worldShot("TD020.WorldShot", render::PassSlot::PostProcess, &mstate, true);
        MergeColorPass blurDown("TD020.BlurDown", render::PassSlot::PostProcess, &mstate, rhi::LoadOp::Clear, false,
                                false, true, false);
        MergeColorPass blurUp("TD020.BlurUp", render::PassSlot::PostProcess, &mstate, rhi::LoadOp::Clear, false, false,
                              false, true);
        MergeColorPass hudP("TD020.Hud", render::PassSlot::ScreenCanvasUI, &mstate, rhi::LoadOp::Load, false, true,
                            false, false);
        ScreenshotPass fullShot("TD020.FullShot", render::PassSlot::PresentBlit, &mstate, false);

        render::RenderPipeline pipe;
        render::Viewport vp{};
        R2D_CHECK(vp.SetReferenceExtent(64u, 64u).IsOk());
        R2D_CHECK(vp.SetRect(0, 0, 64u, 64u).IsOk());
        R2D_CHECK(vp.SetTargetExtent(rhi::Extent2D{64u, 64u}).IsOk());
        R2D_CHECK(pipe.Initialize(alloc, 16u, 64u).IsOk());
        R2D_CHECK(pipe.RegisterPass(&clearP).IsOk());
        R2D_CHECK(pipe.RegisterPass(&worldP).IsOk());
        R2D_CHECK(pipe.RegisterPass(&worldShot).IsOk());
        R2D_CHECK(pipe.RegisterPass(&blurDown).IsOk());
        R2D_CHECK(pipe.RegisterPass(&blurUp).IsOk());
        R2D_CHECK(pipe.RegisterPass(&hudP).IsOk());
        R2D_CHECK(pipe.RegisterPass(&fullShot).IsOk());

        auto runPipe = [&](uint32_t frameIdx, bool enableMerge) noexcept -> Result<void> {
            mstate.execSeq = 0u;
            mstate.worldExecOrder = 0u;
            mstate.hudExecOrder = 0u;
            mstate.readbackExecOrder = 0u;
            rhi::CommandEncoder enc;
            Result<void> r = enc.Initialize(dev, alloc, {});
            if (r.IsErr()) return r;
            rhi::CommandBuffer cmd{};
            render::FrameSegmentSpec seg{0u, 0u, &enc, &cmd};
            seg.passCount = 5u + (mstate.worldReadback ? 1u : 0u) + (mstate.fullReadback ? 1u : 0u);
            render::RenderContext ctx{};
            ctx.device = &dev;
            ctx.encoder = &enc;
            ctx.activeViewport = &vp;
            ctx.sceneColorView = sceneView.Value();
            ctx.frameIndex = frameIdx;
            ctx.deferStateCommit = true;
            ctx.enableDeadPassCulling = true;
            ctx.enablePassMerging = enableMerge;
            ctx.hasReadback = mstate.worldReadback || mstate.fullReadback;
            ctx.preflightHandle = dev.GetPreflightHandle();
            render::SegmentedSubmitResult sr{};
            r = pipe.ExecuteSegmentedFrame(ctx, Span<const render::FrameSegmentSpec>(&seg, 1u), nullptr, nullptr, sr);
            dev.CompleteAllSubmissions();
            return r;
        };

        // 3a. Path A: blur OFF, no screenshot -> 2 blur passes culled, Clear+World+HUD merge into 1 physical pass!
        mstate.blurActive = false;
        mstate.worldReadback = false;
        mstate.fullReadback = false;
        const uint64_t rpPathA = dev.Stats().renderPasses;
        R2D_CHECK(runPipe(1u, true).IsOk());
        R2D_CHECK(pipe.LastPlanStats().culledPassCount == 2u);
        R2D_CHECK(pipe.LastPlanStats().physicalPassCount == 1u);
        R2D_CHECK(pipe.LastPlanStats().mergedPassCount == 2u);
        R2D_CHECK(dev.Stats().renderPasses == rpPathA + 1u);

        // Compare with merge OFF: 3 separate physical passes, same draw order (world before HUD).
        const uint64_t rpMergeOff = dev.Stats().renderPasses;
        R2D_CHECK(runPipe(2u, false).IsOk());
        R2D_CHECK(pipe.LastPlanStats().physicalPassCount == 3u);
        R2D_CHECK(pipe.LastPlanStats().mergedPassCount == 0u);
        R2D_CHECK(dev.Stats().renderPasses == rpMergeOff + 3u);
        R2D_CHECK(mstate.worldExecOrder < mstate.hudExecOrder);

        // 3b. Path B: blur ON -> 0 blur passes culled, SampledDependency cuts World->BlurDown->BlurUp->HUD!
        mstate.blurActive = true;
        R2D_CHECK(runPipe(3u, true).IsOk());
        R2D_CHECK(pipe.LastPlanStats().culledPassCount == 0u);
        R2D_CHECK(pipe.LastPlanStats().physicalPassCount == 4u); // (Clear+World), BlurDown, BlurUp, HUD

        // 3c. Path C (World screenshot): excludes HUD (executes between World and HUD, cuts at ReadbackBoundary).
        mstate.blurActive = false;
        mstate.worldReadback = true;
        mstate.fullReadback = false;
        R2D_CHECK(runPipe(4u, true).IsOk());
        R2D_CHECK(mstate.worldExecOrder < mstate.readbackExecOrder);
        R2D_CHECK(mstate.readbackExecOrder < mstate.hudExecOrder);
        R2D_CHECK(pipe.LastPlanStats().culledPassCount == 2u);

        // 3d. Path C (Full-frame screenshot): includes UI (executes after HUD), Clear+World+HUD stay merged!
        mstate.worldReadback = false;
        mstate.fullReadback = true;
        R2D_CHECK(runPipe(5u, true).IsOk());
        R2D_CHECK(mstate.worldExecOrder < mstate.hudExecOrder);
        R2D_CHECK(mstate.hudExecOrder < mstate.readbackExecOrder);
        R2D_CHECK(pipe.LastPlanStats().culledPassCount == 2u);

        R2D_CHECK(dev.DestroyTextureView(sceneView.Value()).IsOk());
        R2D_CHECK(dev.DestroyTextureView(blurViewA.Value()).IsOk());
        R2D_CHECK(dev.DestroyTextureView(blurViewB.Value()).IsOk());
        R2D_CHECK(dev.DestroyTexture(sceneTex.Value()).IsOk());
        R2D_CHECK(dev.DestroyTexture(blurTexA.Value()).IsOk());
        R2D_CHECK(dev.DestroyTexture(blurTexB.Value()).IsOk());
        r2d.Shutdown();
        R2D_CHECK(dev.LiveBufferCount() == 0u && dev.LiveTextureCount() == 0u);
    }
    R2D_CHECK(heap.ActiveCount() == 0u && heap.ActiveBytes() == 0u && heap.InvalidDeallocationCount() == 0u);
}

// ============================================================================
// Test 39 (CORE-25): Full 6/6-Stage Cross-Module Fixed-Step Transaction Closure
// Proves Input / Scene / Script / Time & Haptics / UI / Presentation (+ Spine
// preflight + 64-slot receipt overflow isolation + Quarantine snapshot recovery
// + rolled-back receipt ack non-leak + multi-worker parity) with before-fail,
// after-fail, exact-once retry, late-input isolation, and next-valid-step checks
// with zero heap/GPU leaks.
// ============================================================================
namespace {

struct Core25HapticsSink final : IRuntimeHapticsSink {
    uint32_t writeCount = 0u;
    uint32_t nonZeroWrites = 0u;
    uint32_t zeroWrites = 0u;
    uint32_t lastSlot = UINT32_MAX;
    uint64_t lastGen = 0u;
    RuntimeHapticsMotorState lastMotors{};

    void ApplyMotorState(uint32_t slotIndex, uint64_t deviceGeneration,
                         RuntimeHapticsMotorState motors) noexcept override {
        ++writeCount;
        if (motors.IsActive()) {
            ++nonZeroWrites;
        } else {
            ++zeroWrites;
        }
        lastSlot = slotIndex;
        lastGen = deviceGeneration;
        lastMotors = motors;
    }
};

struct Core25FaultHooks {
    std::atomic<bool> failVisibilityNext{false};
    bool failPostUpdateNext = false;
    uint32_t postUpdateHits = 0u;
};

Result<void> Core25VisibilityHook(void* ctx, uint64_t, uint32_t) noexcept {
    auto* hooks = static_cast<Core25FaultHooks*>(ctx);
    if (hooks != nullptr && hooks->failVisibilityNext.exchange(false, std::memory_order_acq_rel)) {
        return Result<void>::Failure(
            Error{ErrorCode::InternalError, StringView("Core25VisHook"), StringView("injected visibility failure")});
    }
    return Result<void>::Success();
}

Result<void> Core25PostUpdateHook(void* ctx, uint64_t) noexcept {
    auto* hooks = static_cast<Core25FaultHooks*>(ctx);
    if (hooks != nullptr) {
        ++hooks->postUpdateHits;
        if (hooks->failPostUpdateNext) {
            hooks->failPostUpdateNext = false;
            return Result<void>::Failure(
                Error{ErrorCode::InternalError, StringView("Core25PostHook"), StringView("injected postUpdate failure")});
        }
    }
    return Result<void>::Success();
}

void BuildCore25EmptyNpacV1(uint8_t outBytes[32]) noexcept {
    memset(outBytes, 0, 32u);
    outBytes[0] = 'N';
    outBytes[1] = 'P';
    outBytes[2] = 'A';
    outBytes[3] = 'C';
    outBytes[4] = 1u; // major = 1
    outBytes[6] = 0u; // minor = 0
}

struct Core25ScriptHost final : public IScriptHost2D {
    static constexpr uint64_t kTypeGuid = UINT64_C(0xC025C02500000001);
    static constexpr uint64_t kFieldCounter = 1u;
    static constexpr uint64_t kProjectTexGuid = UINT64_C(0x2500000000000001);
    static constexpr ScriptEntityUuid kUuidBase{UINT64_C(0x2500), 1u};
    static constexpr ScriptEntityUuid kUuidParentB{UINT64_C(0x2500), 2u};
    static constexpr ScriptEntityUuid kUuidTmp{UINT64_C(0x2500), 99u};

    enum class Mode : uint8_t {
        Idle = 0,
        BaselineCommit,
        InputTrackOnly,
        SceneCycleRollback,
        SceneRetryCommit,
        ScriptExplicitFail,
        ScriptIgnoredNanLatch,
        TimePreSimFail,
        TimeAndAllModulesMutate,
        UiPrepareDuplicateFail,
        UiPushPrefixOk,
        UiModalWithAllModules,
        UiActionTrack,
        PresPreflightBadNef1Fail,
        PresPreflightBadSpineKeyFail,
        PresGoodBatch,
        PresFillTwoReceipts,
        PresAckRange,
        QuarantineRollbackFail,
        AckReceiptThenFail,
    };

    Mode mode = Mode::Idle;
    uint32_t version = 1u;
    int64_t fieldCounter = 0;
    uint32_t stepCalls = 0u;
    uint32_t lastPrimaryCount = 0u;
    uint32_t lastJumpCount = 0u;
    uint32_t lastUiActionCount = 0u;
    uint64_t ackRequestId = 0u;
    uint32_t ackBatchCount = 0u;
    uint64_t presUuidCounter = 100u;
    bool failNextImport = false;
    bool useWorldContext = true;

    Result<void> LoadSource(StringView, StringView) noexcept override {
        ++version;
        return Result<void>::Success();
    }
    Result<void> TryReload(StringView, StringView) noexcept override {
        ++version;
        return Result<void>::Success();
    }
    Result<void> Step(const ScriptTickInput&, ScriptTickOutput& out) noexcept override {
        out.scriptVersion = version;
        return Result<void>::Success();
    }
    Result<void> ExportState(Span<ScriptFieldKV> outFields, uint32_t& outCount) const noexcept override {
        if (outFields.Size() < 1u) {
            return Result<void>::Failure(Error{ErrorCode::OutOfCapacity, StringView("Core25"), StringView("small")});
        }
        outFields[0] = ScriptFieldKV{kFieldCounter, fieldCounter};
        outCount = 1u;
        return Result<void>::Success();
    }
    Result<void> ImportState(Span<const ScriptFieldKV> fields) noexcept override {
        if (failNextImport) {
            failNextImport = false;
            return Result<void>::Failure(
                Error{ErrorCode::InternalError, StringView("Core25"), StringView("injected ImportState rollback failure")});
        }
        for (size_t i = 0u; i < fields.Size(); ++i) {
            if (fields[i].fieldId == kFieldCounter) {
                fieldCounter = fields[i].value;
            }
        }
        return Result<void>::Success();
    }
    Result<void> Reset() noexcept override {
        fieldCounter = 0;
        return Result<void>::Success();
    }
    uint32_t CurrentVersion() const noexcept override { return version; }
    uint32_t BindingFailureCount() const noexcept override { return 0u; }
    uint64_t BoundTypeGuid() const noexcept override { return kTypeGuid; }
    bool SupportsWorldContext() const noexcept override { return useWorldContext; }

    Result<void> ResetWorld(IScriptWorldContext& world) noexcept override {
        fieldCounter = 0;
        Result<void> r = world.WriteFieldI64(kTypeGuid, kFieldCounter, 0);
        if (r.IsErr()) return r;
        ScriptSpawnEntityDesc base{};
        base.uuid = kUuidBase;
        base.local.x = 120.0f;
        base.local.y = 120.0f;
        base.width = 24.0f;
        base.height = 24.0f;
        r = world.QueueSpawnEntity(base);
        if (r.IsErr()) return r;
        ScriptSpawnEntityDesc second{};
        second.uuid = kUuidParentB;
        second.local.x = 220.0f;
        second.local.y = 120.0f;
        second.width = 24.0f;
        second.height = 24.0f;
        return world.QueueSpawnEntity(second);
    }

    Result<void> StageThreePresOps(IScriptWorldContext& world, uint64_t lowId) noexcept {
        ScriptPresentationCmd inst{};
        inst.opcode = ScriptUnifiedOpCode::PresPrefabInstantiate;
        inst.assetGuid = UINT64_C(0x2500000000000010);
        inst.uuidHigh = UINT64_C(0x2501);
        inst.uuidLow = lowId;
        inst.f0 = 160.0f;
        inst.f1 = 160.0f;
        inst.f2 = 1.0f;
        inst.f3 = 1.0f;
        Result<uint32_t> ref = world.StagePresentationCommand(inst);
        if (ref.IsErr()) return ref.GetError();

        ScriptPresentationCmd spr{};
        spr.opcode = ScriptUnifiedOpCode::PresSpriteBind;
        spr.targetLocalRef = ref.Value();
        spr.assetGuid = kProjectTexGuid;
        spr.keyA = 1u;
        spr.f2 = 1.0f;
        spr.f3 = 1.0f;
        Result<uint32_t> r2 = world.StagePresentationCommand(spr);
        if (r2.IsErr()) return r2.GetError();

        ScriptPresentationCmd tw{};
        tw.opcode = ScriptUnifiedOpCode::PresTweenSequence;
        tw.targetLocalRef = ref.Value();
        tw.keyA = 1u;
        tw.keyB = 1u;
        tw.u32A = static_cast<uint32_t>(nova::presentation::contract::ClockDomain::VisualFrame);
        tw.u32B = 0u;
        tw.f0 = 0.0f;
        tw.f1 = 100.0f;
        tw.f2 = 0.25f;
        Result<uint32_t> r3 = world.StagePresentationCommand(tw);
        return r3.IsErr() ? r3.GetError() : Result<void>::Success();
    }

    Result<void> StepWorld(IScriptWorldContext& world) noexcept override {
        ++stepCalls;
        lastPrimaryCount = 0u;
        lastJumpCount = 0u;
        lastUiActionCount = world.UiActionEventCount();

        if (Result<ScriptActionState> p = world.ReadAction(kActionPrimary); p.IsOk() && p.Value().justPressed) {
            lastPrimaryCount = 1u;
        }
        if (Result<ScriptActionState> j = world.ReadAction(kActionJump); j.IsOk() && j.Value().justPressed) {
            lastJumpCount = 1u;
        }

        const Result<int64_t> curRes = world.ReadFieldI64(kTypeGuid, kFieldCounter, 0);
        const int64_t cur = curRes.IsOk() ? curRes.Value() : 0;
        auto writeCounter = [&](int64_t v) noexcept -> Result<void> {
            return world.WriteFieldI64(kTypeGuid, kFieldCounter, v);
        };
        auto spawnTmp = [&]() noexcept -> Result<void> {
            ScriptSpawnEntityDesc tmp{};
            tmp.uuid = kUuidTmp;
            tmp.local.x = 300.0f;
            tmp.local.y = 180.0f;
            tmp.width = 16.0f;
            tmp.height = 16.0f;
            return world.QueueSpawnEntity(tmp);
        };

        switch (mode) {
            case Mode::Idle:
                return Result<void>::Success();

            case Mode::BaselineCommit: {
                Result<void> r = writeCounter(10);
                if (r.IsErr()) return r;
                if (lastPrimaryCount > 0u) {
                    r = writeCounter(11);
                    if (r.IsErr()) return r;
                }
                ScriptCameraRequest cam{};
                cam.setPosition = true;
                cam.x = 320.0f;
                cam.y = 192.0f;
                r = world.StageCameraRequest(cam);
                if (r.IsErr()) return r;
                ScriptVfxEventRequest vfx{};
                vfx.x = 120.0f;
                vfx.y = 120.0f;
                vfx.burstCount = 2u;
                vfx.scale = 1.0f;
                vfx.tintRgba = 0xFFFFFFFFu;
                r = world.StageVfxEvent(vfx);
                if (r.IsErr()) return r;
#if defined(NOVA_RUNTIME2D_HAS_UI) && NOVA_RUNTIME2D_HAS_UI
                ScriptUiWindowCommand pushBase{};
                pushBase.kind = ScriptUiWindowCommandKind::Push;
                pushBase.windowId = StringView("win_core25_base");
                pushBase.rmlAssetOrContent = StringView("ui/core25_base.rml");
                pushBase.isInlineRml = false;
                r = world.StageUiWindowCommand(pushBase);
                if (r.IsErr()) return r;
#endif
                r = StageThreePresOps(world, ++presUuidCounter);
                if (r.IsErr()) return r;
                r = world.SetTimeScale(0.75f);
                if (r.IsErr()) return r;
                r = world.TriggerHitstop(0.040f);
                if (r.IsErr()) return r;
                return world.TriggerHapticsPulse(0u, 0.40f, 0.20f, 60u);
            }

            case Mode::InputTrackOnly: {
                int64_t next = cur;
                if (lastPrimaryCount > 0u) next += 1;
                if (lastJumpCount > 0u) next += 10;
                return writeCounter(next);
            }

            case Mode::SceneCycleRollback: {
                Result<void> r = writeCounter(cur + 77);
                if (r.IsErr()) return r;
                r = spawnTmp();
                if (r.IsErr()) return r;
                if (ackRequestId != 0u) {
                    r = world.AcknowledgePresentationReceipt(ackRequestId);
                    if (r.IsErr()) return r;
                }
                r = StageThreePresOps(world, ++presUuidCounter);
                if (r.IsErr()) return r;
                r = world.SetTimeScale(0.50f);
                if (r.IsErr()) return r;
                r = world.TriggerHitstop(0.100f);
                if (r.IsErr()) return r;
                r = world.TriggerHapticsPulse(0u, 0.50f, 0.25f, 80u);
                if (r.IsErr()) return r;
#if defined(NOVA_RUNTIME2D_HAS_UI) && NOVA_RUNTIME2D_HAS_UI
                ScriptUiWindowCommand pushCand{};
                pushCand.kind = ScriptUiWindowCommandKind::Push;
                pushCand.windowId = StringView("win_core25_scene_tmp");
                pushCand.rmlAssetOrContent = StringView("ui/core25_cand.rml");
                pushCand.isInlineRml = false;
                r = world.StageUiWindowCommand(pushCand);
                if (r.IsErr()) return r;
#endif
                // Inject hierarchy cycle A -> B -> A so ApplyStagedScriptOpsToScene rejects cleanly.
                r = world.QueueSetParentByUuid(kUuidBase, kUuidParentB);
                if (r.IsErr()) return r;
                return world.QueueSetParentByUuid(kUuidParentB, kUuidBase);
            }

            case Mode::SceneRetryCommit: {
                Result<void> r = writeCounter(cur + (lastPrimaryCount > 0u ? 1 : 0));
                if (r.IsErr()) return r;
                if (ackRequestId != 0u) {
                    r = world.AcknowledgePresentationReceipt(ackRequestId);
                    if (r.IsErr()) return r;
                }
                return Result<void>::Success();
            }

            case Mode::ScriptExplicitFail: {
                Result<void> r = writeCounter(cur + 55);
                if (r.IsErr()) return r;
                r = spawnTmp();
                if (r.IsErr()) return r;
                if (ackRequestId != 0u) {
                    r = world.AcknowledgePresentationReceipt(ackRequestId);
                    if (r.IsErr()) return r;
                }
                r = world.SetTimeScale(0.50f);
                if (r.IsErr()) return r;
                r = world.TriggerHitstop(0.100f);
                if (r.IsErr()) return r;
                r = world.TriggerHapticsPulse(0u, 0.50f, 0.25f, 80u);
                if (r.IsErr()) return r;
                return Result<void>::Failure(
                    Error{ErrorCode::InvalidState, StringView("Core25Script"), StringView("explicit script abort")});
            }

            case Mode::ScriptIgnoredNanLatch: {
                Result<void> r = writeCounter(cur + 66);
                if (r.IsErr()) return r;
                // Intentionally ignore NaN error to verify runtime enforces ErrorLatch!
                const float nanVal = nanf("");
                (void)world.SetTimeScale(nanVal);
                return Result<void>::Success();
            }

            case Mode::TimePreSimFail: {
                Result<void> r = writeCounter(cur + 33);
                if (r.IsErr()) return r;
                r = world.SetTimeScale(0.50f);
                if (r.IsErr()) return r;
                r = world.TriggerHitstop(0.100f);
                if (r.IsErr()) return r;
                r = world.TriggerHapticsPulse(0u, 0.50f, 0.25f, 80u);
                if (r.IsErr()) return r;
                return Result<void>::Failure(
                    Error{ErrorCode::InvalidState, StringView("Core25Time"), StringView("pre-sim time fail")});
            }

            case Mode::TimeAndAllModulesMutate: {
                Result<void> r = writeCounter(cur + 1 + (lastPrimaryCount > 0u ? 1 : 0));
                if (r.IsErr()) return r;
                ScriptTransform2D tr{};
                tr.x = 144.0f;
                tr.y = 144.0f;
                r = world.QueueSetLocalTransformByUuid(kUuidBase, tr);
                if (r.IsErr()) return r;
                ScriptCameraRequest cam{};
                cam.setPosition = true;
                cam.x = 400.0f;
                cam.y = 240.0f;
                r = world.StageCameraRequest(cam);
                if (r.IsErr()) return r;
                ScriptVfxEventRequest vfx{};
                vfx.x = 144.0f;
                vfx.y = 144.0f;
                vfx.burstCount = 3u;
                vfx.scale = 1.0f;
                vfx.tintRgba = 0xFFFFFFFFu;
                r = world.StageVfxEvent(vfx);
                if (r.IsErr()) return r;
#if defined(NOVA_RUNTIME2D_HAS_UI) && NOVA_RUNTIME2D_HAS_UI
                ScriptUiWindowCommand pushCand{};
                pushCand.kind = ScriptUiWindowCommandKind::Push;
                pushCand.windowId = StringView("win_core25_post_tmp");
                pushCand.rmlAssetOrContent = StringView("ui/core25_cand.rml");
                pushCand.isInlineRml = false;
                r = world.StageUiWindowCommand(pushCand);
                if (r.IsErr()) return r;
#endif
                r = StageThreePresOps(world, ++presUuidCounter);
                if (r.IsErr()) return r;
                r = world.SetTimeScale(0.50f);
                if (r.IsErr()) return r;
                r = world.TriggerHitstop(0.125f);
                if (r.IsErr()) return r;
                return world.TriggerHapticsPulse(0u, 0.50f, 0.25f, 80u);
            }

            case Mode::UiPrepareDuplicateFail: {
                Result<void> r = writeCounter(cur + 88);
                if (r.IsErr()) return r;
                r = spawnTmp();
                if (r.IsErr()) return r;
                r = world.SetTimeScale(0.50f);
                if (r.IsErr()) return r;
                r = world.TriggerHapticsPulse(0u, 0.50f, 0.25f, 80u);
                if (r.IsErr()) return r;
#if defined(NOVA_RUNTIME2D_HAS_UI) && NOVA_RUNTIME2D_HAS_UI
                ScriptUiWindowCommand push1{};
                push1.kind = ScriptUiWindowCommandKind::Push;
                push1.windowId = StringView("win_core25_prefix");
                push1.rmlAssetOrContent = StringView("ui/core25_cand.rml");
                push1.isInlineRml = false;
                r = world.StageUiWindowCommand(push1);
                if (r.IsErr()) return r;
                ScriptUiWindowCommand pushDup{};
                pushDup.kind = ScriptUiWindowCommandKind::Push;
                pushDup.windowId = StringView("win_core25_prefix");
                pushDup.rmlAssetOrContent = StringView("ui/core25_cand.rml");
                pushDup.isInlineRml = false;
                return world.StageUiWindowCommand(pushDup);
#else
                return Result<void>::Failure(
                    Error{ErrorCode::AlreadyExists, StringView("Core25Ui"), StringView("ui disabled")});
#endif
            }

            case Mode::UiPushPrefixOk: {
                Result<void> r = writeCounter(cur + (lastPrimaryCount > 0u ? 1 : 0));
                if (r.IsErr()) return r;
#if defined(NOVA_RUNTIME2D_HAS_UI) && NOVA_RUNTIME2D_HAS_UI
                ScriptUiWindowCommand push1{};
                push1.kind = ScriptUiWindowCommandKind::Push;
                push1.windowId = StringView("win_core25_prefix");
                push1.rmlAssetOrContent = StringView("ui/core25_cand.rml");
                push1.isInlineRml = false;
                return world.StageUiWindowCommand(push1);
#else
                return Result<void>::Success();
#endif
            }

            case Mode::UiModalWithAllModules: {
                Result<void> r = writeCounter(cur + (lastPrimaryCount > 0u ? 1 : 0));
                if (r.IsErr()) return r;
                r = StageThreePresOps(world, ++presUuidCounter);
                if (r.IsErr()) return r;
#if defined(NOVA_RUNTIME2D_HAS_UI) && NOVA_RUNTIME2D_HAS_UI
                ScriptUiWindowCommand pushModal{};
                pushModal.kind = ScriptUiWindowCommandKind::Push;
                pushModal.windowId = StringView("win_core25_modal");
                pushModal.rmlAssetOrContent = StringView("ui/core25_modal.rml");
                pushModal.isInlineRml = false;
                pushModal.layerMode = UiLayerMode::Modal;
                return world.StageUiWindowCommand(pushModal);
#else
                return Result<void>::Success();
#endif
            }

            case Mode::UiActionTrack: {
                return writeCounter(cur + static_cast<int64_t>(lastUiActionCount));
            }

            case Mode::PresPreflightBadNef1Fail: {
                Result<void> r = writeCounter(cur + 44);
                if (r.IsErr()) return r;
                r = spawnTmp();
                if (r.IsErr()) return r;
#if defined(NOVA_RUNTIME2D_HAS_UI) && NOVA_RUNTIME2D_HAS_UI
                ScriptUiWindowCommand pushCand{};
                pushCand.kind = ScriptUiWindowCommandKind::Push;
                pushCand.windowId = StringView("win_core25_pres_pf");
                pushCand.rmlAssetOrContent = StringView("ui/core25_cand.rml");
                pushCand.isInlineRml = false;
                r = world.StageUiWindowCommand(pushCand);
                if (r.IsErr()) return r;
#endif
                r = world.SetTimeScale(0.50f);
                if (r.IsErr()) return r;
                r = world.TriggerHapticsPulse(0u, 0.50f, 0.25f, 80u);
                if (r.IsErr()) return r;
                r = StageThreePresOps(world, ++presUuidCounter);
                if (r.IsErr()) return r;
                // StageVfxEvent with undeclared NEF1 assetGuid MUST reject at PreflightStagedPresentationCommands!
                ScriptVfxEventRequest badEv{};
                badEv.effectAssetId = UINT64_C(0xDEAD0025);
                badEv.x = 64.0f;
                badEv.y = 64.0f;
                badEv.burstCount = 2u;
                badEv.scale = 1.0f;
                badEv.tintRgba = 0xFFFFFFFFu;
                return world.StageVfxEvent(badEv);
            }

            case Mode::PresPreflightBadSpineKeyFail: {
                Result<void> r = writeCounter(cur + 45);
                if (r.IsErr()) return r;
                r = StageThreePresOps(world, ++presUuidCounter);
                if (r.IsErr()) return r;
                // Out-of-range 64-bit Spine skin key MUST reject at PreflightStagedPresentationCommands!
                ScriptPresentationCmd badSpine{};
                badSpine.opcode = ScriptUnifiedOpCode::PresSpineSetSkin;
                badSpine.uuidHigh = UINT64_C(0x2501);
                badSpine.uuidLow = presUuidCounter;
                badSpine.keyB = UINT64_C(0x100000001);
                Result<uint32_t> sr = world.StagePresentationCommand(badSpine);
                return sr.IsErr() ? sr.GetError() : Result<void>::Success();
            }

            case Mode::PresGoodBatch: {
                Result<void> r = writeCounter(cur + (lastPrimaryCount > 0u ? 1 : 0));
                if (r.IsErr()) return r;
                return StageThreePresOps(world, ++presUuidCounter);
            }

            case Mode::PresFillTwoReceipts: {
                Result<void> r = writeCounter(cur + 1);
                if (r.IsErr()) return r;
                ScriptPresentationCmd inst{};
                inst.opcode = ScriptUnifiedOpCode::PresPrefabInstantiate;
                inst.assetGuid = UINT64_C(0x2500000000000010);
                inst.uuidHigh = UINT64_C(0x2502);
                inst.uuidLow = ++presUuidCounter;
                inst.f0 = 80.0f;
                inst.f1 = 80.0f;
                inst.f2 = 1.0f;
                inst.f3 = 1.0f;
                Result<uint32_t> ref = world.StagePresentationCommand(inst);
                if (ref.IsErr()) return ref.GetError();
                ScriptPresentationCmd spr{};
                spr.opcode = ScriptUnifiedOpCode::PresSpriteBind;
                spr.targetLocalRef = ref.Value();
                spr.assetGuid = kProjectTexGuid;
                spr.keyA = 1u;
                spr.f2 = 1.0f;
                spr.f3 = 1.0f;
                Result<uint32_t> r2 = world.StagePresentationCommand(spr);
                return r2.IsErr() ? r2.GetError() : Result<void>::Success();
            }

            case Mode::PresAckRange: {
                const uint32_t active = world.ActivePresentationReceiptCount();
                uint32_t acked = 0u;
                for (uint32_t i = 0u; i < active && acked < ackBatchCount; ++i) {
                    IScriptWorldContext::PresentationReceiptSummary sum{};
                    if (world.ReadActivePresentationReceiptAt(0u, sum)) {
                        Result<void> ar = world.AcknowledgePresentationReceipt(sum.requestId);
                        if (ar.IsErr()) return ar;
                        ++acked;
                    }
                }
                return Result<void>::Success();
            }

            case Mode::QuarantineRollbackFail: {
                Result<void> r = writeCounter(cur + 999);
                if (r.IsErr()) return r;
                failNextImport = true;
                return Result<void>::Failure(
                    Error{ErrorCode::InternalError, StringView("Core25Quarantine"), StringView("trigger rollback")});
            }

            case Mode::AckReceiptThenFail: {
                const uint32_t active = world.ActivePresentationReceiptCount();
                if (active > 0u) {
                    IScriptWorldContext::PresentationReceiptSummary sum{};
                    if (world.ReadActivePresentationReceiptAt(0u, sum)) {
                        Result<void> ar = world.AcknowledgePresentationReceipt(sum.requestId);
                        if (ar.IsErr()) return ar;
                    }
                }
                return Result<void>::Failure(
                    Error{ErrorCode::InternalError, StringView("Core25AckRollback"), StringView("fail after ack")});
            }
        }
        return Result<void>::Success();
    }
};

#if defined(NOVA_RUNTIME2D_HAS_UI) && NOVA_RUNTIME2D_HAS_UI
Result<void> Core25ConfigureHud(ui::UiWindowStack& stack) noexcept {
    Result<void> r = stack.EnsureDataModel(StringView("hud"));
    if (r.IsOk()) {
        r = stack.BindModelAction(StringView("hud"), StringView("ui_action"), kUiActionPrimary);
    }
    return r;
}
#endif

void RunCore25CrossModuleSuite(uint32_t workerThreads) noexcept {
    namespace rpres = nova::runtime2d::presentation;
    HeapAllocator heap;
    AllocatorContext alloc = heap.Context();
    {
        Result<Unique<NullDevice>> devRes = MakeNullDevice(alloc);
        R2D_CHECK(devRes.IsOk());
        Unique<NullDevice> dev = std::move(devRes.Value());

        Core25ScriptHost host{};
        Core25FaultHooks hooks{};
        Core25HapticsSink hapticsSink{};

        const input::ActionDef customActions[2]{
            {kActionPrimary, input::ActionValueType::Button, input::AggregateMode::MaxMagnitude, 0u},
            {kActionJump, input::ActionValueType::Button, input::AggregateMode::MaxMagnitude, 0u},
        };
        const input::InputBinding customBindings[2]{
            {1u, kActionPrimary, input::DeviceKind::Keyboard, KeyJ, 0u, 0u, 0u, input::kNoSlot, {}},
            {2u, kActionJump, input::DeviceKind::Keyboard, KeySpace, 0u, 0u, 0u, input::kNoSlot, {}},
        };

        Runtime2DApp app;
        ProjectConfig cfg{};
        cfg.allocator = alloc;
        cfg.device = dev.Get();
        cfg.scriptHost = &host;
        cfg.gameId = StringView("core25_tx_suite");
        cfg.buildId = StringView("core25-tx-r19");
        cfg.sessionId = UINT64_C(0xC025000000000001) + static_cast<uint64_t>(workerThreads);
        cfg.requireExplicitSessionIdentity = true;
        cfg.initialSceneName = StringView("stage_core25");
        cfg.initialLocale = StringView("en-US");
        cfg.width = 640u;
        cfg.height = 384u;
        cfg.enableUi = kTestUiBuilt;
        cfg.enableCompatibilityEmitter = true;
        cfg.headless = false;
        cfg.workerThreadCount = workerThreads;
        cfg.simulationMode = SimulationMode::ScriptDriven;
        cfg.simulationModeExplicit = true;
        cfg.driverPolicy = DriverSelectionPolicy::ExplicitRequired;
        cfg.inputMappingPolicy = RuntimeInputMappingPolicy::ExplicitRequired;
        cfg.customActions = Span<const input::ActionDef>(customActions, 2u);
        cfg.customBindings = Span<const input::InputBinding>(customBindings, 2u);
#if defined(NOVA_RUNTIME2D_HAS_UI) && NOVA_RUNTIME2D_HAS_UI
        cfg.configureHud = &Core25ConfigureHud;
#endif
        cfg.visibilityJobHookContext = &hooks;
        cfg.visibilityJobHook = &Core25VisibilityHook;
        cfg.postUpdatePluginContext = &hooks;
        cfg.postUpdatePluginHook = &Core25PostUpdateHook;

        R2D_CHECK(app.Initialize(cfg).IsOk());
        app.AttachHapticsSink(&hapticsSink);
        Result<uint64_t> padGen = app.SyncGamepadConnection(0u, true, UINT64_C(0xC0250001), true);
        R2D_CHECK(padGen.IsOk());

        // Register project UI RML files, 8x8 RGBA8 project texture, and explicit empty NPAC v1 catalog.
#if defined(NOVA_RUNTIME2D_HAS_UI) && NOVA_RUNTIME2D_HAS_UI
        R2D_CHECK(app.RegisterProjectUiFile(
            StringView("ui/core25_base.rml"),
            StringView("<rml><head><style>body{width:640px;height:384px;}"
                       "#btn_core25{position:absolute;left:40px;top:20px;width:120px;height:40px;display:block;}"
                       "</style></head><body data-model=\"hud\">"
                       "<button id=\"btn_core25\" data-event-click=\"ui_action(1)\">Go</button></body></rml>")).IsOk());
        R2D_CHECK(app.RegisterProjectUiFile(
            StringView("ui/core25_cand.rml"),
            StringView("<rml><body><div>Candidate</div></body></rml>")).IsOk());
        R2D_CHECK(app.RegisterProjectUiFile(
            StringView("ui/core25_modal.rml"),
            StringView("<rml><body><div>Modal</div></body></rml>")).IsOk());
#endif
        uint8_t texPixels[8u * 8u * 4u]{};
        for (size_t i = 0u; i < sizeof(texPixels); ++i) texPixels[i] = 255u;
        R2D_CHECK(app.RegisterProjectTextureRGBA8(Core25ScriptHost::kProjectTexGuid, 8u, 8u,
                                                  Span<const uint8_t>(texPixels, sizeof(texPixels)), false).IsOk());
        uint8_t emptyNpac[32]{};
        BuildCore25EmptyNpacV1(emptyNpac);
        R2D_CHECK(rpres::MountRuntimePresentationCatalog(
            app, Span<const uint8_t>(emptyNpac, sizeof(emptyNpac)), Span<const uint8_t>{}).IsOk());

        auto drain = [&]() noexcept { dev->CompleteAllSubmissions(); };
        uint64_t keyTs = 1000u;
        auto pressTapKey = [&](uint32_t key) noexcept {
            keyTs += 100u;
            R2D_CHECK(app.FeedKey(key, true, false, keyTs).IsOk());
            keyTs += 50u;
            R2D_CHECK(app.FeedKey(key, false, false, keyTs).IsOk());
        };
        auto isUuidAlive = [&](ScriptEntityUuid target) noexcept -> bool {
            ActiveSceneEntityInfo ents[64]{};
            const uint32_t cnt = app.QueryActiveSceneEntities(Span<ActiveSceneEntityInfo>(ents, 64u));
            for (uint32_t i = 0u; i < cnt; ++i) {
                if (ents[i].uuidHigh == target.high && ents[i].uuidLow == target.low) {
                    return true;
                }
            }
            return false;
        };

        // --------------------------------------------------------------------
        // S1: Baseline multi-module normal commit (Input+Scene+Script+Time+UI+Pres+VFX+Haptics)
        // --------------------------------------------------------------------
        pressTapKey(KeyJ);
        host.mode = Core25ScriptHost::Mode::BaselineCommit;
        R2D_CHECK(app.StepFixedTicks(1u).IsOk());
        drain();
        R2D_CHECK(app.CommittedStepCount() == 1u);
        R2D_CHECK(host.fieldCounter == 11);
        R2D_CHECK(host.lastPrimaryCount == 1u);
        R2D_CHECK(isUuidAlive(Core25ScriptHost::kUuidBase));
#if defined(NOVA_RUNTIME2D_HAS_UI) && NOVA_RUNTIME2D_HAS_UI
        R2D_CHECK(app.UiWindowStackDepth() == 1u);
#endif
        {
            const rpres::RuntimePresentationTelemetry pt = rpres::QueryRuntimePresentationTelemetry(app);
            R2D_CHECK(pt.committedPresentationBatches == 1u);
            R2D_CHECK(pt.committedPresentationOps == 3u);
            R2D_CHECK(pt.activeReceipts == 3u);
        }
        R2D_CHECK(fabs(app.GameplayTimeScale() - 0.75) < 1e-6);
        R2D_CHECK(app.IsGameplayHitstopActive() && fabs(app.GameplayHitstopRemainingSeconds() - 0.040) < 1e-4);
        R2D_CHECK(hapticsSink.nonZeroWrites == 1u);
        R2D_CHECK(app.ActiveGamepadRumbleCount() == 1u);

        // Cancel baseline haptics so later failure steps assert 0 active rumbles & 0 new non-zero writes.
        app.CancelAllGamepadHaptics();
        R2D_CHECK(app.ActiveGamepadRumbleCount() == 0u);

        // --------------------------------------------------------------------
        // S2a: Input stage rejection (Stage::First 33 active touches OutOfCapacity)
        // --------------------------------------------------------------------
        {
            const uint64_t hashBefore = app.ComputeWorldStateHash();
            const uint64_t commBefore = app.CommittedStepCount();
            const uint64_t rollBefore = app.RolledBackStepCount();
            const uint32_t callsBefore = host.stepCalls;
            const uint32_t hapBefore = hapticsSink.nonZeroWrites;
            for (uint64_t pid = 1u; pid <= 33u; ++pid) {
                R2D_CHECK(app.FeedTouch(input::EventKind::Down, 20.0f + static_cast<float>(pid), 260.0f, pid).IsOk());
            }
            host.mode = Core25ScriptHost::Mode::InputTrackOnly;
            const Result<void> ovRes = app.StepFixedTicks(1u);
            drain();
            R2D_CHECK(ovRes.IsErr() && ovRes.Code() == ErrorCode::OutOfCapacity);
            R2D_CHECK(app.LastFrameReport().failedStage == static_cast<uint8_t>(Stage::First));
            R2D_CHECK(host.stepCalls == callsBefore);
            R2D_CHECK(app.CommittedStepCount() == commBefore);
            R2D_CHECK(app.RolledBackStepCount() == rollBefore + 1u);
            R2D_CHECK(app.ComputeWorldStateHash() == hashBefore);
            R2D_CHECK(fabs(app.GameplayTimeScale() - 0.75) < 1e-6);
            R2D_CHECK(fabs(app.GameplayHitstopRemainingSeconds() - 0.040) < 1e-4);
            R2D_CHECK(hapticsSink.nonZeroWrites == hapBefore);

            // Recovery next valid step with fresh KeyJ consumes exactly once.
            pressTapKey(KeyJ);
            R2D_CHECK(app.StepFixedTicks(1u).IsOk());
            drain();
            R2D_CHECK(app.CommittedStepCount() == commBefore + 1u);
            R2D_CHECK(host.lastPrimaryCount == 1u && host.fieldCounter == 12);
        }

        // --------------------------------------------------------------------
        // S2b: Frozen input candidate retry + late input isolation
        // --------------------------------------------------------------------
        {
            const uint64_t hashBefore = app.ComputeWorldStateHash();
            const uint64_t commBefore = app.CommittedStepCount();
            pressTapKey(KeyJ);
            host.mode = Core25ScriptHost::Mode::InputTrackOnly;
            hooks.failPostUpdateNext = true;
            R2D_CHECK(app.StepFixedTicks(1u).IsErr());
            drain();
            R2D_CHECK(app.CommittedStepCount() == commBefore);
            R2D_CHECK(app.ComputeWorldStateHash() == hashBefore);
            R2D_CHECK(host.fieldCounter == 12);

            // Feed late KeySpace AFTER rollback -> must NOT pollute retry step!
            pressTapKey(KeySpace);
            R2D_CHECK(app.StepFixedTicks(1u).IsOk());
            drain();
            R2D_CHECK(app.CommittedStepCount() == commBefore + 1u);
            R2D_CHECK(host.lastPrimaryCount == 1u && host.lastJumpCount == 0u);
            R2D_CHECK(host.fieldCounter == 13);

            // Next valid step receives late KeySpace cleanly.
            R2D_CHECK(app.StepFixedTicks(1u).IsOk());
            drain();
            R2D_CHECK(host.lastPrimaryCount == 0u && host.lastJumpCount == 1u);
            R2D_CHECK(host.fieldCounter == 23);

            // Idle step replays neither key.
            R2D_CHECK(app.StepFixedTicks(1u).IsOk());
            drain();
            R2D_CHECK(host.lastPrimaryCount == 0u && host.lastJumpCount == 0u);
            R2D_CHECK(host.fieldCounter == 23);
        }

        // --------------------------------------------------------------------
        // S3: Scene stage rejection (hierarchy cycle) + receipt Ack rollback + exact-once retry
        // --------------------------------------------------------------------
        {
            const uint64_t hashBefore = app.ComputeWorldStateHash();
            const uint64_t commBefore = app.CommittedStepCount();
            const uint32_t rcptsBefore = rpres::QueryRuntimePresentationTelemetry(app).activeReceipts;
            const uint32_t hapBefore = hapticsSink.nonZeroWrites;
            pressTapKey(KeyJ);
            host.ackRequestId = 1u;
            host.mode = Core25ScriptHost::Mode::SceneCycleRollback;
            const Result<void> cycRes = app.StepFixedTicks(1u);
            drain();
            R2D_CHECK(cycRes.IsErr());
            R2D_CHECK(app.CommittedStepCount() == commBefore);
            R2D_CHECK(app.ComputeWorldStateHash() == hashBefore);
            R2D_CHECK(host.fieldCounter == 23);
            R2D_CHECK(!isUuidAlive(Core25ScriptHost::kUuidTmp));
            R2D_CHECK(rpres::QueryRuntimePresentationTelemetry(app).activeReceipts == rcptsBefore);
            R2D_CHECK(fabs(app.GameplayTimeScale() - 0.75) < 1e-6);
            R2D_CHECK(fabs(app.GameplayHitstopRemainingSeconds() - 0.040) < 1e-4);
            R2D_CHECK(hapticsSink.nonZeroWrites == hapBefore);
#if defined(NOVA_RUNTIME2D_HAS_UI) && NOVA_RUNTIME2D_HAS_UI
            R2D_CHECK(app.UiWindowStackDepth() == 1u);
#endif

            // Retry consumes frozen KeyJ once and commits Ack(1) (activeReceipts - 1).
            host.mode = Core25ScriptHost::Mode::SceneRetryCommit;
            R2D_CHECK(app.StepFixedTicks(1u).IsOk());
            drain();
            R2D_CHECK(app.CommittedStepCount() == commBefore + 1u);
            R2D_CHECK(host.lastPrimaryCount == 1u && host.fieldCounter == 24);
            R2D_CHECK(rpres::QueryRuntimePresentationTelemetry(app).activeReceipts == rcptsBefore - 1u);
            host.ackRequestId = 0u;
        }

        // --------------------------------------------------------------------
        // S4a & S4b: Script stage rejection (explicit fail & ignored ErrorLatch NaN)
        // --------------------------------------------------------------------
        {
            const uint64_t hashBefore = app.ComputeWorldStateHash();
            const uint64_t commBefore = app.CommittedStepCount();
            const uint32_t rcptsBefore = rpres::QueryRuntimePresentationTelemetry(app).activeReceipts;
            const uint32_t hapBefore = hapticsSink.nonZeroWrites;

            pressTapKey(KeyJ);
            host.ackRequestId = 2u;
            host.mode = Core25ScriptHost::Mode::ScriptExplicitFail;
            R2D_CHECK(app.StepFixedTicks(1u).IsErr());
            drain();
            R2D_CHECK(app.CommittedStepCount() == commBefore);
            R2D_CHECK(app.ComputeWorldStateHash() == hashBefore);
            R2D_CHECK(!isUuidAlive(Core25ScriptHost::kUuidTmp));
            R2D_CHECK(rpres::QueryRuntimePresentationTelemetry(app).activeReceipts == rcptsBefore);
            R2D_CHECK(fabs(app.GameplayTimeScale() - 0.75) < 1e-6);
            R2D_CHECK(hapticsSink.nonZeroWrites == hapBefore);

            // Retry frozen KeyJ cleanly.
            host.ackRequestId = 0u;
            host.mode = Core25ScriptHost::Mode::InputTrackOnly;
            R2D_CHECK(app.StepFixedTicks(1u).IsOk());
            drain();
            R2D_CHECK(host.lastPrimaryCount == 1u && host.fieldCounter == 25);

            // S4b: Script ignores ErrorLatch (SetTimeScale(NaN)) and returns Ok -> MUST still abort!
            const uint64_t hashBeforeNan = app.ComputeWorldStateHash();
            pressTapKey(KeyJ);
            host.mode = Core25ScriptHost::Mode::ScriptIgnoredNanLatch;
            const Result<void> nanRes = app.StepFixedTicks(1u);
            drain();
            R2D_CHECK(nanRes.IsErr() && nanRes.Code() == ErrorCode::InvalidArgument);
            R2D_CHECK(app.ComputeWorldStateHash() == hashBeforeNan);
            R2D_CHECK(fabs(app.GameplayTimeScale() - 0.75) < 1e-6);

            host.mode = Core25ScriptHost::Mode::InputTrackOnly;
            R2D_CHECK(app.StepFixedTicks(1u).IsOk());
            drain();
            R2D_CHECK(host.lastPrimaryCount == 1u && host.fieldCounter == 26);
        }

        // --------------------------------------------------------------------
        // S5a/b/c/d: Time & Haptics stage rejection (pre-Sim, PostUpdate non-default,
        //            realtime AdvanceFrame(1/60) PostUpdate rollback + unblocked retry + committed haptics!)
        // --------------------------------------------------------------------
        {
            const uint64_t hashBefore = app.ComputeWorldStateHash();
            const uint64_t commBefore = app.CommittedStepCount();
            const uint32_t hapBefore = hapticsSink.nonZeroWrites;

            // S5a: pre-FixedSimulate failure preserves non-default (0.75, 0.040s).
            host.mode = Core25ScriptHost::Mode::TimePreSimFail;
            R2D_CHECK(app.StepFixedTicks(1u).IsErr());
            drain();
            R2D_CHECK(app.CommittedStepCount() == commBefore);
            R2D_CHECK(app.ComputeWorldStateHash() == hashBefore);
            R2D_CHECK(fabs(app.GameplayTimeScale() - 0.75) < 1e-6);
            R2D_CHECK(fabs(app.GameplayHitstopRemainingSeconds() - 0.040) < 1e-4);
            R2D_CHECK(hapticsSink.nonZeroWrites == hapBefore);

            // Drain S5a's frozen retry candidate cleanly before feeding S5b's KeyJ.
            host.mode = Core25ScriptHost::Mode::Idle;
            R2D_CHECK(app.StepFixedTicks(1u).IsOk());
            drain();
            const uint64_t hashBeforeS5b = app.ComputeWorldStateHash();
            const uint64_t commBeforeS5b = app.CommittedStepCount();

            // S5b: Stage::PostUpdate visibilityJobHook failure with ALL modules mutated!
            const uint64_t presRollBefore =
                rpres::QueryRuntimePresentationTelemetry(app).rolledBackPresentationBatches;
            pressTapKey(KeyJ);
            host.mode = Core25ScriptHost::Mode::TimeAndAllModulesMutate;
            hooks.failVisibilityNext.store(true, std::memory_order_release);
            const Result<void> postFail = app.StepFixedTicks(1u);
            drain();
            R2D_CHECK(postFail.IsErr());
            R2D_CHECK(app.CommittedStepCount() == commBeforeS5b);
            R2D_CHECK(app.ComputeWorldStateHash() == hashBeforeS5b);
            R2D_CHECK(host.fieldCounter == 26);
            R2D_CHECK(fabs(app.GameplayTimeScale() - 0.75) < 1e-6);
            R2D_CHECK(app.IsGameplayHitstopActive() && fabs(app.GameplayHitstopRemainingSeconds() - 0.040) < 1e-4);
            R2D_CHECK(hapticsSink.nonZeroWrites == hapBefore);
            R2D_CHECK(app.ActiveGamepadRumbleCount() == 0u);
            R2D_CHECK(rpres::QueryRuntimePresentationTelemetry(app).rolledBackPresentationBatches ==
                      presRollBefore + 1u);
#if defined(NOVA_RUNTIME2D_HAS_UI) && NOVA_RUNTIME2D_HAS_UI
            R2D_CHECK(app.UiWindowStackDepth() == 1u);
#endif

            // Retry step consumes frozen KeyJ once & proves 0 leaked timeScale/hitstop/haptics/presentation/UI ops!
            host.mode = Core25ScriptHost::Mode::InputTrackOnly;
            R2D_CHECK(app.StepFixedTicks(1u).IsOk());
            drain();
            R2D_CHECK(app.CommittedStepCount() == commBeforeS5b + 1u);
            R2D_CHECK(host.lastPrimaryCount == 1u && host.fieldCounter == 27);
            R2D_CHECK(fabs(app.GameplayTimeScale() - 0.75) < 1e-6);
            R2D_CHECK(app.IsGameplayHitstopActive() && fabs(app.GameplayHitstopRemainingSeconds() - 0.040) < 1e-4);
            R2D_CHECK(hapticsSink.nonZeroWrites == hapBefore);

            // S5c & S5d: Realtime AdvanceFrame(1/60) PostUpdate rollback -> clear fault -> unblocked retry
            //            commits EXACTLY 1 step, applies TimeScale(0.5) + Hitstop(0.125s), and writes Haptics 1x!
            R2D_CHECK(app.SetGameplayTimeScale(1.0).IsOk());
            app.ClearGameplayHitstop();
            app.CancelAllGamepadHaptics();
            const uint64_t rtCommBefore = app.CommittedStepCount();
            const uint32_t rtHapBefore = hapticsSink.nonZeroWrites;

            host.mode = Core25ScriptHost::Mode::TimeAndAllModulesMutate;
            hooks.failVisibilityNext.store(true, std::memory_order_release);
            R2D_CHECK(app.AdvanceFrame(1.0 / 60.0).IsErr());
            drain();
            R2D_CHECK(app.CommittedStepCount() == rtCommBefore);
            R2D_CHECK(fabs(app.GameplayTimeScale() - 1.0) < 1e-6);
            R2D_CHECK(!app.IsGameplayHitstopActive());
            R2D_CHECK(app.ActiveGamepadRumbleCount() == 0u);
            R2D_CHECK(hapticsSink.nonZeroWrites == rtHapBefore);

            // Retry AdvanceFrame(1/60) with fault cleared -> NOT frozen by leaked hitstop!
            R2D_CHECK(app.AdvanceFrame(1.0 / 60.0).IsOk());
            drain();
            R2D_CHECK(app.CommittedStepCount() == rtCommBefore + 1u);
            R2D_CHECK(app.LastFrameReport().committedSteps == 1u);
            R2D_CHECK(fabs(app.GameplayTimeScale() - 0.5) < 1e-6);
            R2D_CHECK(app.IsGameplayHitstopActive() && fabs(app.GameplayHitstopRemainingSeconds() - 0.125) < 1e-4);
            R2D_CHECK(app.ActiveGamepadRumbleCount() == 1u);
            R2D_CHECK(hapticsSink.nonZeroWrites == rtHapBefore + 1u);

            // Clean up post_tmp window and reset time/haptics for S6-S8.
#if defined(NOVA_RUNTIME2D_HAS_UI) && NOVA_RUNTIME2D_HAS_UI
            R2D_CHECK(app.CloseUiWindow(StringView("win_core25_post_tmp")).IsOk());
            R2D_CHECK(app.UiWindowStackDepth() == 1u);
#endif
            R2D_CHECK(app.SetGameplayTimeScale(1.0).IsOk());
            app.ClearGameplayHitstop();
            app.CancelAllGamepadHaptics();
        }

        // --------------------------------------------------------------------
        // S6a/b/c: UI stage rejection (Prepare duplicate reverse-cancel, PostUpdate
        //          modal rollback, UI click action rollback + exact-once retry)
        // --------------------------------------------------------------------
#if defined(NOVA_RUNTIME2D_HAS_UI) && NOVA_RUNTIME2D_HAS_UI
        {
            const uint64_t hashBefore = app.ComputeWorldStateHash();
            const uint64_t commBefore = app.CommittedStepCount();
            const uint32_t hapBefore = hapticsSink.nonZeroWrites;

            // S6a: Prepare-stage duplicate window rejects with AlreadyExists & reverse-cancels prefix!
            pressTapKey(KeyJ);
            host.mode = Core25ScriptHost::Mode::UiPrepareDuplicateFail;
            const Result<void> uiPrepRes = app.StepFixedTicks(1u);
            drain();
            R2D_CHECK(uiPrepRes.IsErr() && uiPrepRes.Code() == ErrorCode::AlreadyExists);
            R2D_CHECK(app.CommittedStepCount() == commBefore);
            R2D_CHECK(app.ComputeWorldStateHash() == hashBefore);
            R2D_CHECK(app.UiWindowStackDepth() == 1u);
            R2D_CHECK(!isUuidAlive(Core25ScriptHost::kUuidTmp));
            R2D_CHECK(fabs(app.GameplayTimeScale() - 1.0) < 1e-6);
            R2D_CHECK(hapticsSink.nonZeroWrites == hapBefore);

            // Retry commits win_core25_prefix once & consumes KeyJ once.
            host.mode = Core25ScriptHost::Mode::UiPushPrefixOk;
            R2D_CHECK(app.StepFixedTicks(1u).IsOk());
            drain();
            R2D_CHECK(app.UiWindowStackDepth() == 2u && host.lastPrimaryCount == 1u);
            R2D_CHECK(app.CloseUiWindow(StringView("win_core25_prefix")).IsOk());
            R2D_CHECK(app.UiWindowStackDepth() == 1u);

            // S6b: PostUpdate rollback of prepared modal window -> modal barrier untouched!
            const uint64_t barrierBefore = app.ModalBarrierChangeCount();
            const uint64_t hashBeforeModal = app.ComputeWorldStateHash();
            pressTapKey(KeyJ);
            host.mode = Core25ScriptHost::Mode::UiModalWithAllModules;
            hooks.failPostUpdateNext = true;
            R2D_CHECK(app.StepFixedTicks(1u).IsErr());
            drain();
            R2D_CHECK(!app.HasActiveModalUiWindow());
            R2D_CHECK(app.ModalBarrierChangeCount() == barrierBefore);
            R2D_CHECK(app.UiWindowStackDepth() == 1u);
            R2D_CHECK(app.ComputeWorldStateHash() == hashBeforeModal);

            // Retry opens modal once and consumes KeyJ once.
            R2D_CHECK(app.StepFixedTicks(1u).IsOk());
            drain();
            R2D_CHECK(app.HasActiveModalUiWindow() && app.UiWindowStackDepth() == 2u && host.lastPrimaryCount == 1u);
            R2D_CHECK(app.CloseUiWindow(StringView("win_core25_modal")).IsOk());
            R2D_CHECK(!app.HasActiveModalUiWindow() && app.UiWindowStackDepth() == 1u);

            // S6c: UI button click action PostUpdate rollback -> exact-once delivery on retry -> 0 on idle!
            R2D_CHECK(app.RenderFrame().IsOk());
            drain();
            const Result<bool> clickRes = app.ClickPointer(80, 36, 1u, 1000u);
            R2D_CHECK(clickRes.IsOk() && clickRes.Value());
            const int64_t counterBeforeClick = host.fieldCounter;
            host.mode = Core25ScriptHost::Mode::UiActionTrack;
            hooks.failPostUpdateNext = true;
            R2D_CHECK(app.StepFixedTicks(1u).IsErr());
            drain();
            R2D_CHECK(app.PendingUiActionCount() == 1u);
            R2D_CHECK(host.fieldCounter == counterBeforeClick);

            // Retry delivers UI action EXACTLY ONCE!
            R2D_CHECK(app.StepFixedTicks(1u).IsOk());
            drain();
            R2D_CHECK(host.lastUiActionCount == 1u);
            R2D_CHECK(host.fieldCounter == counterBeforeClick + 1);
            R2D_CHECK(app.PendingUiActionCount() == 0u);

            // Next idle step delivers 0 UI actions.
            R2D_CHECK(app.StepFixedTicks(1u).IsOk());
            drain();
            R2D_CHECK(host.lastUiActionCount == 0u);
            R2D_CHECK(host.fieldCounter == counterBeforeClick + 1);
        }
#endif

        // --------------------------------------------------------------------
        // S7a/b/c: Presentation stage rejection (Preflight undeclared NEF1 + bad Spine key,
        //          PostUpdate rollback of presentation batch, 64-slot receipt ring exact-full + overflow isolation)
        // --------------------------------------------------------------------
        {
            const uint64_t hashBefore = app.ComputeWorldStateHash();
            const rpres::RuntimePresentationTelemetry ptBefore = rpres::QueryRuntimePresentationTelemetry(app);
            const uint32_t hapBefore = hapticsSink.nonZeroWrites;

            // S7a-1: Undeclared NEF1 rejected in PreflightStagedPresentationCommands after Scene+UI prepared!
            pressTapKey(KeyJ);
            host.mode = Core25ScriptHost::Mode::PresPreflightBadNef1Fail;
            const Result<void> pfNef = app.StepFixedTicks(1u);
            drain();
            R2D_CHECK(pfNef.IsErr() && pfNef.Code() == ErrorCode::NotFound);
            R2D_CHECK(app.ComputeWorldStateHash() == hashBefore);
            R2D_CHECK(!isUuidAlive(Core25ScriptHost::kUuidTmp));
            R2D_CHECK(fabs(app.GameplayTimeScale() - 1.0) < 1e-6);
            R2D_CHECK(hapticsSink.nonZeroWrites == hapBefore);
#if defined(NOVA_RUNTIME2D_HAS_UI) && NOVA_RUNTIME2D_HAS_UI
            R2D_CHECK(app.UiWindowStackDepth() == 1u);
#endif
            {
                const rpres::RuntimePresentationTelemetry ptAfter = rpres::QueryRuntimePresentationTelemetry(app);
                R2D_CHECK(ptAfter.activeReceipts == ptBefore.activeReceipts);
                R2D_CHECK(ptAfter.presentationSceneNodeCount == ptBefore.presentationSceneNodeCount);
            }

            // S7a-2: Bad Spine skin key (>UINT32_MAX) rejected in PreflightStagedPresentationCommands!
            host.mode = Core25ScriptHost::Mode::PresPreflightBadSpineKeyFail;
            const Result<void> pfSpine = app.StepFixedTicks(1u);
            drain();
            R2D_CHECK(pfSpine.IsErr() && pfSpine.Code() == ErrorCode::InvalidArgument);
            R2D_CHECK(app.ComputeWorldStateHash() == hashBefore);
            R2D_CHECK(rpres::QueryRuntimePresentationTelemetry(app).activeReceipts == ptBefore.activeReceipts);

            // Retry good presentation batch -> consumes frozen KeyJ once & commits 3 receipts!
            host.mode = Core25ScriptHost::Mode::PresGoodBatch;
            R2D_CHECK(app.StepFixedTicks(1u).IsOk());
            drain();
            R2D_CHECK(host.lastPrimaryCount == 1u);
            R2D_CHECK(rpres::QueryRuntimePresentationTelemetry(app).activeReceipts == ptBefore.activeReceipts + 3u);

            // S7b: PostUpdate rollback of staged presentation batch!
            const rpres::RuntimePresentationTelemetry ptBeforePost = rpres::QueryRuntimePresentationTelemetry(app);
            pressTapKey(KeyJ);
            host.mode = Core25ScriptHost::Mode::PresGoodBatch;
            hooks.failPostUpdateNext = true;
            R2D_CHECK(app.StepFixedTicks(1u).IsErr());
            drain();
            {
                const rpres::RuntimePresentationTelemetry ptAfterPost = rpres::QueryRuntimePresentationTelemetry(app);
                R2D_CHECK(ptAfterPost.rolledBackPresentationBatches == ptBeforePost.rolledBackPresentationBatches + 1u);
                R2D_CHECK(ptAfterPost.committedPresentationBatches == ptBeforePost.committedPresentationBatches);
                R2D_CHECK(ptAfterPost.activeReceipts == ptBeforePost.activeReceipts);
                R2D_CHECK(ptAfterPost.presentationSceneNodeCount == ptBeforePost.presentationSceneNodeCount);
                R2D_CHECK(ptAfterPost.activeTweenRoots == ptBeforePost.activeTweenRoots);
            }
            // Retry commits cleanly.
            R2D_CHECK(app.StepFixedTicks(1u).IsOk());
            drain();
            R2D_CHECK(host.lastPrimaryCount == 1u);
            R2D_CHECK(rpres::QueryRuntimePresentationTelemetry(app).activeReceipts ==
                      ptBeforePost.activeReceipts + 3u);

            // S7c: Fill receipt ring to exact 64 slots -> overflow rejects presentation batch as a whole
            //      WITHOUT blocking authoritative simulation commit!
            uint32_t curRcpts = rpres::QueryRuntimePresentationTelemetry(app).activeReceipts;
            if ((curRcpts % 2u) != 0u) {
                host.ackBatchCount = 1u;
                host.mode = Core25ScriptHost::Mode::PresAckRange;
                R2D_CHECK(app.StepFixedTicks(1u).IsOk());
                drain();
                curRcpts = rpres::QueryRuntimePresentationTelemetry(app).activeReceipts;
            }
            host.mode = Core25ScriptHost::Mode::PresFillTwoReceipts;
            while (curRcpts < 64u) {
                R2D_CHECK(app.StepFixedTicks(1u).IsOk());
                drain();
                curRcpts = rpres::QueryRuntimePresentationTelemetry(app).activeReceipts;
            }
            R2D_CHECK(curRcpts == 64u);

            const uint64_t commAtFull = app.CommittedStepCount();
            const int64_t counterAtFull = host.fieldCounter;
            const rpres::RuntimePresentationTelemetry ptAtFull = rpres::QueryRuntimePresentationTelemetry(app);
            // Overflow step: authoritative simulation commits (+1), presentation batch rejected atomically (+2)!
            host.mode = Core25ScriptHost::Mode::PresFillTwoReceipts;
            R2D_CHECK(app.StepFixedTicks(1u).IsOk());
            drain();
            R2D_CHECK(app.CommittedStepCount() == commAtFull + 1u);
            R2D_CHECK(host.fieldCounter == counterAtFull + 1);
            {
                const rpres::RuntimePresentationTelemetry ptOver = rpres::QueryRuntimePresentationTelemetry(app);
                R2D_CHECK(ptOver.activeReceipts == 64u);
                R2D_CHECK(ptOver.receiptOverflowRejected == ptAtFull.receiptOverflowRejected + 2u);
                R2D_CHECK(ptOver.presentationSceneNodeCount == ptAtFull.presentationSceneNodeCount);
            }

            // Acknowledge 4 receipts (64 -> 60) -> next presentation batch commits cleanly (60 -> 62)!
            host.ackBatchCount = 4u;
            host.mode = Core25ScriptHost::Mode::PresAckRange;
            R2D_CHECK(app.StepFixedTicks(1u).IsOk());
            drain();
            R2D_CHECK(rpres::QueryRuntimePresentationTelemetry(app).activeReceipts == 60u);

            host.mode = Core25ScriptHost::Mode::PresFillTwoReceipts;
            R2D_CHECK(app.StepFixedTicks(1u).IsOk());
            drain();
            R2D_CHECK(rpres::QueryRuntimePresentationTelemetry(app).activeReceipts == 62u);
        }

        // --------------------------------------------------------------------
        // S7d: Rolled-back receipt Ack MUST NOT leak into a subsequent non-WorldContext commit!
        // --------------------------------------------------------------------
        {
            const uint32_t rcptsBefore = rpres::QueryRuntimePresentationTelemetry(app).activeReceipts;
            R2D_CHECK(rcptsBefore > 0u);
            host.mode = Core25ScriptHost::Mode::AckReceiptThenFail;
            R2D_CHECK(app.StepFixedTicks(1u).IsErr());
            drain();
            R2D_CHECK(rpres::QueryRuntimePresentationTelemetry(app).activeReceipts == rcptsBefore);

            // Next step runs Path B (legacy Step, bypassing scriptWorldCtx->Bind) -> stale ack MUST NOT commit!
            host.useWorldContext = false;
            R2D_CHECK(app.StepFixedTicks(1u).IsOk());
            drain();
            R2D_CHECK(rpres::QueryRuntimePresentationTelemetry(app).activeReceipts == rcptsBefore);
            host.useWorldContext = true;
        }

        // --------------------------------------------------------------------
        // S8: Irrecoverable Rollback -> WorldQuarantined -> Explicit ApplyWorldSnapshot Recovery
        // --------------------------------------------------------------------
        {
            Result<WorldSnapshotData> snapRes = app.TryExportWorldSnapshot();
            R2D_CHECK(snapRes.IsOk());
            const WorldSnapshotData savedSnap = snapRes.Value();
            const uint64_t commBeforeQ = app.CommittedStepCount();

            host.mode = Core25ScriptHost::Mode::QuarantineRollbackFail;
            R2D_CHECK(app.StepFixedTicks(1u).IsErr());
            drain();
            R2D_CHECK(app.IsWorldQuarantined());
            R2D_CHECK(!app.LastRecoveryError().IsOk());

            // Quarantined world rejects subsequent steps with InvalidState.
            host.mode = Core25ScriptHost::Mode::Idle;
            const Result<void> blocked = app.StepFixedTicks(1u);
            R2D_CHECK(blocked.IsErr() && blocked.Code() == ErrorCode::InvalidState);
            R2D_CHECK(app.CommittedStepCount() == commBeforeQ);

            // Explicit ApplyWorldSnapshot clears quarantine and restores normal stepping!
            R2D_CHECK(app.ApplyWorldSnapshot(savedSnap).IsOk());
            drain();
            R2D_CHECK(!app.IsWorldQuarantined());
            host.mode = Core25ScriptHost::Mode::InputTrackOnly;
            pressTapKey(KeyJ);
            R2D_CHECK(app.StepFixedTicks(1u).IsOk());
            drain();
            R2D_CHECK(app.CommittedStepCount() == commBeforeQ + 1u);
            R2D_CHECK(host.lastPrimaryCount == 1u);
        }

        app.Shutdown();
        R2D_CHECK(dev->WaitIdle().IsOk() && dev->Stats().liveResources == 0u && dev->PendingDeferredCount() == 0u);
    }
    R2D_CHECK(heap.ActiveCount() == 0u && heap.ActiveBytes() == 0u && heap.InvalidDeallocationCount() == 0u);
}

} // namespace

void TestCore25CrossModuleFixedStepTransactions() {
    printf("[39] CORE-25: Full 6/6-stage cross-module fixed-step transactions (0-worker & 2-worker)\n");
    RunCore25CrossModuleSuite(0u);
    RunCore25CrossModuleSuite(2u);
}

void ReportSuite(const char* name, int failuresBefore) noexcept {
    if (gFailures == failuresBefore) {
        printf("RUNTIME2D_SUITE %s\n", name);
    } else {
        printf("RUNTIME2D_FAIL %s failures=%d\n", name, gFailures - failuresBefore);
    }
}

R2D_NOINLINE void RunTestIsolated(void (*fn)(), const char* name) {
    const int failuresBefore = gFailures;
    fn();
    ReportSuite(name, failuresBefore);
}
R2D_NOINLINE void RunTestIsolatedArg(void (*fn)(const char*), const char* arg, const char* name) {
    const int failuresBefore = gFailures;
    fn(arg);
    ReportSuite(name, failuresBefore);
}

} // namespace

int main(int argc, char** argv) {
    const char* tmpDir = (argc > 1 && argv[1] != nullptr && argv[1][0] != '\0') ? argv[1] : nullptr;
    void (*volatile run0)(void (*)(), const char*) = &RunTestIsolated;
    void (*volatile run1)(void (*)(const char*), const char*, const char*) = &RunTestIsolatedArg;
#define R2D_RUN_CASE(test) run0(&test, #test)
#define R2D_RUN_CASE_ARG(test, arg) run1(&test, arg, #test)
    printf("RUNTIME2D_PROFILE dascript=%s ui=%s\n", kTestDaScriptBuilt ? "ON" : "OFF", kTestUiBuilt ? "ON" : "OFF");
    R2D_RUN_CASE(TestKernelFixedStepDeterminism);
    R2D_RUN_CASE(TestInitialLocaleTables);
    R2D_RUN_CASE(TestInputActionsAndAntiStickyFocusLost);
    R2D_RUN_CASE(TestLocalizationUiReadbackAndMemory);
    if constexpr (kTestDaScriptBuilt) {
        R2D_RUN_CASE(TestP002TransactionalScriptAndLevels);
    } else {
        puts("RUNTIME2D_SKIP TestP002TransactionalScriptAndLevels requires=dascript");
        run0(&TestP002TransactionalScriptAndLevels, "TestLevelsWithoutScript");
    }
    R2D_RUN_CASE_ARG(TestExternalPngLoadingAndFallback, tmpDir);
    R2D_RUN_CASE(TestWorkerThreadConfigAndDrain);
    R2D_RUN_CASE(AuditRecovery);
    R2D_RUN_CASE(TestScriptDrivenModeAndDataSubsystems);
#if defined(NOVA_RUNTIME2D_HAS_DASCRIPT) && (NOVA_RUNTIME2D_HAS_DASCRIPT == 1)
#if defined(NOVA_RUNTIME2D_HAS_UI) && NOVA_RUNTIME2D_HAS_UI
    R2D_RUN_CASE(TestPausedScriptUi);
#else
    puts("RUNTIME2D_SKIP TestPausedScriptUi requires=ui");
#endif
    R2D_RUN_CASE(TestInterpreterTransientHeaps);
#else
    puts("RUNTIME2D_SKIP TestPausedScriptUi requires=dascript,ui");
    puts("RUNTIME2D_SKIP TestInterpreterTransientHeaps requires=dascript");
#endif
#if defined(NOVA_RUNTIME2D_HAS_UI) && NOVA_RUNTIME2D_HAS_UI
    R2D_RUN_CASE(TestUiDeviceDetach);
#else
    puts("RUNTIME2D_SKIP TestUiDeviceDetach requires=ui");
#endif
    R2D_RUN_CASE(TestDeviceLostAndRebindRecovery);
    R2D_RUN_CASE(TestSceneActorTurnover);
    R2D_RUN_CASE(TestDriverBoundaryAndLegacyIsolation);
    R2D_RUN_CASE(TestC2202TrackedMemorySessionAndFaultInjection);
    R2D_RUN_CASE(TestC2202SceneSyncJobsAndVfxIntegration);
    R2D_RUN_CASE(TestC2202TwoPhaseScriptAndExtensionReload);
    R2D_RUN_CASE(TestC2202MinimalRecoveryComparison);
    R2D_RUN_CASE(TestC2203DiagnosticsIdentityAndExplicitEntry);
    R2D_RUN_CASE(TestC2203PalLifecycleAndCameraSafeArea);
#if defined(NOVA_RUNTIME2D_HAS_UI) && NOVA_RUNTIME2D_HAS_UI
    R2D_RUN_CASE(TestC11SafeHudReflow);
#else
    puts("RUNTIME2D_SKIP TestC11SafeHudReflow requires=ui");
#endif
    R2D_RUN_CASE(TestC2203ExplicitInputRoutingAndWindowStack);
    R2D_RUN_CASE(TestC2203JointLocalePublishAndZeroScratchUi);
    R2D_RUN_CASE(TestC2204ReadOnlyStageExtractAndVisibilitySeparation);
    R2D_RUN_CASE(TestC2204RenderGraph7SlotAndBatchFramesCounterexamples);
    R2D_RUN_CASE(TestC2204AssetLeasesCookedBundleAndFenceRetirement);
    R2D_RUN_CASE(TestC2204Builtin4PipelinesAndProjectWarmupManifest);
    R2D_RUN_CASE(TestC2204VfxEffectJsonViewportCullingAndDeviceRebuildFailure);
    R2D_RUN_CASE(TestAuditP002InStepRestartPostUpdateRollback);
    R2D_RUN_CASE(TestAuditP102UiActionRollbackAndExactOnceDelivery);
    R2D_RUN_CASE(TestC2205EndToEndLifecycleProbeDeviceLossAndReentry);
    R2D_RUN_CASE(TestC2205PartialStartupFailureReverseUnwindAndZeroLeaks);
    R2D_RUN_CASE(TestTd015ExactWrittenRangeTracking);
    R2D_RUN_CASE(TestTd014WholeFramePreflightAndNoDoubleUpload);
#if defined(NOVA_RUNTIME2D_HAS_UI) && NOVA_RUNTIME2D_HAS_UI
    R2D_RUN_CASE(TestTd016TransactionalWindowStackOperations);
#else
    puts("RUNTIME2D_SKIP TestTd016TransactionalWindowStackOperations requires=ui");
#endif
    R2D_RUN_CASE(TestTd020PhysicalPassMergingAndBoundaries);
    R2D_RUN_CASE(TestCore25CrossModuleFixedStepTransactions);
#undef R2D_RUN_CASE_ARG
#undef R2D_RUN_CASE

    if (gFailures == 0) {
        printf("PASS: engine/runtime_2d test suite (0 failures)\n");
        return 0;
    }
    printf("FAIL: engine/runtime_2d test suite (%d failures)\n", gFailures);
    return 1;
}

#include <emscripten.h>
#include <inttypes.h>
#include <stdio.h>

#include "backends/null/null_device.hpp"
#include "memory/allocator.hpp"
#include "runtime_app.hpp"
#include "arena_simulation.hpp"

// The host event is synthetic. Runtime rendering, cache and retirement remain untouched.
EM_JS(void, SimulateFontCompletion, (), {
    const state = globalThis.__novaWebCanvasGlyphState || (globalThis.__novaWebCanvasGlyphState = {});
    state.fontLoadGen = ((state.fontLoadGen || 0) + 1) | 0;
});

namespace {

using namespace nova;
using namespace nova::runtime2d;

#define CHECK(expr) \
    do { \
        if (!(expr)) { \
            printf("FAIL line %d: %s\n", __LINE__, #expr); \
            return false; \
        } \
    } while (0)

void Log(const char* step, ExternalViewCacheStats stats) noexcept {
    printf("%s active=%u pending=%u creates=%" PRIu64 " invalidations=%" PRIu64
           " reclaims=%" PRIu64 " generation=%" PRIu64 " hits=%" PRIu64 "\n",
           step, stats.activeCount, stats.retiredPendingCount, stats.creates, stats.invalidations,
           stats.reclaims, stats.lastGeneration, stats.hits);
}

bool Exercise(HeapAllocator& heap) noexcept {
    rhi::DeviceDesc desc{};
    desc.backend = rhi::BackendType::Null;
    desc.uploadRingBytes = 4u * 1024u * 1024u;
    auto device = rhi::NullDevice::Create(heap.Context(), desc);
    CHECK(device.IsOk());
    auto& dev = *device.Value();

    Runtime2DApp app;
    ProjectConfig cfg{};
    cfg.allocator = heap.Context();
    cfg.device = &dev;
    cfg.gameId = StringView("ui_view_lifetime");
    test::UseArena(cfg);
    cfg.initialLocale = StringView("zh-Hans");
    cfg.enableUi = true;
    CHECK(app.Initialize(cfg).IsOk());
    CHECK(app.StepFixedTicks(3u).IsOk());
    dev.CompleteSubmissionsUpTo(dev.LastSubmittedToken().value);
    CHECK(app.RenderFrame().IsOk());
    const auto first = app.ExternalViewStats();
    Log("first", first);
    CHECK(first.activeCount > 0u);
    dev.CompleteSubmissionsUpTo(dev.LastSubmittedToken().value);
    CHECK(app.RenderFrame().IsOk());
    const auto steady = app.ExternalViewStats();
    Log("steady", steady);
    CHECK(steady.hits > first.hits && steady.creates == first.creates);
    CHECK(app.CloseUiWindow(StringView("absent")).IsErr());
    const auto rejected = app.ExternalViewStats();
    CHECK(rejected.invalidations == steady.invalidations && rejected.activeCount == steady.activeCount);
    // Switch language, close an overlay, then restore the original language.
    for (uint32_t index = 0u; index < 3u; ++index) {
        if (index == 1u) {
            static constexpr char kOverlay[] =
                "<rml><head><title>Toast</title></head><body style='position:absolute;left:10px;"
                "top:10px;width:120px;height:40px;'><div id='toast'>Toast</div></body></rml>";
            CHECK(app.PushUiWindow(StringView("toast"), StringView(kOverlay), UiLayerMode::Overlay).IsOk());
            dev.CompleteSubmissionsUpTo(dev.LastSubmittedToken().value);
            CHECK(app.RenderFrame().IsOk());
        }
        const auto before = app.ExternalViewStats();
        Log("before", before);
        CHECK(before.activeCount > 0u);
        if (index == 1u) {
            CHECK(app.CloseUiWindow(StringView("toast")).IsOk());
            CHECK(app.UiWindowStackDepth() == 1u);
        } else {
            CHECK(app.SetLocale(index == 0u ? StringView("en-US") : StringView("zh-Hans")).IsOk());
        }
        const auto removed = app.ExternalViewStats();
        Log(index == 1u ? "close" : "locale", removed);
        CHECK(removed.activeCount == 0u);
        CHECK(removed.invalidations >= before.invalidations + before.activeCount);
        dev.CompleteSubmissionsUpTo(dev.LastSubmittedToken().value);
        CHECK(app.RenderFrame().IsOk());
        const auto replaced = app.ExternalViewStats();
        Log("redraw", replaced);
        CHECK(replaced.activeCount > 0u && replaced.creates > before.creates);
        CHECK(replaced.lastGeneration > before.lastGeneration);
        CHECK(replaced.retiredPendingCount == 0u);
        CHECK(replaced.reclaims == replaced.invalidations);
    }
    dev.CompleteSubmissionsUpTo(dev.LastSubmittedToken().value);
    const auto preFont = app.ExternalViewStats();
    CHECK(preFont.activeCount > 0u);
    SimulateFontCompletion();
    CHECK(app.RenderFrame().IsOk());
    const auto postFont = app.ExternalViewStats();
    Log("change_font_generation", postFont);
    const bool invalidated = postFont.invalidations >= preFont.invalidations + preFont.activeCount &&
                             postFont.lastGeneration > preFont.lastGeneration && postFont.activeCount > 0u;
    dev.CompleteSubmissionsUpTo(dev.LastSubmittedToken().value);
    CHECK(app.RenderFrame().IsOk());
    const auto postStable = app.ExternalViewStats();
    Log("post_font_stable", postStable);
    CHECK(postStable.hits > postFont.hits && postStable.creates == postFont.creates);
    CHECK(postStable.retiredPendingCount == 0u && postStable.reclaims == postStable.invalidations);

    // Invalidate while the just-rendered frame's submission is still in-flight:
    // views must enter the deferred retirement queue until the GPU fence completes.
    CHECK(postStable.activeCount > 0u);
    app.InvalidateExternalTextureViews();
    const auto inFlightInv = app.ExternalViewStats();
    Log("in_flight_invalidate", inFlightInv);
    CHECK(inFlightInv.activeCount == 0u);
    CHECK(inFlightInv.invalidations >= postStable.invalidations + postStable.activeCount);
    CHECK(inFlightInv.retiredPendingCount > 0u);
    CHECK(inFlightInv.reclaims < inFlightInv.invalidations);

    // Repeated invalidation when no views are active must be an idempotent no-op.
    app.InvalidateExternalTextureViews();
    const auto repeatInv = app.ExternalViewStats();
    CHECK(repeatInv.activeCount == 0u);
    CHECK(repeatInv.invalidations == inFlightInv.invalidations);
    CHECK(repeatInv.retiredPendingCount == inFlightInv.retiredPendingCount);
    CHECK(repeatInv.reclaims == inFlightInv.reclaims);

    // Completing the in-flight fence and rendering must drain retired views and allocate fresh ones.
    dev.CompleteSubmissionsUpTo(dev.LastSubmittedToken().value);
    CHECK(app.RenderFrame().IsOk());
    const auto afterReclaim = app.ExternalViewStats();
    Log("after_in_flight_reclaim", afterReclaim);
    CHECK(afterReclaim.activeCount > 0u);
    CHECK(afterReclaim.creates > postStable.creates);
    CHECK(afterReclaim.lastGeneration > postStable.lastGeneration);
    CHECK(afterReclaim.retiredPendingCount == 0u);
    CHECK(afterReclaim.reclaims == afterReclaim.invalidations);

    // Second consecutive font completion bump must advance generation again cleanly.
    dev.CompleteSubmissionsUpTo(dev.LastSubmittedToken().value);
    SimulateFontCompletion();
    CHECK(app.RenderFrame().IsOk());
    const auto postFont2 = app.ExternalViewStats();
    Log("change_font_generation_2", postFont2);
    CHECK(postFont2.invalidations >= afterReclaim.invalidations + afterReclaim.activeCount);
    CHECK(postFont2.lastGeneration > afterReclaim.lastGeneration);
    CHECK(postFont2.activeCount > 0u);
    dev.CompleteSubmissionsUpTo(dev.LastSubmittedToken().value);
    CHECK(app.RenderFrame().IsOk());
    const auto postFont2Stable = app.ExternalViewStats();
    CHECK(postFont2Stable.retiredPendingCount == 0u &&
          postFont2Stable.reclaims == postFont2Stable.invalidations);

    // Device-lost + RebindDevice must cleanly retire old views and recover rendering with zero leaks.
    dev.CompleteSubmissionsUpTo(dev.LastSubmittedToken().value);
    app.OnDeviceLost();
    CHECK(app.IsDeviceLost());
    CHECK(app.RebindDevice(&dev).IsOk());
    CHECK(!app.IsDeviceLost());
    CHECK(app.RenderFrame().IsOk());
    const auto afterRebind = app.ExternalViewStats();
    Log("after_rebind", afterRebind);
    CHECK(afterRebind.activeCount > 0u);
    dev.CompleteSubmissionsUpTo(dev.LastSubmittedToken().value);
    CHECK(app.RenderFrame().IsOk());
    const auto afterRebindStable = app.ExternalViewStats();
    CHECK(afterRebindStable.retiredPendingCount == 0u &&
          afterRebindStable.reclaims == afterRebindStable.invalidations);

    dev.CompleteSubmissionsUpTo(dev.LastSubmittedToken().value);
    app.Shutdown();
    app.Shutdown(); // Idempotent repeated shutdown.
    const auto afterShutdown = app.ExternalViewStats();
    CHECK(afterShutdown.activeCount == 0u && afterShutdown.retiredPendingCount == 0u);
    CHECK(invalidated);
    return true;
}
} // namespace

int main() {
    nova::HeapAllocator heap;
    const bool ok = Exercise(heap);
    printf("heap blocks=%zu bytes=%zu invalid=%zu cross=%zu\n", static_cast<size_t>(heap.ActiveCount()),
           static_cast<size_t>(heap.ActiveBytes()), static_cast<size_t>(heap.InvalidDeallocationCount()),
           static_cast<size_t>(heap.CrossContextDeallocationCount()));
    if (!ok || heap.ActiveCount() != 0u || heap.ActiveBytes() != 0u || heap.InvalidDeallocationCount() != 0u ||
        heap.CrossContextDeallocationCount() != 0u) {
        return 1;
    }
    printf("PASS external_view_lifetime\n");
    return 0;
}

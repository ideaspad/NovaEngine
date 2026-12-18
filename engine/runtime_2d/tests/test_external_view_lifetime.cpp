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
    dev.CompleteSubmissionsUpTo(dev.LastSubmittedToken().value);
    app.Shutdown();
    CHECK(invalidated);
    return true;
}
} // namespace

int main() {
    nova::HeapAllocator heap;
    const bool ok = Exercise(heap);
    printf("heap blocks=%zu bytes=%zu invalid=%zu\n", static_cast<size_t>(heap.ActiveCount()),
           static_cast<size_t>(heap.ActiveBytes()), static_cast<size_t>(heap.InvalidDeallocationCount()));
    if (!ok || heap.ActiveCount() != 0u || heap.ActiveBytes() != 0u || heap.InvalidDeallocationCount() != 0u) {
        return 1;
    }
    printf("PASS external_view_lifetime\n");
    return 0;
}

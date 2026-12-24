#include "nova_ui_probe.h"

#include "rml_font_bridge.hpp"
#include "rml_render_bridge.hpp"

#include <RmlUi/Core.h>
#include <limits.h>
#include <math.h>
#include <new>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

namespace nova::ui_probe {
namespace {

constexpr int32_t kNotReady = -1;
constexpr int32_t kBadTick = -2;
constexpr int32_t kLimit = -3;
constexpr int32_t kUnknownField = -4;
constexpr int32_t kMaxTicks = NOVA_UI_MAX_TICKS;
constexpr int32_t kMaxClicksPerTick = NOVA_UI_MAX_CLICKS_PER_TICK;
constexpr size_t kMaxFileBytes = NOVA_UI_MAX_FILE_BYTES;
constexpr size_t kMaxElementIdBytes = NOVA_UI_MAX_ELEMENT_ID_BYTES;
constexpr int32_t kScorePerClick = 10;
constexpr int32_t kDeltaXPerClick = 16;

int32_t g_layoutCount = 0;

void SaturatingInc(int32_t& value) noexcept {
    if (value < INT32_MAX) {
        ++value;
    }
}

bool BoundedStrLen(const char* text, size_t maxBytes, size_t& outLen) noexcept {
    outLen = 0;
    if (!text) {
        return false;
    }
    for (size_t i = 0; i <= maxBytes; ++i) {
        if (text[i] == '\0') {
            outLen = i;
            return true;
        }
    }
    return false;
}

int32_t SafeRoundToInt32(float value) noexcept {
    if (!isfinite(value)) {
        return 0;
    }
    const double rounded = floor(static_cast<double>(value) + 0.5);
    if (rounded <= static_cast<double>(INT32_MIN)) {
        return INT32_MIN;
    }
    if (rounded >= static_cast<double>(INT32_MAX)) {
        return INT32_MAX;
    }
    return static_cast<int32_t>(rounded);
}

bool MatchesHudRcssPath(const char* path) noexcept {
    if (!path) {
        return false;
    }
    constexpr char kTarget[] = "hud.rcss";
    constexpr size_t kTargetLen = sizeof(kTarget) - 1u;
    size_t len = 0;
    if (!BoundedStrLen(path, 1024u, len) || len < kTargetLen) {
        return false;
    }
    const size_t suffixOffset = len - kTargetLen;
    if (memcmp(path + suffixOffset, kTarget, kTargetLen) != 0) {
        return false;
    }
    if (suffixOffset == 0u) {
        return true;
    }
    const char prev = path[suffixOffset - 1u];
    return prev == '/' || prev == '\\';
}

class NovaTrackedDocument final : public Rml::ElementDocument {
public:
    RMLUI_RTTI_DefineWithParent(NovaTrackedDocument, Rml::ElementDocument)

    explicit NovaTrackedDocument(const Rml::String& tag) : Rml::ElementDocument(tag) {}
    ~NovaTrackedDocument() override = default;

protected:
    void OnLayout() override {
        SaturatingInc(g_layoutCount);
        Rml::ElementDocument::OnLayout();
    }
};

class NovaSystemInterface final : public Rml::SystemInterface {
public:
    double GetElapsedTime() override {
        return m_elapsedSeconds;
    }

    bool LogMessage(Rml::Log::Type type, const Rml::String& /*message*/) override {
        if (type == Rml::Log::LT_ERROR || type == Rml::Log::LT_ASSERT) {
            SaturatingInc(m_errorCount);
        }
        return true;
    }

    void AdvanceSeconds(double dt) noexcept {
        if (!isfinite(dt) || dt < 0.0) {
            return;
        }
        m_elapsedSeconds += dt;
    }

    void Reset() noexcept {
        m_elapsedSeconds = 0.0;
        m_errorCount = 0;
    }

private:
    double m_elapsedSeconds = 0.0;
    int32_t m_errorCount = 0;
};

class NovaMemoryFileInterface final : public Rml::FileInterface {
public:
    bool SetRcssContent(const char* utf8, size_t len) noexcept {
        CloseAllHandles();
        m_rcssLen = 0;
        m_rcssBuf[0] = '\0';
        if (!utf8 || len >= kMaxFileBytes) {
            return false;
        }
        if (len > 0u) {
            memcpy(m_rcssBuf, utf8, len);
        }
        m_rcssBuf[len] = '\0';
        m_rcssLen = len;
        return true;
    }

    void CloseAllHandles() noexcept {
        for (int32_t i = 0; i < kMaxOpenHandles; ++i) {
            m_handles[i].open = false;
            m_handles[i].offset = 0;
        }
    }

    Rml::FileHandle Open(const Rml::String& path) override {
        if (m_rcssLen == 0u) {
            return 0;
        }
        if (!MatchesHudRcssPath(path.c_str())) {
            return 0;
        }
        for (int32_t i = 0; i < kMaxOpenHandles; ++i) {
            if (!m_handles[i].open) {
                m_handles[i].open = true;
                m_handles[i].offset = 0;
                return static_cast<Rml::FileHandle>(i + 1);
            }
        }
        return 0;
    }

    void Close(Rml::FileHandle file) override {
        if (file == 0 || file > static_cast<Rml::FileHandle>(kMaxOpenHandles)) {
            return;
        }
        m_handles[file - 1].open = false;
        m_handles[file - 1].offset = 0;
    }

    size_t Read(void* buffer, size_t size, Rml::FileHandle file) override {
        if (!buffer || size == 0u || file == 0 || file > static_cast<Rml::FileHandle>(kMaxOpenHandles)) {
            return 0;
        }
        OpenHandle& handle = m_handles[file - 1];
        if (!handle.open || handle.offset >= m_rcssLen) {
            return 0;
        }
        const size_t remaining = m_rcssLen - handle.offset;
        const size_t toRead = size < remaining ? size : remaining;
        memcpy(buffer, m_rcssBuf + handle.offset, toRead);
        handle.offset += toRead;
        return toRead;
    }

    bool Seek(Rml::FileHandle file, long offset, int origin) override {
        if (file == 0 || file > static_cast<Rml::FileHandle>(kMaxOpenHandles)) {
            return false;
        }
        OpenHandle& handle = m_handles[file - 1];
        if (!handle.open || handle.offset > m_rcssLen) {
            return false;
        }
        int64_t base = 0;
        if (origin == SEEK_SET) {
            base = 0;
        } else if (origin == SEEK_CUR) {
            base = static_cast<int64_t>(handle.offset);
        } else if (origin == SEEK_END) {
            base = static_cast<int64_t>(m_rcssLen);
        } else {
            return false;
        }
        const int64_t off = static_cast<int64_t>(offset);
        const int64_t maxLen = static_cast<int64_t>(m_rcssLen);
        if (off < -base || off > maxLen - base) {
            return false;
        }
        handle.offset = static_cast<size_t>(base + off);
        return true;
    }

    size_t Tell(Rml::FileHandle file) override {
        if (file == 0 || file > static_cast<Rml::FileHandle>(kMaxOpenHandles)) {
            return 0;
        }
        const OpenHandle& handle = m_handles[file - 1];
        return handle.open ? handle.offset : 0;
    }

    size_t Length(Rml::FileHandle file) override {
        if (file == 0 || file > static_cast<Rml::FileHandle>(kMaxOpenHandles)) {
            return 0;
        }
        return m_handles[file - 1].open ? m_rcssLen : 0;
    }

private:
    static constexpr int32_t kMaxOpenHandles = 8;
    struct OpenHandle {
        bool open = false;
        size_t offset = 0;
    };

    char m_rcssBuf[kMaxFileBytes] = {};
    size_t m_rcssLen = 0;
    OpenHandle m_handles[kMaxOpenHandles] = {};
};

struct HostState {
    int32_t tick = 0;
    int32_t score = 0;
    int32_t x = 360;
    int32_t y = 640;
    int32_t sequence = 0;
    int32_t events = 0;
};

struct ProbeRuntime {
    bool initialized = false;
    bool rmlInitialized = false;
    bool sessionReady = false;
    int32_t viewportWidth = 720;
    int32_t viewportHeight = 1280;

    NovaSystemInterface systemInterface;
    NovaMemoryFileInterface fileInterface;
    NovaRmlFontBridge fontBridge;
    NovaRmlRenderBridge renderBridge;
    Rml::ElementInstancerGeneric<NovaTrackedDocument> documentInstancer;

    Rml::Context* context = nullptr;
    Rml::ElementDocument* document = nullptr;
    Rml::DataModelHandle modelHandle;

    HostState host = {};
    int32_t totalScoreEvents = 0;
    int32_t lastClickRelayoutDelta = 0;
    char cachedRml[kMaxFileBytes] = {};
    size_t cachedRmlLen = 0;

    void OnAddScore(Rml::DataModelHandle handle, Rml::Event& /*event*/, const Rml::VariantList& /*args*/) {
        if (host.sequence == INT32_MAX ||
            host.score > INT32_MAX - kScorePerClick ||
            host.x > INT32_MAX - kDeltaXPerClick ||
            host.events == INT32_MAX) {
            return;
        }
        ++host.sequence;
        host.score += kScorePerClick;
        host.x += kDeltaXPerClick;
        ++host.events;
        SaturatingInc(totalScoreEvents);
        handle.DirtyVariable("score");
        handle.DirtyVariable("sprite_x");
    }
};

ProbeRuntime* g_runtime = nullptr;

void TeardownRuntime() noexcept {
    if (!g_runtime) {
        g_layoutCount = 0;
        return;
    }
    if (g_runtime->document) {
        g_runtime->document->Close();
        g_runtime->document = nullptr;
    }
    g_runtime->fontBridge.ReleaseFontResources();
    if (g_runtime->context) {
        g_runtime->context->UnloadAllDocuments();
        g_runtime->context->Update();
        Rml::RemoveContext("nova_m0_ui");
        g_runtime->context = nullptr;
    }
    if (g_runtime->rmlInitialized) {
        Rml::Shutdown();
        g_runtime->rmlInitialized = false;
    }
    g_runtime->fontBridge.Detach();
    g_runtime->renderBridge.Detach();
    Rml::SetFileInterface(nullptr);
    Rml::SetSystemInterface(nullptr);
    g_runtime->fileInterface.CloseAllHandles();
    g_runtime->fontBridge.Shutdown();
    g_runtime->renderBridge.Shutdown();
    g_runtime->initialized = false;
    g_runtime->sessionReady = false;
    delete g_runtime;
    g_runtime = nullptr;
    g_layoutCount = 0;
}

NovaUiRect ReadElementRect(Rml::Element* element) noexcept {
    NovaUiRect rect = {};
    if (!element) {
        return rect;
    }
    const Rml::Vector2f pos = element->GetAbsoluteOffset(Rml::BoxArea::Border);
    const Rml::Vector2f size = element->GetBox().GetSize(Rml::BoxArea::Border);
    rect.x = SafeRoundToInt32(pos.x);
    rect.y = SafeRoundToInt32(pos.y);
    rect.width = SafeRoundToInt32(size.x);
    rect.height = SafeRoundToInt32(size.y);
    return rect;
}

void UpdateAndRenderFrame() {
    if (!g_runtime || !g_runtime->context) {
        return;
    }
    g_runtime->context->Update();
    g_runtime->renderBridge.BeginFrame();
    g_runtime->context->Render();
}

void ResetHostSnapshotOnly() {
    if (!g_runtime) {
        return;
    }
    g_runtime->host = {};
    g_runtime->lastClickRelayoutDelta = 0;
    g_runtime->sessionReady = true;
    if (g_runtime->modelHandle) {
        g_runtime->modelHandle.DirtyVariable("score");
        g_runtime->modelHandle.DirtyVariable("sprite_x");
    }
    if (g_runtime->context) {
        // Move mouse off any element so hover/active state starts clean.
        g_runtime->context->ProcessMouseMove(0, 0, 0);
        UpdateAndRenderFrame();
    }
}

} // namespace
} // namespace nova::ui_probe

using namespace nova::ui_probe;

NOVA_UI_API int32_t nova_ui_init(int32_t width, int32_t height) noexcept {
    if (width < NOVA_UI_MIN_VIEWPORT_DIM || width > NOVA_UI_MAX_VIEWPORT_DIM ||
        height < NOVA_UI_MIN_VIEWPORT_DIM || height > NOVA_UI_MAX_VIEWPORT_DIM) {
        return -1;
    }
    if (g_runtime) {
        TeardownRuntime();
    }

    g_runtime = new (std::nothrow) ProbeRuntime();
    if (!g_runtime) {
        return -5;
    }
    g_runtime->viewportWidth = width;
    g_runtime->viewportHeight = height;
    g_layoutCount = 0;

    if (!g_runtime->fontBridge.Initialize() || !g_runtime->renderBridge.Initialize()) {
        TeardownRuntime();
        return -5;
    }

    Rml::SetSystemInterface(&g_runtime->systemInterface);
    Rml::SetFileInterface(&g_runtime->fileInterface);
    if (!g_runtime->fontBridge.Attach() || !g_runtime->renderBridge.Attach()) {
        TeardownRuntime();
        return -2;
    }

    if (!Rml::Initialise()) {
        TeardownRuntime();
        return -2;
    }
    g_runtime->rmlInitialized = true;

    // Track exact document-level layout passes without patching upstream RmlUi.
    Rml::Factory::RegisterElementInstancer("body", &g_runtime->documentInstancer);
    if (!Rml::LoadFontFace("NovaCJK", true)) {
        TeardownRuntime();
        return -2;
    }

    g_runtime->context = Rml::CreateContext("nova_m0_ui", Rml::Vector2i(width, height));
    if (!g_runtime->context) {
        TeardownRuntime();
        return -3;
    }

    Rml::DataModelConstructor constructor = g_runtime->context->CreateDataModel("nova_hud");
    if (!constructor) {
        TeardownRuntime();
        return -4;
    }

    constructor.Bind("score", &g_runtime->host.score);
    constructor.Bind("sprite_x", &g_runtime->host.x);
    constructor.BindEventCallback("add_score", &ProbeRuntime::OnAddScore, g_runtime);
    g_runtime->modelHandle = constructor.GetModelHandle();

    g_runtime->initialized = true;
    g_runtime->sessionReady = false;
    return 0;
}

NOVA_UI_API int32_t nova_ui_shutdown(void) noexcept {
    TeardownRuntime();
    return 0;
}

NOVA_UI_API int32_t nova_ui_load_document(const char* rmlUtf8, const char* rcssUtf8) noexcept {
    if (!g_runtime || !g_runtime->initialized || !g_runtime->context || !rmlUtf8 || !rcssUtf8) {
        return -1;
    }

    size_t rmlLen = 0;
    size_t rcssLen = 0;
    if (!BoundedStrLen(rmlUtf8, kMaxFileBytes - 1u, rmlLen) || rmlLen == 0u) {
        return -2;
    }
    if (!BoundedStrLen(rcssUtf8, kMaxFileBytes - 1u, rcssLen)) {
        return -2;
    }

    if (g_runtime->document) {
        g_runtime->document->Close();
        g_runtime->document = nullptr;
        g_runtime->context->Update();
    }
    g_runtime->sessionReady = false;

    memcpy(g_runtime->cachedRml, rmlUtf8, rmlLen + 1u);
    g_runtime->cachedRmlLen = rmlLen;

    if (!g_runtime->fileInterface.SetRcssContent(rcssUtf8, rcssLen)) {
        return -2;
    }
    Rml::Factory::ClearStyleSheetCache();

    g_runtime->document = g_runtime->context->LoadDocumentFromMemory(Rml::String(rmlUtf8, rmlLen), "hud.rml");
    if (!g_runtime->document) {
        return -3;
    }
    g_runtime->document->Show();
    UpdateAndRenderFrame();
    return 0;
}

NOVA_UI_API int32_t nova_ui_measure_text(
    const char* utf8,
    int32_t sizePx,
    NovaUiTextMetrics* outMetrics) noexcept {
    if (outMetrics) {
        *outMetrics = {};
    }
    if (!g_runtime || !g_runtime->initialized || !utf8 || !outMetrics) {
        return -1;
    }
    return g_runtime->fontBridge.MeasureTextDetailed(utf8, sizePx, *outMetrics) ? 0 : -2;
}

NOVA_UI_API int32_t nova_ui_set_glyph_blocked(uint32_t codepoint, int32_t blocked) noexcept {
    if (!g_runtime || !g_runtime->initialized) {
        return -1;
    }
    if (codepoint > NOVA_UI_MAX_UNICODE_CODEPOINT) {
        return -2;
    }
    return g_runtime->fontBridge.SetGlyphBlocked(codepoint, blocked != 0) ? 0 : -3;
}

NOVA_UI_API int32_t nova_ui_get_font_stats(NovaUiFontStats* outStats) noexcept {
    if (outStats) {
        *outStats = {};
    }
    if (!g_runtime || !g_runtime->initialized || !outStats) {
        return -1;
    }
    g_runtime->fontBridge.GetStats(*outStats);
    return 0;
}

NOVA_UI_API int32_t nova_ui_get_render_stats(NovaUiRenderStats* outStats) noexcept {
    if (outStats) {
        *outStats = {};
    }
    if (!g_runtime || !g_runtime->initialized || !outStats) {
        return -1;
    }
    g_runtime->renderBridge.GetStats(*outStats);
    return 0;
}

NOVA_UI_API int32_t nova_ui_get_element_box(const char* elementId, NovaUiRect* outRect) noexcept {
    if (outRect) {
        *outRect = {};
    }
    if (!g_runtime || !g_runtime->initialized || !g_runtime->document || !elementId || !outRect) {
        return -1;
    }
    size_t idLen = 0;
    if (!BoundedStrLen(elementId, kMaxElementIdBytes, idLen) || idLen == 0u) {
        return -2;
    }
    Rml::Element* element = g_runtime->document->GetElementById(Rml::String(elementId, idLen));
    if (!element) {
        return -2;
    }
    *outRect = ReadElementRect(element);
    return 0;
}

NOVA_UI_API int32_t nova_ui_test_stale_texture(NovaUiStaleTextureResult* outResult) noexcept {
    if (outResult) {
        *outResult = {};
    }
    if (!g_runtime || !g_runtime->initialized || !outResult) {
        return -1;
    }
    return g_runtime->renderBridge.RunStaleTextureSelfTest(*outResult) ? 0 : -2;
}

NOVA_UI_API int32_t nova_ui_test_missing_glyph_recovery(NovaUiGlyphRecoveryResult* outResult) noexcept {
    if (outResult) {
        *outResult = {};
    }
    if (!g_runtime || !g_runtime->initialized || !g_runtime->document || !outResult) {
        return -1;
    }
    // U+5206 ('分') appears directly in the live HUD ("得分 0" and button "加分").
    constexpr uint32_t kTestCodepoint = 0x5206u;
    constexpr int32_t kHudFontSizePx = 20;
    outResult->codepoint = kTestCodepoint;

    // Phase 1: block '分', re-render live document so placeholder fallback is actively used by RmlUi.
    if (!g_runtime->fontBridge.SetGlyphBlocked(kTestCodepoint, true)) {
        return -2;
    }
    UpdateAndRenderFrame();

    NovaUiTextMetrics metricsBefore = {};
    const bool measuredBefore =
        g_runtime->fontBridge.MeasureTextDetailed("\xE5\xBE\x97\xE5\x88\x86 0", kHudFontSizePx, metricsBefore);

    NovaUiFontStats statsBefore = {};
    g_runtime->fontBridge.GetStats(statsBefore);
    outResult->missingBefore = statsBefore.missingGlyphHits;
    outResult->placeholderBefore = statsBefore.placeholderRenders;
    outResult->versionBefore = g_runtime->fontBridge.GetFaceVersionForSize(kHudFontSizePx);
    outResult->widthBeforePx = metricsBefore.widthPx;

    const int32_t genCallsBefore = g_runtime->fontBridge.GetGenerateStringCalls();

    // Phase 2: unblock '分' -> refills atlas with real CJK glyph and bumps GetVersion().
    // RmlUi ElementText::OnRender() must detect the version bump and regenerate geometry!
    const bool unblocked = g_runtime->fontBridge.SetGlyphBlocked(kTestCodepoint, false);
    UpdateAndRenderFrame();

    NovaUiTextMetrics metricsAfter = {};
    const bool measuredAfter =
        g_runtime->fontBridge.MeasureTextDetailed("\xE5\xBE\x97\xE5\x88\x86 0", kHudFontSizePx, metricsAfter);

    NovaUiFontStats statsAfter = {};
    g_runtime->fontBridge.GetStats(statsAfter);
    outResult->versionAfter = g_runtime->fontBridge.GetFaceVersionForSize(kHudFontSizePx);
    outResult->refilledAfter = statsAfter.refilledGlyphs;
    outResult->widthAfterPx = metricsAfter.widthPx;
    outResult->geometryRegenerated =
        (g_runtime->fontBridge.GetGenerateStringCalls() > genCallsBefore) ? 1 : 0;

    return (measuredBefore && unblocked && measuredAfter) ? 0 : -2;
}

NOVA_UI_API int32_t nova_ui_click(
    int32_t x,
    int32_t y,
    int32_t* outRelayoutDelta,
    int32_t* outScoreEventDelta) noexcept {
    if (outRelayoutDelta) {
        *outRelayoutDelta = 0;
    }
    if (outScoreEventDelta) {
        *outScoreEventDelta = 0;
    }
    if (!g_runtime || !g_runtime->initialized || !g_runtime->context || !g_runtime->document) {
        return -1;
    }

    const int32_t layoutsBefore = g_layoutCount;
    const int32_t eventsBefore = g_runtime->totalScoreEvents;

    g_runtime->systemInterface.AdvanceSeconds(1.0 / 60.0);
    g_runtime->context->ProcessMouseMove(x, y, 0);
    g_runtime->context->ProcessMouseButtonDown(0, 0);
    g_runtime->context->ProcessMouseButtonUp(0, 0);
    UpdateAndRenderFrame();

    const int32_t layoutDelta = g_layoutCount - layoutsBefore;
    const int32_t eventDelta = g_runtime->totalScoreEvents - eventsBefore;
    g_runtime->lastClickRelayoutDelta = layoutDelta;

    if (outRelayoutDelta) {
        *outRelayoutDelta = layoutDelta;
    }
    if (outScoreEventDelta) {
        *outScoreEventDelta = eventDelta;
    }
    return 0;
}

NOVA_UI_API int32_t nova_ui_read_state(NovaUiState* outState) noexcept {
    if (outState) {
        *outState = {};
    }
    if (!g_runtime || !g_runtime->initialized || !outState) {
        return -1;
    }
    NovaUiRenderStats renderStats = {};
    g_runtime->renderBridge.GetStats(renderStats);

    outState->tick = g_runtime->host.tick;
    outState->score = g_runtime->host.score;
    outState->x = g_runtime->host.x;
    outState->y = g_runtime->host.y;
    outState->sequence = g_runtime->host.sequence;
    outState->events = g_runtime->host.events;
    outState->layoutCount = g_layoutCount;
    outState->lastClickRelayoutDelta = g_runtime->lastClickRelayoutDelta;
    outState->drawCommandsLastFrame = renderStats.drawCommandsLastFrame;

    if (g_runtime->document) {
        outState->buttonBox = ReadElementRect(g_runtime->document->GetElementById("btn_add_score"));
        outState->scoreBox = ReadElementRect(g_runtime->document->GetElementById("score_label"));
        outState->clipBox = ReadElementRect(g_runtime->document->GetElementById("clip_box"));
    }
    return 0;
}

NOVA_UI_API int32_t nova_ui_read_hud_text(char* buffer, int32_t capacity) noexcept {
    if (!g_runtime || !g_runtime->initialized || !g_runtime->document || !buffer || capacity <= 0) {
        return -1;
    }
    Rml::Element* scoreLabel = g_runtime->document->GetElementById("score_label");
    if (!scoreLabel) {
        return -2;
    }
    const Rml::String text = scoreLabel->GetInnerRML();
    const size_t cap = static_cast<size_t>(capacity);
    const size_t len = text.size();
    if (len >= cap || len > static_cast<size_t>(INT32_MAX)) {
        return -3;
    }
    if (len > 0u) {
        memcpy(buffer, text.c_str(), len);
    }
    buffer[len] = '\0';
    return static_cast<int32_t>(len);
}

// Common TASK-001-00 v1 replay exports driven through real RmlUi button clicks.
NOVA_UI_API int32_t nova_reset(void) noexcept {
    if (!g_runtime || !g_runtime->initialized || !g_runtime->document) {
        return kNotReady;
    }
    ResetHostSnapshotOnly();
    return 0;
}

NOVA_UI_API int32_t nova_step(int32_t tick, int32_t clicks) noexcept {
    if (!g_runtime || !g_runtime->initialized || !g_runtime->sessionReady ||
        !g_runtime->context || !g_runtime->document) {
        return kNotReady;
    }
    if (g_runtime->host.tick < 0 || g_runtime->host.tick > kMaxTicks) {
        return kNotReady;
    }
    const int64_t expectedTick = static_cast<int64_t>(g_runtime->host.tick) + 1;
    if (static_cast<int64_t>(tick) != expectedTick) {
        return kBadTick;
    }
    if (tick > kMaxTicks || clicks < 0 || clicks > kMaxClicksPerTick) {
        return kLimit;
    }

    Rml::Element* button = nullptr;
    int32_t clickX = 0;
    int32_t clickY = 0;
    if (clicks > 0) {
        button = g_runtime->document->GetElementById("btn_add_score");
        if (!button) {
            return kNotReady;
        }
        const NovaUiRect btnRect = ReadElementRect(button);
        if (btnRect.width <= 0 || btnRect.height <= 0) {
            return kNotReady;
        }
        const int64_t cx = static_cast<int64_t>(btnRect.x) + static_cast<int64_t>(btnRect.width / 2);
        const int64_t cy = static_cast<int64_t>(btnRect.y) + static_cast<int64_t>(btnRect.height / 2);
        if (cx < INT32_MIN || cx > INT32_MAX || cy < INT32_MIN || cy > INT32_MAX) {
            return kLimit;
        }
        clickX = static_cast<int32_t>(cx);
        clickY = static_cast<int32_t>(cy);
    }

    g_runtime->host.tick = tick;
    g_runtime->host.events = 0;

    for (int32_t i = 0; i < clicks; ++i) {
        int32_t relayoutDelta = 0;
        int32_t scoreDelta = 0;
        if (nova_ui_click(clickX, clickY, &relayoutDelta, &scoreDelta) != 0) {
            return kNotReady;
        }
    }
    return 0;
}

NOVA_UI_API int32_t nova_read(int32_t field) noexcept {
    if (!g_runtime || !g_runtime->initialized || !g_runtime->sessionReady) {
        return kNotReady;
    }
    switch (field) {
        case 0:
            return g_runtime->host.tick;
        case 1:
            return g_runtime->host.score;
        case 2:
            return g_runtime->host.x;
        case 3:
            return g_runtime->host.y;
        case 4:
            return g_runtime->host.sequence;
        case 5:
            return g_runtime->host.events;
        default:
            return kUnknownField;
    }
}

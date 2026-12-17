#include "nova_ui_probe.h"

#include "rml_font_bridge.hpp"
#include "rml_render_bridge.hpp"

#include <RmlUi/Core.h>
#include <math.h>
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
constexpr int32_t kMaxTicks = 3600;
constexpr int32_t kMaxClicksPerTick = 32;
constexpr size_t kMaxFileBytes = 16384;

int32_t g_layoutCount = 0;

class NovaTrackedDocument final : public Rml::ElementDocument {
public:
    RMLUI_RTTI_DefineWithParent(NovaTrackedDocument, Rml::ElementDocument)

    explicit NovaTrackedDocument(const Rml::String& tag) : Rml::ElementDocument(tag) {}
    ~NovaTrackedDocument() override = default;

protected:
    void OnLayout() override {
        ++g_layoutCount;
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
            ++m_errorCount;
        }
        return true;
    }

    void AdvanceSeconds(double dt) noexcept {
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
    void SetRcssContent(const char* utf8) noexcept {
        m_rcssLen = 0;
        if (!utf8) {
            m_rcssBuf[0] = '\0';
            return;
        }
        const size_t len = strlen(utf8);
        const size_t copyLen = len < (kMaxFileBytes - 1) ? len : (kMaxFileBytes - 1);
        memcpy(m_rcssBuf, utf8, copyLen);
        m_rcssBuf[copyLen] = '\0';
        m_rcssLen = copyLen;
    }

    Rml::FileHandle Open(const Rml::String& path) override {
        if (m_rcssLen == 0) {
            return 0;
        }
        // Match hud.rcss (with or without leading path prefix).
        const char* raw = path.c_str();
        if (!raw || strstr(raw, "hud.rcss") == nullptr) {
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
        if (!buffer || file == 0 || file > static_cast<Rml::FileHandle>(kMaxOpenHandles)) {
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
        if (!handle.open) {
            return false;
        }
        long base = 0;
        if (origin == SEEK_SET) {
            base = 0;
        } else if (origin == SEEK_CUR) {
            base = static_cast<long>(handle.offset);
        } else if (origin == SEEK_END) {
            base = static_cast<long>(m_rcssLen);
        } else {
            return false;
        }
        const long next = base + offset;
        if (next < 0 || static_cast<size_t>(next) > m_rcssLen) {
            return false;
        }
        handle.offset = static_cast<size_t>(next);
        return true;
    }

    size_t Tell(Rml::FileHandle file) override {
        if (file == 0 || file > static_cast<Rml::FileHandle>(kMaxOpenHandles)) {
            return 0;
        }
        return m_handles[file - 1].offset;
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
    bool sessionReady = false;
    int32_t viewportWidth = 720;
    int32_t viewportHeight = 1280;

    NovaSystemInterface systemInterface;
    NovaMemoryFileInterface fileInterface;
    NovaRmlFontEngine fontEngine;
    NovaRmlRenderInterface renderInterface;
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
        ++host.sequence;
        host.score += 10;
        host.x += 16;
        ++host.events;
        ++totalScoreEvents;
        handle.DirtyVariable("score");
        handle.DirtyVariable("sprite_x");
    }
};

ProbeRuntime* g_runtime = nullptr;

NovaUiRect ReadElementRect(Rml::Element* element) noexcept {
    NovaUiRect rect = {};
    if (!element) {
        return rect;
    }
    const Rml::Vector2f pos = element->GetAbsoluteOffset(Rml::BoxArea::Border);
    const Rml::Vector2f size = element->GetBox().GetSize(Rml::BoxArea::Border);
    rect.x = static_cast<int32_t>(floorf(pos.x + 0.5f));
    rect.y = static_cast<int32_t>(floorf(pos.y + 0.5f));
    rect.width = static_cast<int32_t>(floorf(size.x + 0.5f));
    rect.height = static_cast<int32_t>(floorf(size.y + 0.5f));
    return rect;
}

void UpdateAndRenderFrame() {
    if (!g_runtime || !g_runtime->context) {
        return;
    }
    g_runtime->context->Update();
    g_runtime->renderInterface.BeginFrame();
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
    if (width <= 0 || height <= 0) {
        return -1;
    }
    if (g_runtime && g_runtime->initialized) {
        nova_ui_shutdown();
    }

    g_runtime = new ProbeRuntime();
    g_runtime->viewportWidth = width;
    g_runtime->viewportHeight = height;
    g_layoutCount = 0;

    Rml::SetSystemInterface(&g_runtime->systemInterface);
    Rml::SetFileInterface(&g_runtime->fileInterface);
    Rml::SetFontEngineInterface(&g_runtime->fontEngine);
    Rml::SetRenderInterface(&g_runtime->renderInterface);

    if (!Rml::Initialise()) {
        delete g_runtime;
        g_runtime = nullptr;
        return -2;
    }

    // Track exact document-level layout passes without patching upstream RmlUi.
    Rml::Factory::RegisterElementInstancer("body", &g_runtime->documentInstancer);
    Rml::LoadFontFace("NovaCJK", true);

    g_runtime->context = Rml::CreateContext("nova_m0_ui", Rml::Vector2i(width, height));
    if (!g_runtime->context) {
        Rml::Shutdown();
        delete g_runtime;
        g_runtime = nullptr;
        return -3;
    }

    Rml::DataModelConstructor constructor = g_runtime->context->CreateDataModel("nova_hud");
    if (!constructor) {
        Rml::RemoveContext("nova_m0_ui");
        Rml::Shutdown();
        delete g_runtime;
        g_runtime = nullptr;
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

NOVA_UI_API int32_t nova_ui_shutdown() noexcept {
    if (!g_runtime) {
        return 0;
    }
    if (g_runtime->initialized) {
        if (g_runtime->document) {
            g_runtime->document->Close();
            g_runtime->document = nullptr;
        }
        g_runtime->fontEngine.ReleaseFontResources();
        if (g_runtime->context) {
            g_runtime->context->UnloadAllDocuments();
            g_runtime->context->Update();
            Rml::RemoveContext("nova_m0_ui");
            g_runtime->context = nullptr;
        }
        Rml::Shutdown();
        Rml::SetFontEngineInterface(nullptr);
        Rml::SetRenderInterface(nullptr);
        Rml::SetFileInterface(nullptr);
        Rml::SetSystemInterface(nullptr);
        g_runtime->initialized = false;
    }
    delete g_runtime;
    g_runtime = nullptr;
    return 0;
}

NOVA_UI_API int32_t nova_ui_load_document(const char* rmlUtf8, const char* rcssUtf8) noexcept {
    if (!g_runtime || !g_runtime->initialized || !rmlUtf8 || !rcssUtf8) {
        return -1;
    }
    if (g_runtime->document) {
        g_runtime->document->Close();
        g_runtime->document = nullptr;
        g_runtime->context->Update();
    }

    const size_t rmlLen = strlen(rmlUtf8);
    if (rmlLen == 0 || rmlLen >= kMaxFileBytes) {
        return -2;
    }
    memcpy(g_runtime->cachedRml, rmlUtf8, rmlLen + 1);
    g_runtime->cachedRmlLen = rmlLen;

    g_runtime->fileInterface.SetRcssContent(rcssUtf8);
    Rml::Factory::ClearStyleSheetCache();

    g_runtime->document = g_runtime->context->LoadDocumentFromMemory(Rml::String(rmlUtf8), "hud.rml");
    if (!g_runtime->document) {
        return -3;
    }
    g_runtime->document->Show();
    UpdateAndRenderFrame();
    return 0;
}

NOVA_UI_API int32_t nova_ui_measure_text(const char* utf8, int32_t sizePx, NovaUiTextMetrics* outMetrics) noexcept {
    if (!g_runtime || !g_runtime->initialized || !utf8 || !outMetrics) {
        return -1;
    }
    return g_runtime->fontEngine.MeasureTextDetailed(utf8, sizePx, *outMetrics) ? 0 : -2;
}

NOVA_UI_API int32_t nova_ui_set_glyph_blocked(uint32_t codepoint, int32_t blocked) noexcept {
    if (!g_runtime || !g_runtime->initialized) {
        return -1;
    }
    g_runtime->fontEngine.SetGlyphBlocked(codepoint, blocked != 0);
    return 0;
}

NOVA_UI_API int32_t nova_ui_get_font_stats(NovaUiFontStats* outStats) noexcept {
    if (!g_runtime || !g_runtime->initialized || !outStats) {
        return -1;
    }
    g_runtime->fontEngine.GetStats(*outStats);
    return 0;
}

NOVA_UI_API int32_t nova_ui_get_render_stats(NovaUiRenderStats* outStats) noexcept {
    if (!g_runtime || !g_runtime->initialized || !outStats) {
        return -1;
    }
    g_runtime->renderInterface.GetStats(*outStats);
    return 0;
}

NOVA_UI_API int32_t nova_ui_get_element_box(const char* elementId, NovaUiRect* outRect) noexcept {
    if (!g_runtime || !g_runtime->initialized || !g_runtime->document || !elementId || !outRect) {
        return -1;
    }
    Rml::Element* element = g_runtime->document->GetElementById(Rml::String(elementId));
    if (!element) {
        return -2;
    }
    *outRect = ReadElementRect(element);
    return 0;
}

NOVA_UI_API int32_t nova_ui_test_stale_texture(NovaUiStaleTextureResult* outResult) noexcept {
    if (!g_runtime || !g_runtime->initialized || !outResult) {
        return -1;
    }
    return g_runtime->renderInterface.RunStaleTextureSelfTest(*outResult) ? 0 : -2;
}

NOVA_UI_API int32_t nova_ui_test_missing_glyph_recovery(NovaUiGlyphRecoveryResult* outResult) noexcept {
    if (!g_runtime || !g_runtime->initialized || !g_runtime->document || !outResult) {
        return -1;
    }
    *outResult = {};
    // U+5206 ('分') appears directly in the live HUD ("得分 0" and button "加分").
    constexpr uint32_t kTestCodepoint = 0x5206u;
    outResult->codepoint = kTestCodepoint;

    const Rml::FontFaceHandle faceHandle = g_runtime->fontEngine.GetFontFaceHandle(
        "NovaCJK", Rml::Style::FontStyle::Normal, Rml::Style::FontWeight::Normal, 20);

    // Phase 1: block '分', re-render live document so placeholder fallback is actively used by RmlUi.
    g_runtime->fontEngine.SetGlyphBlocked(kTestCodepoint, true);
    UpdateAndRenderFrame();

    NovaUiTextMetrics metricsBefore = {};
    g_runtime->fontEngine.MeasureTextDetailed("\xE5\xBE\x97\xE5\x88\x86 0", 20, metricsBefore);

    NovaUiFontStats statsBefore = {};
    g_runtime->fontEngine.GetStats(statsBefore);
    outResult->missingBefore = statsBefore.missingGlyphHits;
    outResult->placeholderBefore = statsBefore.placeholderRenders;
    outResult->versionBefore = g_runtime->fontEngine.GetVersion(faceHandle);
    outResult->widthBeforePx = metricsBefore.widthPx;

    const int32_t genCallsBefore = g_runtime->fontEngine.GetGenerateStringCalls();

    // Phase 2: unblock '分' -> refills atlas with real CJK glyph and bumps GetVersion().
    // RmlUi ElementText::OnRender() must detect the version bump and regenerate geometry!
    g_runtime->fontEngine.SetGlyphBlocked(kTestCodepoint, false);
    UpdateAndRenderFrame();

    NovaUiTextMetrics metricsAfter = {};
    g_runtime->fontEngine.MeasureTextDetailed("\xE5\xBE\x97\xE5\x88\x86 0", 20, metricsAfter);

    NovaUiFontStats statsAfter = {};
    g_runtime->fontEngine.GetStats(statsAfter);
    outResult->versionAfter = g_runtime->fontEngine.GetVersion(faceHandle);
    outResult->refilledAfter = statsAfter.refilledGlyphs;
    outResult->widthAfterPx = metricsAfter.widthPx;
    outResult->geometryRegenerated =
        (g_runtime->fontEngine.GetGenerateStringCalls() > genCallsBefore) ? 1 : 0;

    return 0;
}

NOVA_UI_API int32_t nova_ui_click(
    int32_t x,
    int32_t y,
    int32_t* outRelayoutDelta,
    int32_t* outScoreEventDelta) noexcept {
    if (!g_runtime || !g_runtime->initialized || !g_runtime->document) {
        return -1;
    }

    const int32_t layoutsBefore = g_runtime->context ? g_layoutCount : 0;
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
    if (!g_runtime || !g_runtime->initialized || !outState) {
        return -1;
    }
    NovaUiRenderStats renderStats = {};
    g_runtime->renderInterface.GetStats(renderStats);

    *outState = {};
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
    const size_t len = text.size();
    if (static_cast<int32_t>(len + 1) > capacity) {
        return -3;
    }
    memcpy(buffer, text.c_str(), len + 1);
    return static_cast<int32_t>(len);
}

// Common TASK-001-00 v1 replay exports driven through real RmlUi button clicks.
NOVA_UI_API int32_t nova_reset() noexcept {
    if (!g_runtime || !g_runtime->initialized || !g_runtime->document) {
        return kNotReady;
    }
    ResetHostSnapshotOnly();
    return 0;
}

NOVA_UI_API int32_t nova_step(int32_t tick, int32_t clicks) noexcept {
    if (!g_runtime || !g_runtime->initialized || !g_runtime->sessionReady || !g_runtime->document) {
        return kNotReady;
    }
    if (tick != g_runtime->host.tick + 1) {
        return kBadTick;
    }
    if (tick > kMaxTicks || clicks < 0 || clicks > kMaxClicksPerTick) {
        return kLimit;
    }

    g_runtime->host.tick = tick;
    g_runtime->host.events = 0;

    if (clicks > 0) {
        Rml::Element* button = g_runtime->document->GetElementById("btn_add_score");
        if (!button) {
            return kNotReady;
        }
        const NovaUiRect btnRect = ReadElementRect(button);
        const int32_t clickX = btnRect.x + btnRect.width / 2;
        const int32_t clickY = btnRect.y + btnRect.height / 2;
        for (int32_t i = 0; i < clicks; ++i) {
            int32_t relayoutDelta = 0;
            int32_t scoreDelta = 0;
            nova_ui_click(clickX, clickY, &relayoutDelta, &scoreDelta);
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

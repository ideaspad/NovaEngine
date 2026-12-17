#pragma once

#include <stdint.h>

#if defined(__EMSCRIPTEN__)
#define NOVA_UI_API extern "C" __attribute__((used, visibility("default")))
#elif defined(_WIN32)
#define NOVA_UI_API extern "C" __declspec(dllexport)
#else
#define NOVA_UI_API extern "C" __attribute__((visibility("default")))
#endif

// Public standalone C ABI for NovaEngine M0 UI probe (TASK-001-02 / RML-01..05).
// Must compile cleanly without RmlUi include paths and without any STL headers.

struct NovaUiRect {
    int32_t x;
    int32_t y;
    int32_t width;
    int32_t height;
};

struct NovaUiTextMetrics {
    int32_t widthPx;
    int32_t lineHeightPx;
    int32_t ascentPx;
    int32_t descentPx;
    int32_t codepointCount;
    int32_t cjkCount;
    int32_t asciiCount;
    int32_t missingCount;
    int32_t utf8Errors;
    int32_t pixelAligned;
};

struct NovaUiFontStats {
    int32_t atlasWidth;
    int32_t atlasHeight;
    int32_t atlasPaddingPx;
    int32_t atlasPages;
    int32_t glyphsRasterized;
    int32_t missingGlyphHits;
    int32_t placeholderRenders;
    int32_t refilledGlyphs;
    int32_t fontVersion;
    int32_t versionBumps;
    int32_t utf8DecodeErrors;
};

struct NovaUiRenderStats {
    int32_t compiledGeometries;
    int32_t activeGeometries;
    int32_t releasedGeometries;
    int32_t invalidIndexRejections;
    int32_t drawCommandsLastFrame;
    int32_t verticesLastFrame;
    int32_t indicesLastFrame;
    int32_t scissorEnableCalls;
    int32_t scissorDisableCalls;
    int32_t scissorSetCalls;
    NovaUiRect lastScissorRect;
    int32_t texturesGenerated;
    int32_t activeTextures;
    int32_t texturesReleased;
    int32_t staleTextureRejections;
    int32_t staleGeometryRejections;
    int32_t transformSetCalls;
};

struct NovaUiStaleTextureResult {
    uint32_t oldHandle;
    uint32_t newHandle;
    int32_t reusedSameSlot;
    int32_t staleRejected;
    int32_t newAccepted;
    int32_t newTextureDrawHits;
    int32_t staleRejectionCountAfter;
};

struct NovaUiGlyphRecoveryResult {
    uint32_t codepoint;
    int32_t missingBefore;
    int32_t placeholderBefore;
    int32_t versionBefore;
    int32_t versionAfter;
    int32_t refilledAfter;
    int32_t widthBeforePx;
    int32_t widthAfterPx;
    int32_t geometryRegenerated;
};

struct NovaUiState {
    int32_t tick;
    int32_t score;
    int32_t x;
    int32_t y;
    int32_t sequence;
    int32_t events;
    int32_t layoutCount;
    int32_t lastClickRelayoutDelta;
    int32_t drawCommandsLastFrame;
    NovaUiRect buttonBox;
    NovaUiRect scoreBox;
    NovaUiRect clipBox;
};

// Common TASK-001-00 v1 replay contract (driven through real RmlUi button clicks).
NOVA_UI_API int32_t nova_reset() noexcept;
NOVA_UI_API int32_t nova_step(int32_t tick, int32_t clicks) noexcept;
NOVA_UI_API int32_t nova_read(int32_t field) noexcept;

// UI Probe lifecycle & inspection API (RML-01..05).
NOVA_UI_API int32_t nova_ui_init(int32_t width, int32_t height) noexcept;
NOVA_UI_API int32_t nova_ui_shutdown() noexcept;
NOVA_UI_API int32_t nova_ui_load_document(const char* rmlUtf8, const char* rcssUtf8) noexcept;
NOVA_UI_API int32_t nova_ui_measure_text(const char* utf8, int32_t sizePx, NovaUiTextMetrics* outMetrics) noexcept;
NOVA_UI_API int32_t nova_ui_set_glyph_blocked(uint32_t codepoint, int32_t blocked) noexcept;
NOVA_UI_API int32_t nova_ui_get_font_stats(NovaUiFontStats* outStats) noexcept;
NOVA_UI_API int32_t nova_ui_get_render_stats(NovaUiRenderStats* outStats) noexcept;
NOVA_UI_API int32_t nova_ui_get_element_box(const char* elementId, NovaUiRect* outRect) noexcept;
NOVA_UI_API int32_t nova_ui_test_stale_texture(NovaUiStaleTextureResult* outResult) noexcept;
NOVA_UI_API int32_t nova_ui_test_missing_glyph_recovery(NovaUiGlyphRecoveryResult* outResult) noexcept;
NOVA_UI_API int32_t nova_ui_click(int32_t x, int32_t y, int32_t* outRelayoutDelta, int32_t* outScoreEventDelta) noexcept;
NOVA_UI_API int32_t nova_ui_read_state(NovaUiState* outState) noexcept;
NOVA_UI_API int32_t nova_ui_read_hud_text(char* buffer, int32_t capacity) noexcept;

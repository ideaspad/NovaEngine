#pragma once

#ifndef NOVA_UI_PROBE_H
#define NOVA_UI_PROBE_H

#include <stddef.h>
#include <stdint.h>

#if defined(__cplusplus)
#define NOVA_UI_EXTERN_C extern "C"
#define NOVA_UI_NOEXCEPT noexcept
#else
#define NOVA_UI_EXTERN_C extern
#define NOVA_UI_NOEXCEPT
#endif

#if defined(__EMSCRIPTEN__)
#define NOVA_UI_API NOVA_UI_EXTERN_C __attribute__((used, visibility("default")))
#elif defined(_WIN32)
#define NOVA_UI_API NOVA_UI_EXTERN_C __declspec(dllexport)
#else
#define NOVA_UI_API NOVA_UI_EXTERN_C __attribute__((visibility("default")))
#endif

// Public standalone C ABI for NovaEngine M0 UI probe (TASK-001-02 / RML-01..05).
// Must compile cleanly without RmlUi include paths and without any STL headers.

#define NOVA_UI_MIN_VIEWPORT_DIM 1
#define NOVA_UI_MAX_VIEWPORT_DIM 16384
#define NOVA_UI_MAX_FILE_BYTES 16384u
#define NOVA_UI_MAX_ELEMENT_ID_BYTES 255u
#define NOVA_UI_MAX_TICKS 3600
#define NOVA_UI_MAX_CLICKS_PER_TICK 32
#define NOVA_UI_MIN_FONT_SIZE_PX 8
#define NOVA_UI_MAX_FONT_SIZE_PX 64
#define NOVA_UI_MAX_UNICODE_CODEPOINT 0x10FFFFu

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
    struct NovaUiRect lastScissorRect;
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
    struct NovaUiRect buttonBox;
    struct NovaUiRect scoreBox;
    struct NovaUiRect clipBox;
};

#if defined(__cplusplus)
static_assert(NOVA_UI_MIN_VIEWPORT_DIM >= 1 && NOVA_UI_MAX_VIEWPORT_DIM >= NOVA_UI_MIN_VIEWPORT_DIM,
              "viewport dimension bounds must be valid");
static_assert(NOVA_UI_MAX_FILE_BYTES >= 256u && NOVA_UI_MAX_FILE_BYTES <= 1048576u,
              "file byte limit must stay bounded");
static_assert(NOVA_UI_MAX_ELEMENT_ID_BYTES >= 1u && NOVA_UI_MAX_ELEMENT_ID_BYTES <= 1024u,
              "element id length limit must stay bounded");
static_assert(NOVA_UI_MAX_TICKS > 0 && NOVA_UI_MAX_CLICKS_PER_TICK > 0,
              "replay tick and click bounds must be positive");
static_assert(NOVA_UI_MIN_FONT_SIZE_PX >= 8 && NOVA_UI_MAX_FONT_SIZE_PX >= NOVA_UI_MIN_FONT_SIZE_PX,
              "font size bounds must be valid");
static_assert(NOVA_UI_MAX_UNICODE_CODEPOINT == 0x10FFFFu,
              "Unicode scalar upper bound must be U+10FFFF");

static_assert(sizeof(NovaUiRect) == 16 && alignof(NovaUiRect) == 4,
              "NovaUiRect ABI layout mismatch");
static_assert(offsetof(NovaUiRect, x) == 0 && offsetof(NovaUiRect, y) == 4 &&
                  offsetof(NovaUiRect, width) == 8 && offsetof(NovaUiRect, height) == 12,
              "NovaUiRect field offsets mismatch");

static_assert(sizeof(NovaUiTextMetrics) == 40 && alignof(NovaUiTextMetrics) == 4,
              "NovaUiTextMetrics ABI layout mismatch");
static_assert(offsetof(NovaUiTextMetrics, widthPx) == 0 &&
                  offsetof(NovaUiTextMetrics, utf8Errors) == 32 &&
                  offsetof(NovaUiTextMetrics, pixelAligned) == 36,
              "NovaUiTextMetrics field offsets mismatch");

static_assert(sizeof(NovaUiFontStats) == 44 && alignof(NovaUiFontStats) == 4,
              "NovaUiFontStats ABI layout mismatch");
static_assert(offsetof(NovaUiFontStats, atlasWidth) == 0 &&
                  offsetof(NovaUiFontStats, fontVersion) == 32 &&
                  offsetof(NovaUiFontStats, utf8DecodeErrors) == 40,
              "NovaUiFontStats field offsets mismatch");

static_assert(sizeof(NovaUiRenderStats) == 80 && alignof(NovaUiRenderStats) == 4,
              "NovaUiRenderStats ABI layout mismatch");
static_assert(offsetof(NovaUiRenderStats, lastScissorRect) == 40 &&
                  offsetof(NovaUiRenderStats, texturesGenerated) == 56 &&
                  offsetof(NovaUiRenderStats, transformSetCalls) == 76,
              "NovaUiRenderStats field offsets mismatch");

static_assert(sizeof(NovaUiStaleTextureResult) == 28 && alignof(NovaUiStaleTextureResult) == 4,
              "NovaUiStaleTextureResult ABI layout mismatch");
static_assert(offsetof(NovaUiStaleTextureResult, oldHandle) == 0 &&
                  offsetof(NovaUiStaleTextureResult, newHandle) == 4 &&
                  offsetof(NovaUiStaleTextureResult, staleRejectionCountAfter) == 24,
              "NovaUiStaleTextureResult field offsets mismatch");

static_assert(sizeof(NovaUiGlyphRecoveryResult) == 36 && alignof(NovaUiGlyphRecoveryResult) == 4,
              "NovaUiGlyphRecoveryResult ABI layout mismatch");
static_assert(offsetof(NovaUiGlyphRecoveryResult, codepoint) == 0 &&
                  offsetof(NovaUiGlyphRecoveryResult, widthAfterPx) == 28 &&
                  offsetof(NovaUiGlyphRecoveryResult, geometryRegenerated) == 32,
              "NovaUiGlyphRecoveryResult field offsets mismatch");

static_assert(sizeof(NovaUiState) == 84 && alignof(NovaUiState) == 4,
              "NovaUiState ABI layout mismatch");
static_assert(offsetof(NovaUiState, buttonBox) == 36 &&
                  offsetof(NovaUiState, scoreBox) == 52 &&
                  offsetof(NovaUiState, clipBox) == 68,
              "NovaUiState field offsets mismatch");
#endif

// Common TASK-001-00 v1 replay contract (driven through real RmlUi button clicks).
NOVA_UI_API int32_t nova_reset(void) NOVA_UI_NOEXCEPT;
NOVA_UI_API int32_t nova_step(int32_t tick, int32_t clicks) NOVA_UI_NOEXCEPT;
NOVA_UI_API int32_t nova_read(int32_t field) NOVA_UI_NOEXCEPT;

// UI Probe lifecycle & inspection API (RML-01..05).
NOVA_UI_API int32_t nova_ui_init(int32_t width, int32_t height) NOVA_UI_NOEXCEPT;
NOVA_UI_API int32_t nova_ui_shutdown(void) NOVA_UI_NOEXCEPT;
NOVA_UI_API int32_t nova_ui_load_document(const char* rmlUtf8, const char* rcssUtf8) NOVA_UI_NOEXCEPT;
NOVA_UI_API int32_t nova_ui_measure_text(
    const char* utf8,
    int32_t sizePx,
    struct NovaUiTextMetrics* outMetrics) NOVA_UI_NOEXCEPT;
NOVA_UI_API int32_t nova_ui_set_glyph_blocked(uint32_t codepoint, int32_t blocked) NOVA_UI_NOEXCEPT;
NOVA_UI_API int32_t nova_ui_get_font_stats(struct NovaUiFontStats* outStats) NOVA_UI_NOEXCEPT;
NOVA_UI_API int32_t nova_ui_get_render_stats(struct NovaUiRenderStats* outStats) NOVA_UI_NOEXCEPT;
NOVA_UI_API int32_t nova_ui_get_element_box(const char* elementId, struct NovaUiRect* outRect) NOVA_UI_NOEXCEPT;
NOVA_UI_API int32_t nova_ui_test_stale_texture(struct NovaUiStaleTextureResult* outResult) NOVA_UI_NOEXCEPT;
NOVA_UI_API int32_t nova_ui_test_missing_glyph_recovery(struct NovaUiGlyphRecoveryResult* outResult) NOVA_UI_NOEXCEPT;
NOVA_UI_API int32_t nova_ui_click(
    int32_t x,
    int32_t y,
    int32_t* outRelayoutDelta,
    int32_t* outScoreEventDelta) NOVA_UI_NOEXCEPT;
NOVA_UI_API int32_t nova_ui_read_state(struct NovaUiState* outState) NOVA_UI_NOEXCEPT;
NOVA_UI_API int32_t nova_ui_read_hud_text(char* buffer, int32_t capacity) NOVA_UI_NOEXCEPT;

#endif // NOVA_UI_PROBE_H

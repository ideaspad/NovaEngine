#pragma once

#include "nova_ui_probe.h"

#include <stddef.h>
#include <stdint.h>

namespace nova::ui_probe {

// Opaque FreeType-free font bridge for TASK-001-02 (RML-02).
// Public header strictly excludes STL and vendor RmlUi headers/types.
class NovaRmlFontBridge final {
public:
    static constexpr int32_t kAtlasWidth = 256;
    static constexpr int32_t kAtlasHeight = 256;
    static constexpr int32_t kAtlasPaddingPx = 1;
    static constexpr int32_t kAtlasChannels = 4;
    static constexpr size_t kAtlasBytes =
        static_cast<size_t>(kAtlasWidth) * static_cast<size_t>(kAtlasHeight) * static_cast<size_t>(kAtlasChannels);
    static constexpr int32_t kMaxFaces = 16;
    static constexpr int32_t kMaxGlyphs = 512;
    static constexpr int32_t kMaxBlocked = 32;
    static constexpr int32_t kMinFontSizePx = NOVA_UI_MIN_FONT_SIZE_PX;
    static constexpr int32_t kMaxFontSizePx = NOVA_UI_MAX_FONT_SIZE_PX;
    static constexpr int32_t kDefaultFontSizePx = 20;
    static constexpr size_t kMaxMeasureBytes = 65536u;

    static_assert(kAtlasWidth > 0 && kAtlasHeight > 0, "atlas dimensions must be positive");
    static_assert(kAtlasPaddingPx >= 1 && kAtlasWidth > 2 * kAtlasPaddingPx && kAtlasHeight > 2 * kAtlasPaddingPx,
                  "atlas padding must leave positive usable area");
    static_assert(kAtlasChannels == 4 && kAtlasBytes == 262144u,
                  "RGBA8 atlas byte size must match 256x256x4");
    static_assert(kMaxFaces > 0 && kMaxGlyphs > 0 && kMaxBlocked > 0,
                  "font bridge pool capacities must be positive");
    static_assert(kMinFontSizePx >= 8 && kMaxFontSizePx >= kMinFontSizePx,
                  "font size range must be valid");
    static_assert(kDefaultFontSizePx >= kMinFontSizePx && kDefaultFontSizePx <= kMaxFontSizePx,
                  "default font size must lie within clamped range");
    static_assert(kMaxFontSizePx + 2 * kAtlasPaddingPx <= kAtlasWidth &&
                      kMaxFontSizePx + 2 * kAtlasPaddingPx <= kAtlasHeight,
                  "largest glyph must fit inside padded atlas page");
    static_assert(kMaxMeasureBytes > 0u && kMaxMeasureBytes <= 1048576u,
                  "text measurement byte cap must be bounded");

    NovaRmlFontBridge() noexcept;
    ~NovaRmlFontBridge() noexcept;

    NovaRmlFontBridge(const NovaRmlFontBridge&) = delete;
    NovaRmlFontBridge& operator=(const NovaRmlFontBridge&) = delete;
    NovaRmlFontBridge(NovaRmlFontBridge&&) = delete;
    NovaRmlFontBridge& operator=(NovaRmlFontBridge&&) = delete;

    [[nodiscard]] bool Initialize() noexcept;
    void Shutdown() noexcept;
    [[nodiscard]] bool IsReady() const noexcept;

    [[nodiscard]] bool Attach() noexcept;
    void Detach() noexcept;

    void ReleaseFontResources() noexcept;
    void ResetState() noexcept;
    [[nodiscard]] bool SetGlyphBlocked(uint32_t codepoint, bool blocked) noexcept;
    [[nodiscard]] bool IsGlyphBlocked(uint32_t codepoint) const noexcept;
    [[nodiscard]] bool MeasureTextDetailed(const char* utf8, int32_t sizePx, NovaUiTextMetrics& outMetrics) noexcept;
    void GetStats(NovaUiFontStats& outStats) const noexcept;
    [[nodiscard]] int32_t GetFaceVersionForSize(int32_t sizePx) noexcept;
    [[nodiscard]] int32_t GetGenerateStringCalls() const noexcept;

private:
    struct Impl;

    Impl* m_impl = nullptr;
    bool m_attached = false;
};

} // namespace nova::ui_probe

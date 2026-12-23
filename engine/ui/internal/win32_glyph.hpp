#pragma once

#include "glyph_atlas.hpp"

namespace nova::ui {

// Owned by the UI thread. All platform COM types stay in the implementation.
class Win32GlyphRasterizer final : public IGlyphRasterizer {
public:
    Win32GlyphRasterizer() noexcept = default;
    Win32GlyphRasterizer(const Win32GlyphRasterizer&) = delete;
    Win32GlyphRasterizer& operator=(const Win32GlyphRasterizer&) = delete;
    ~Win32GlyphRasterizer() override;

    [[nodiscard]] bool SupportsTextRuns() const noexcept override { return true; }
    [[nodiscard]] bool Open() noexcept;
    [[nodiscard]] GlyphRasterizerBackend BackendKind() const noexcept override {
        return GlyphRasterizerBackend::WindowsDirectWrite;
    }
    [[nodiscard]] FontFaceMetrics QueryFaceMetrics(StringView family, uint16_t pixelSize, uint16_t weight,
                                                   float scale) const noexcept override;
    [[nodiscard]] bool RasterizeGlyph(const GlyphRasterizeRequest& request, Span<uint8_t> pixels,
                                      RasterizedGlyphInfo& info) noexcept override;

private:
    struct Face {
        void* object = nullptr;
        uint32_t identity = 0;
    };
    [[nodiscard]] const Face* Resolve(StringView family, uint16_t weight, uint8_t style, uint32_t cp,
                                      uint16_t& glyph, bool& failed) const noexcept;
    void* m_factory = nullptr;
    void* m_collection = nullptr;
    mutable Face m_faces[8]{};
    mutable uint32_t m_cursor = 0;
};

} // namespace nova::ui

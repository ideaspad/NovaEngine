#ifndef NOVA_GLYPHS_PUBLIC_GLYPHS_H
#define NOVA_GLYPHS_PUBLIC_GLYPHS_H

#include <stdint.h>

#if defined(_WIN32)
#if defined(NOVA_GLYPHS_BUILD)
#define NOVA_GLYPH_API __declspec(dllexport)
#else
#define NOVA_GLYPH_API __declspec(dllimport)
#endif
#define NOVA_GLYPH_CALL __cdecl
#else
#define NOVA_GLYPH_API
#define NOVA_GLYPH_CALL
#endif

#ifdef __cplusplus
extern "C" {
#define NOVA_GLYPH_NOEXCEPT noexcept
#else
#define NOVA_GLYPH_NOEXCEPT
#endif

enum {
    NOVA_GLYPH_ABI = 1,
    NOVA_GLYPH_MAX_REQUESTS = 65536,
    NOVA_GLYPH_MAX_TEXT_BYTES = 65536,
    NOVA_GLYPH_MAX_NAME_BYTES = 255,
    NOVA_GLYPH_OK = 0,
    NOVA_GLYPH_INVALID = 1,
    NOVA_GLYPH_CAPACITY = 2,
    NOVA_GLYPH_MISSING = 3,
    NOVA_GLYPH_FAILED = 4,
    NOVA_GLYPH_VERSION = 5
};

// Nonempty UTF-8 span. Size counts bytes, with no terminator or embedded NUL.
typedef struct NovaGlyphUtf8 {
    const char* data;
    uint32_t size;
} NovaGlyphUtf8;

// One text box. NovaGlyphRasterize accepts a single unwrapped line.
// The family must exist. DirectWrite may substitute
// individual runs. A missing family or unresolved glyph returns MISSING.
// fontSize is in scaled target pixels, weight is 1..999. Positive width
// and height specify the pixel rectangle clipped from the top left.
typedef struct NovaGlyphRequest {
    NovaGlyphUtf8 text;
    NovaGlyphUtf8 family;
    NovaGlyphUtf8 language;
    float fontSize;
    uint32_t weight;
    uint32_t width;
    uint32_t height;
} NovaGlyphRequest;

// Unclipped line metrics in target pixels, including trailing spaces.
// fallbacks counts shaped runs using a family other than the requested one.
typedef struct NovaGlyphMetrics {
    float width;
    float height;
    float baseline;
    uint32_t fallbacks;
} NovaGlyphMetrics;

// Borrow all storage for this call. Output ranges must be disjoint from
// each other and the inputs. The batch publishes both outputs on success
// only. Count zero allows null pointers. Provide count metrics and the sum
// of width * height bytes for alpha. Each mask is tightly packed, top to
// bottom in request order, with coverage 0..255 per pixel.
NOVA_GLYPH_API uint32_t NOVA_GLYPH_CALL NovaGlyphRasterize(uint32_t abi, const NovaGlyphRequest* requests,
                                                           uint32_t count, uint8_t* alpha, uint32_t alphaCapacity,
                                                           NovaGlyphMetrics* metrics,
                                                           uint32_t metricsCapacity) NOVA_GLYPH_NOEXCEPT;

// Preserve the exact measurement width (target pixels) separately from the
// rounded, clipped bitmap size. wrap is 0 or 1. lineCount must match layout.
typedef struct NovaGlyphLayout {
    float maxWidth;
    uint32_t wrap;
    uint32_t lineCount;
} NovaGlyphLayout;

// UTF-16 code units, including newlineLength units at the end of this line.
// Baseline is relative to this line's top, both metrics in target pixels.
typedef struct NovaGlyphLine {
    uint32_t length;
    uint32_t newlineLength;
    float height;
    float baseline;
} NovaGlyphLine;

// Same storage and publication contract. Supply count layouts, one per
// request. Provide the sum of lineCount records for lines, in request order.
// Each mask covers one paragraph. Metrics contain its maximum line width,
// total height, first baseline and total fallback runs before clipping.
NOVA_GLYPH_API uint32_t NOVA_GLYPH_CALL NovaGlyphRasterizeLayout(
    uint32_t abi, const NovaGlyphRequest* requests, const NovaGlyphLayout* layouts, uint32_t count, uint8_t* alpha,
    uint32_t alphaCapacity, NovaGlyphMetrics* metrics, uint32_t metricsCapacity, NovaGlyphLine* lines,
    uint32_t lineCapacity) NOVA_GLYPH_NOEXCEPT;

#ifdef __cplusplus
}
#endif
#undef NOVA_GLYPH_NOEXCEPT
#undef NOVA_GLYPH_CALL
#undef NOVA_GLYPH_API
#endif // NOVA_GLYPHS_PUBLIC_GLYPHS_H

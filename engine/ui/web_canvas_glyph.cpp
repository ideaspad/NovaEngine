#include "glyph_atlas.hpp"

#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#if defined(__EMSCRIPTEN__)
#include <emscripten.h>
#endif

namespace nova::ui {

namespace {

[[nodiscard]] uint16_t ClampWebPixelSize(uint16_t sizePx) noexcept {
    if (sizePx < 8u) {
        return 8u;
    }
    if (sizePx > 96u) {
        return 96u;
    }
    return sizePx;
}

[[nodiscard]] float ClampWebScale(float scale) noexcept {
    if (!(scale > 0.25f)) {
        return 1.0f;
    }
    if (scale > 4.0f) {
        return 4.0f;
    }
    return scale;
}

[[nodiscard]] int32_t RoundToInt32Web(float v) noexcept {
    return static_cast<int32_t>(floorf(v + 0.5f));
}

[[nodiscard]] uint32_t ComputeWebFontId(StringView family, uint16_t weight) noexcept {
    const uint32_t familyHash =
        family.IsEmpty() ? 2u : static_cast<uint32_t>(Hash64(family.Data(), family.Size(), UINT64_C(0x57454246)));
    return (familyHash ^ (static_cast<uint32_t>(weight) << 16u)) | 1u;
}

#if defined(__EMSCRIPTEN__)

EM_JS(int, NovaWebCanvasIsAvailableJs, (), {
    try {
        var g = (typeof globalThis !== "undefined") ? globalThis : self;
        var st = g.__novaWebCanvasGlyphState;
        if (st && st.ctx) {
            return 1;
        }
        var canvas = null;
        if (typeof OffscreenCanvas !== "undefined") {
            canvas = new OffscreenCanvas(64, 64);
        } else if (typeof document !== "undefined" && typeof document.createElement === "function") {
            canvas = document.createElement("canvas");
            canvas.width = 64;
            canvas.height = 64;
        }
        if (!canvas || typeof canvas.getContext !== "function") {
            return 0;
        }
        var ctx = canvas.getContext("2d", { willReadFrequently: true });
        if (!ctx || typeof ctx.measureText !== "function" || typeof ctx.fillText !== "function" ||
            typeof ctx.getImageData !== "function") {
            return 0;
        }
        g.__novaWebCanvasGlyphState = { canvas: canvas, ctx: ctx };
        return 1;
    } catch (e) {
        return 0;
    }
});

EM_JS(int, NovaWebCanvasMeasureFaceMetricsJs,
      (const char* familyPtr, int familyLen, int scaledPx, int weight, int style, float* outMetrics), {
    try {
        var g = (typeof globalThis !== "undefined") ? globalThis : self;
        var st = g.__novaWebCanvasGlyphState;
        if (!st || !st.ctx) {
            var canvas = null;
            if (typeof OffscreenCanvas !== "undefined") {
                canvas = new OffscreenCanvas(64, 64);
            } else if (typeof document !== "undefined" && typeof document.createElement === "function") {
                canvas = document.createElement("canvas");
                canvas.width = 64;
                canvas.height = 64;
            }
            if (!canvas || typeof canvas.getContext !== "function") {
                return 0;
            }
            var initCtx = canvas.getContext("2d", { willReadFrequently: true });
            if (!initCtx) {
                return 0;
            }
            st = { canvas: canvas, ctx: initCtx };
            g.__novaWebCanvasGlyphState = st;
        }
        var ctx = st.ctx;
        var family = "";
        if (familyPtr && familyLen > 0) {
            var bytes = new Uint8Array(HEAPU8.buffer, familyPtr, familyLen).slice();
            if (typeof TextDecoder !== "undefined") {
                family = new TextDecoder("utf-8").decode(bytes);
            } else {
                for (var i = 0; i < bytes.length; ++i) {
                    family += String.fromCharCode(bytes[i]);
                }
            }
        }
        var defaultStack =
            "'Microsoft YaHei', 'PingFang SC', 'Noto Sans CJK SC', 'Hiragino Sans GB', 'Heiti SC', sans-serif";
        var familyCss = defaultStack;
        if (family && family !== "NovaCJK" && family !== "NovaSans") {
            var clean = "";
            for (var ci = 0; ci < family.length; ++ci) {
                var cc = family.charCodeAt(ci);
                if (cc >= 32 && cc !== 34 && cc !== 39 && cc !== 92 && cc !== 59) {
                    clean += family.charAt(ci);
                }
            }
            clean = clean.trim();
            if (clean.length > 0) {
                familyCss = "'" + clean + "', " + defaultStack;
            }
        }
        var w = weight > 0 ? Math.max(100, Math.min(900, weight)) : 400;
        var stylePrefix = style !== 0 ? "italic " : "";
        ctx.font = stylePrefix + w + " " + scaledPx + "px " + familyCss;
        ctx.textBaseline = "alphabetic";
        ctx.textAlign = "left";

        var sample = ctx.measureText("\u4e2dHg");
        var ascent = (sample.fontBoundingBoxAscent > 0)
                         ? sample.fontBoundingBoxAscent
                         : ((sample.actualBoundingBoxAscent > 0) ? sample.actualBoundingBoxAscent : scaledPx * 0.8);
        var descent = (sample.fontBoundingBoxDescent > 0)
                          ? sample.fontBoundingBoxDescent
                          : ((sample.actualBoundingBoxDescent > 0) ? sample.actualBoundingBoxDescent : scaledPx * 0.2);
        var xSample = ctx.measureText("x");
        var xHeight = (xSample.actualBoundingBoxAscent > 0) ? xSample.actualBoundingBoxAscent : scaledPx * 0.55;
        if (!(ascent >= 1.0)) {
            ascent = scaledPx * 0.8;
        }
        if (!(descent >= 1.0)) {
            descent = Math.max(1.0, scaledPx * 0.2);
        }
        var lineSpacing = Math.max(ascent + descent, scaledPx * 1.2);
        var base = outMetrics >> 2;
        HEAPF32[base + 0] = ascent;
        HEAPF32[base + 1] = descent;
        HEAPF32[base + 2] = lineSpacing;
        HEAPF32[base + 3] = xHeight;
        return 1;
    } catch (e) {
        return 0;
    }
});

// Returns:
//   1: rasterized bitmap written to outPixels and metrics written to outMetrics[0..4]
//   2: whitespace glyph (advance written to outMetrics[0], bitmapWidth/Height = 0)
//   0: glyph not found or empty ink
//  -1: Canvas 2D host unavailable or runtime error
//  -2: outCapacity too small for tight glyph bitmap
EM_JS(int, NovaWebCanvasRasterizeGlyphJs,
      (const char* familyPtr, int familyLen, uint32_t codepoint, int scaledPx, int weight, int style,
       uint8_t* outPixels, int outCapacity, int32_t* outMetrics), {
    try {
        if (codepoint === 0 || codepoint > 0x10FFFF || (codepoint >= 0xD800 && codepoint <= 0xDFFF)) {
            return 0;
        }
        var g = (typeof globalThis !== "undefined") ? globalThis : self;
        var st = g.__novaWebCanvasGlyphState;
        if (!st || !st.ctx) {
            var canvas = null;
            if (typeof OffscreenCanvas !== "undefined") {
                canvas = new OffscreenCanvas(64, 64);
            } else if (typeof document !== "undefined" && typeof document.createElement === "function") {
                canvas = document.createElement("canvas");
                canvas.width = 64;
                canvas.height = 64;
            }
            if (!canvas || typeof canvas.getContext !== "function") {
                return -1;
            }
            var initCtx = canvas.getContext("2d", { willReadFrequently: true });
            if (!initCtx) {
                return -1;
            }
            st = { canvas: canvas, ctx: initCtx };
            g.__novaWebCanvasGlyphState = st;
        }

        var family = "";
        if (familyPtr && familyLen > 0) {
            var bytes = new Uint8Array(HEAPU8.buffer, familyPtr, familyLen).slice();
            if (typeof TextDecoder !== "undefined") {
                family = new TextDecoder("utf-8").decode(bytes);
            } else {
                for (var i = 0; i < bytes.length; ++i) {
                    family += String.fromCharCode(bytes[i]);
                }
            }
        }
        var defaultStack =
            "'Microsoft YaHei', 'PingFang SC', 'Noto Sans CJK SC', 'Hiragino Sans GB', 'Heiti SC', sans-serif";
        var familyCss = defaultStack;
        if (family && family !== "NovaCJK" && family !== "NovaSans") {
            var clean = "";
            for (var ci = 0; ci < family.length; ++ci) {
                var cc = family.charCodeAt(ci);
                if (cc >= 32 && cc !== 34 && cc !== 39 && cc !== 92 && cc !== 59) {
                    clean += family.charAt(ci);
                }
            }
            clean = clean.trim();
            if (clean.length > 0) {
                familyCss = "'" + clean + "', " + defaultStack;
            }
        }
        var w = weight > 0 ? Math.max(100, Math.min(900, weight)) : 400;
        var stylePrefix = style !== 0 ? "italic " : "";
        var fontStr = stylePrefix + w + " " + scaledPx + "px " + familyCss;

        var ctx = st.ctx;
        ctx.font = fontStr;
        ctx.textBaseline = "alphabetic";
        ctx.textAlign = "left";
        ctx.fillStyle = "#ffffff";

        var ch = String.fromCodePoint(codepoint);
        var m = ctx.measureText(ch);
        var advance = Math.max(1, Math.round(m.width || 0));
        var mBase = outMetrics >> 2;

        if (codepoint === 0x20 || codepoint === 0x3000 || codepoint === 0x00A0 || codepoint === 0x09) {
            HEAP32[mBase + 0] = advance;
            HEAP32[mBase + 1] = 0;
            HEAP32[mBase + 2] = 0;
            HEAP32[mBase + 3] = 0;
            HEAP32[mBase + 4] = 0;
            return 2;
        }

        var pad = Math.max(6, Math.ceil(scaledPx * 0.35));
        var leftEst = Math.ceil(Math.max(m.actualBoundingBoxLeft || 0, 0));
        var rightEst = Math.ceil(Math.max(m.actualBoundingBoxRight || 0, m.width || 0, scaledPx));
        var ascEst = Math.ceil(Math.max(m.actualBoundingBoxAscent || 0, m.fontBoundingBoxAscent || 0, scaledPx));
        var descEst = Math.ceil(Math.max(m.actualBoundingBoxDescent || 0, m.fontBoundingBoxDescent || 0,
                                         Math.ceil(scaledPx * 0.4)));
        var drawX = leftEst + pad;
        var drawY = ascEst + pad;
        var reqW = Math.min(512, Math.max(8, drawX + rightEst + pad));
        var reqH = Math.min(512, Math.max(8, drawY + descEst + pad));

        if (st.canvas.width < reqW || st.canvas.height < reqH) {
            st.canvas.width = Math.max(st.canvas.width, reqW);
            st.canvas.height = Math.max(st.canvas.height, reqH);
            ctx.font = fontStr;
            ctx.textBaseline = "alphabetic";
            ctx.textAlign = "left";
            ctx.fillStyle = "#ffffff";
        }

        ctx.clearRect(0, 0, reqW, reqH);
        ctx.fillText(ch, drawX, drawY);
        var img = ctx.getImageData(0, 0, reqW, reqH).data;

        var minX = reqW;
        var minY = reqH;
        var maxX = -1;
        var maxY = -1;
        for (var py = 0; py < reqH; ++py) {
            var rowOff = py * reqW * 4;
            for (var px = 0; px < reqW; ++px) {
                if (img[rowOff + px * 4 + 3] !== 0) {
                    if (px < minX) minX = px;
                    if (px > maxX) maxX = px;
                    if (py < minY) minY = py;
                    if (py > maxY) maxY = py;
                }
            }
        }

        if (maxX < minX || maxY < minY) {
            return 0;
        }

        var bw = maxX - minX + 1;
        var bh = maxY - minY + 1;
        if (bw * bh > outCapacity) {
            return -2;
        }

        for (var row = 0; row < bh; ++row) {
            var srcRow = (minY + row) * reqW;
            var dstRow = outPixels + row * bw;
            for (var col = 0; col < bw; ++col) {
                HEAPU8[dstRow + col] = img[(srcRow + minX + col) * 4 + 3];
            }
        }

        HEAP32[mBase + 0] = advance;
        HEAP32[mBase + 1] = bw;
        HEAP32[mBase + 2] = bh;
        HEAP32[mBase + 3] = minX - drawX;
        HEAP32[mBase + 4] = drawY - minY;
        return 1;
    } catch (e) {
        return -1;
    }
});

#endif // defined(__EMSCRIPTEN__)

} // namespace

bool IsWebCanvasGlyphAvailable() noexcept {
#if defined(__EMSCRIPTEN__)
    return NovaWebCanvasIsAvailableJs() != 0;
#else
    return false;
#endif
}

bool WebCanvasHostRasterizeCallback(void* userData, const GlyphRasterizeRequest& request, Span<uint8_t> outR8Pixels,
                                    RasterizedGlyphInfo& outInfo) noexcept {
    (void)userData;
    outInfo = RasterizedGlyphInfo{};
    const uint16_t clampedPx = ClampWebPixelSize(request.pixelSize);
    const float effectiveScale = ClampWebScale(request.scale);
    const int32_t scaledPx = RoundToInt32Web(static_cast<float>(clampedPx) * effectiveScale);
    outInfo.actualScale = effectiveScale;
    outInfo.actualFontId = ComputeWebFontId(request.family, request.weight);

    if (request.codepoint == 0u || request.codepoint > 0x10FFFFu ||
        (request.codepoint >= 0xD800u && request.codepoint <= 0xDFFFu)) {
        outInfo.found = false;
        outInfo.hostFailed = false;
        return false;
    }

#if defined(__EMSCRIPTEN__)
    if (scaledPx < 1 || scaledPx > 256) {
        outInfo.found = false;
        outInfo.hostFailed = true;
        return false;
    }
    int32_t metrics[5]{};
    const int32_t cap = outR8Pixels.Size() > static_cast<size_t>(INT32_MAX)
                            ? INT32_MAX
                            : static_cast<int32_t>(outR8Pixels.Size());
    const int status = NovaWebCanvasRasterizeGlyphJs(
        request.family.Data(), static_cast<int>(request.family.Size()), request.codepoint, scaledPx,
        static_cast<int>(request.weight), static_cast<int>(request.style), outR8Pixels.Data(), cap, metrics);
    if (status == 2) {
        outInfo.advancePx = metrics[0] > 0 ? metrics[0] : 1;
        outInfo.bitmapWidth = 0;
        outInfo.bitmapHeight = 0;
        outInfo.bearingX = 0;
        outInfo.bearingY = 0;
        outInfo.isWhitespace = true;
        outInfo.found = true;
        outInfo.hostFailed = false;
        return true;
    }
    if (status == 1) {
        outInfo.advancePx = metrics[0] > 0 ? metrics[0] : 1;
        outInfo.bitmapWidth = metrics[1];
        outInfo.bitmapHeight = metrics[2];
        outInfo.bearingX = metrics[3];
        outInfo.bearingY = metrics[4];
        outInfo.isWhitespace = false;
        outInfo.found = true;
        outInfo.hostFailed = false;
        return true;
    }
    outInfo.found = false;
    outInfo.hostFailed = (status < 0);
    return false;
#else
    (void)scaledPx;
    (void)outR8Pixels;
    outInfo.found = false;
    outInfo.hostFailed = true;
    return false;
#endif
}

bool AttachWebCanvasGlyphCallback(CanvasGlyphRasterizer& rasterizer) noexcept {
    if (!IsWebCanvasGlyphAvailable()) {
        rasterizer.SetHostCallback(nullptr, nullptr);
        return false;
    }
    rasterizer.SetHostCallback(&WebCanvasHostRasterizeCallback, nullptr);
    return true;
}

WebCanvasGlyphRasterizer::WebCanvasGlyphRasterizer(float canvasScale) noexcept
    : m_inner(GlyphRasterizerBackend::WebCanvasAdapter, canvasScale) {
    m_hostAttached = AttachWebCanvasGlyphCallback(m_inner);
}

GlyphRasterizerBackend WebCanvasGlyphRasterizer::BackendKind() const noexcept { return m_inner.BackendKind(); }

FontFaceMetrics WebCanvasGlyphRasterizer::QueryFaceMetrics(StringView family, uint16_t pixelSize, uint16_t weight,
                                                           float scale) const noexcept {
    FontFaceMetrics metrics = m_inner.QueryFaceMetrics(family, pixelSize, weight, scale);
    metrics.actualFontId = ComputeWebFontId(family, weight);
#if defined(__EMSCRIPTEN__)
    if (m_hostAttached) {
        const int32_t scaledPx = RoundToInt32Web(static_cast<float>(metrics.pixelSize) * metrics.scale);
        float measured[4]{};
        if (scaledPx >= 1 && scaledPx <= 256 &&
            NovaWebCanvasMeasureFaceMetricsJs(family.Data(), static_cast<int>(family.Size()), scaledPx,
                                              static_cast<int>(weight), 0, measured) != 0) {
            metrics.ascent = measured[0];
            metrics.descent = measured[1];
            metrics.lineSpacing = measured[2];
            metrics.xHeight = measured[3];
            metrics.underlinePosition = metrics.descent * 0.5f;
            metrics.underlineThickness = metrics.scale;
        }
    }
#endif
    return metrics;
}

bool WebCanvasGlyphRasterizer::RasterizeGlyph(const GlyphRasterizeRequest& request, Span<uint8_t> outR8Pixels,
                                              RasterizedGlyphInfo& outInfo) noexcept {
    return m_inner.RasterizeGlyph(request, outR8Pixels, outInfo);
}

void WebCanvasGlyphRasterizer::SetCanvasScale(float scale) noexcept { m_inner.SetCanvasScale(scale); }

float WebCanvasGlyphRasterizer::CanvasScale() const noexcept { return m_inner.CanvasScale(); }

bool WebCanvasGlyphRasterizer::IsHostAvailable() const noexcept { return m_hostAttached; }

uint64_t WebCanvasGlyphRasterizer::HostCallCount() const noexcept { return m_inner.HostCallCount(); }

} // namespace nova::ui

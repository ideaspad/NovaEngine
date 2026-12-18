#include "core_text.hpp"

#import <CoreText/CoreText.h>
#import <UIKit/UIKit.h>
#include <math.h>
#include <string.h>

namespace nova::ios_host {
namespace {

UIFont* Face(StringView family, uint16_t size, uint16_t weight, float scale, bool italic) {
    const CGFloat points = size * static_cast<CGFloat>(scale);
    if (!isfinite(points) || points <= 0 || points > 1024) {
        return nil;
    }
    UIFont* font = nil;
    if (family.Size() != 0) {
        NSString* name = [[NSString alloc] initWithBytes:family.Data() length:family.Size()
                                              encoding:NSUTF8StringEncoding];
        if (name != nil) {
            font = [UIFont fontWithName:name size:points];
        }
    }
    if (font == nil) {
        font = [UIFont systemFontOfSize:points weight:weight >= 600 ? UIFontWeightBold : UIFontWeightRegular];
    }
    UIFontDescriptorSymbolicTraits traits = font.fontDescriptor.symbolicTraits;
    if (weight >= 600) {
        traits |= UIFontDescriptorTraitBold;
    }
    if (italic) {
        traits |= UIFontDescriptorTraitItalic;
    }
    UIFontDescriptor* descriptor = [font.fontDescriptor fontDescriptorWithSymbolicTraits:traits];
    return descriptor ? [UIFont fontWithDescriptor:descriptor size:points] : font;
}

uint32_t FontId(CTFontRef font) {
    NSString* name = CFBridgingRelease(CTFontCopyPostScriptName(font));
    const uint8_t* bytes = reinterpret_cast<const uint8_t*>(name.UTF8String);
    uint32_t hash = 2166136261u;
    while (bytes && *bytes) {
        hash = (hash ^ *bytes++) * 16777619u;
    }
    return hash ? hash : 1u;
}

} // namespace

ui::FontFaceMetrics CoreText::QueryFaceMetrics(StringView family, uint16_t pixelSize, uint16_t weight,
                                                float scale) const noexcept {
    ui::FontFaceMetrics out{};
    UIFont* face = Face(family, pixelSize, weight, scale, false);
    if (!face) {
        out.actualFontId = 0;
        return out;
    }
    CTFontRef font = (__bridge CTFontRef)face;
    out.pixelSize = pixelSize;
    out.scale = scale;
    out.ascent = static_cast<float>(CTFontGetAscent(font));
    out.descent = static_cast<float>(CTFontGetDescent(font));
    out.lineSpacing = out.ascent + out.descent + static_cast<float>(CTFontGetLeading(font));
    out.xHeight = static_cast<float>(CTFontGetXHeight(font));
    out.underlinePosition = -static_cast<float>(CTFontGetUnderlinePosition(font));
    out.underlineThickness = static_cast<float>(CTFontGetUnderlineThickness(font));
    out.actualFontId = FontId(font);
    return out;
}

bool CoreText::RasterizeGlyph(const ui::GlyphRasterizeRequest& request, Span<uint8_t> pixels,
                              ui::RasterizedGlyphInfo& info) noexcept {
    info = {};
    const uint32_t cp = request.codepoint;
    if (cp > 0x10ffffu || (cp >= 0xd800u && cp <= 0xdfffu)) {
        return false;
    }
    UIFont* base = Face(request.family, request.pixelSize, request.weight, request.scale, request.style != 0);
    if (!base) {
        info.hostFailed = true;
        return false;
    }
    info.actualScale = request.scale;
    if (ui::IsZeroWidthWhitespace(cp)) {
        info.isWhitespace = true;
        info.found = true;
        info.actualFontId = FontId((__bridge CTFontRef)base);
        return true;
    }
    // One scalar may occupy two UTF-16 units. Ask CoreText for the actual fallback face before measuring.
    UniChar text[2] = {static_cast<UniChar>(cp), 0};
    if (cp > 0xffffu) {
        text[0] = static_cast<UniChar>(0xd800u + ((cp - 0x10000u) >> 10u));
        text[1] = static_cast<UniChar>(0xdc00u + (cp & 1023u));
    }
    const CFIndex count = cp > 0xffffu ? 2 : 1;
    NSString* value = [NSString stringWithCharacters:text length:static_cast<NSUInteger>(count)];
    UIFont* actual = CFBridgingRelease(CTFontCreateForString((__bridge CTFontRef)base, (__bridge CFStringRef)value,
                                                            CFRangeMake(0, count)));
    CTFontRef font = (__bridge CTFontRef)actual;
    CGGlyph glyphs[2]{};
    if (!font || !CTFontGetGlyphsForCharacters(font, text, glyphs, count) || glyphs[0] == 0) {
        return false;
    }
    info.actualFontId = FontId(font);
    info.advancePx = static_cast<int32_t>(lround(CTFontGetAdvancesForGlyphs(
        font, kCTFontOrientationHorizontal, glyphs, nullptr, 1)));
    const CGRect box = CTFontGetBoundingRectsForGlyphs(font, kCTFontOrientationHorizontal, glyphs, nullptr, 1);
    if (CGRectIsEmpty(box)) {
        info.isWhitespace = true;
        info.found = true;
        return true;
    }
    const CGRect bounds = CGRectIntegral(box);
    info.bitmapWidth = static_cast<int32_t>(bounds.size.width);
    info.bitmapHeight = static_cast<int32_t>(bounds.size.height);
    info.bearingX = static_cast<int32_t>(CGRectGetMinX(bounds));
    info.bearingY = static_cast<int32_t>(CGRectGetMaxY(bounds));
    const size_t width = static_cast<size_t>(info.bitmapWidth);
    const size_t height = static_cast<size_t>(info.bitmapHeight);
    if (!width || height > pixels.Size() / width || !pixels.Data()) {
        info.hostFailed = true;
        return false;
    }
    memset(pixels.Data(), 0, width * height);
    CGContextRef bitmap = CGBitmapContextCreate(pixels.Data(), width, height, 8, width, nullptr, kCGImageAlphaOnly);
    if (!bitmap) {
        info.hostFailed = true;
        return false;
    }
    CGContextSetShouldSmoothFonts(bitmap, false);
    CGContextSetGrayFillColor(bitmap, 1, 1);
    // A Quartz bitmap in its default user space stores the top scan line first.
    const CGPoint origin = CGPointMake(-CGRectGetMinX(bounds), -CGRectGetMinY(bounds));
    CTFontDrawGlyphs(font, glyphs, &origin, 1, bitmap);
    CGContextRelease(bitmap);
    info.found = true;
    return true;
}

} // namespace nova::ios_host

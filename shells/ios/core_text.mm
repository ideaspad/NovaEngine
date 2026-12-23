#include "core_text.hpp"

#import <CoreText/CoreText.h>
#import <UIKit/UIKit.h>
#include <math.h>
#include <stdlib.h>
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
    if (!font) {
        return 0u;
    }
    NSString* name = CFBridgingRelease(CTFontCopyPostScriptName(font));
    const uint8_t* bytes = reinterpret_cast<const uint8_t*>(name.UTF8String);
    uint32_t hash = 2166136261u;
    while (bytes && *bytes) {
        hash = (hash ^ *bytes++) * 16777619u;
    }
    return hash ? hash : 1u;
}

bool FontHasColorGlyphs(CTFontRef font) {
    if (!font) {
        return false;
    }
    const CTFontSymbolicTraits traits = CTFontGetSymbolicTraits(font);
    return IsColorEmojiFontTraits(static_cast<uint32_t>(traits)) ||
           ((traits & kCTFontTraitColorGlyphs) != 0);
}

NSAttributedString* BuildAttributedText(const CoreTextLayoutRequest& request, UIFont* base) {
    if (!base || request.textUtf8.Size() > kCoreTextMaxRunUtf8Bytes ||
        (request.textUtf8.Size() > 0u && !request.textUtf8.Data())) {
        return nil;
    }
    if (request.letterSpacingPx < -4096 || request.letterSpacingPx > 4096) {
        return nil;
    }
    NSString* text = [[NSString alloc] initWithBytes:request.textUtf8.Data()
                                              length:request.textUtf8.Size()
                                            encoding:NSUTF8StringEncoding];
    if (!text || (request.textUtf8.Size() > 0u && text.length == 0u)) {
        return nil;
    }
    NSMutableParagraphStyle* style = [[NSMutableParagraphStyle alloc] init];
    style.baseWritingDirection = request.baseRtl ? NSWritingDirectionRightToLeft : NSWritingDirectionLeftToRight;
    style.lineBreakMode = (request.maxWidthPx > 0.0f && isfinite(request.maxWidthPx))
                              ? NSLineBreakByWordWrapping
                              : NSLineBreakByClipping;
    NSMutableDictionary* attributes = [NSMutableDictionary dictionaryWithDictionary:@{
        NSFontAttributeName : base,
        NSParagraphStyleAttributeName : style,
        NSForegroundColorAttributeName : UIColor.whiteColor,
    }];
    if (request.letterSpacingPx != 0) {
        attributes[NSKernAttributeName] = @(request.letterSpacingPx);
    }
    return [[NSAttributedString alloc] initWithString:text attributes:attributes];
}

struct OwnedCoreTextFrame {
    CTFramesetterRef framesetter = nullptr;
    CTFrameRef frame = nullptr;
    CTLineRef singleLine = nullptr;
    CGFloat frameWidth = 0.0;
    CGFloat frameHeight = 0.0;
    bool multiline = false;

    ~OwnedCoreTextFrame() {
        if (singleLine) CFRelease(singleLine);
        if (frame) CFRelease(frame);
        if (framesetter) CFRelease(framesetter);
    }

    OwnedCoreTextFrame() = default;
    OwnedCoreTextFrame(const OwnedCoreTextFrame&) = delete;
    OwnedCoreTextFrame& operator=(const OwnedCoreTextFrame&) = delete;
};

bool BuildCoreTextFrame(const CoreTextLayoutRequest& request, OwnedCoreTextFrame& outFrame) {
    UIFont* base = Face(request.family, request.pixelSize, request.weight, request.scale, request.style != 0u);
    if (!base) {
        return false;
    }
    NSAttributedString* input = BuildAttributedText(request, base);
    if (!input) {
        return false;
    }
    const bool hasExplicitNewline = [input.string rangeOfCharacterFromSet:NSCharacterSet.newlineCharacterSet].location != NSNotFound;
    const bool constrained = isfinite(request.maxWidthPx) && request.maxWidthPx > 0.0f;
    if (!constrained && !hasExplicitNewline) {
        CTLineRef line = CTLineCreateWithAttributedString((__bridge CFAttributedStringRef)input);
        if (!line) {
            return false;
        }
        CGFloat ascent = 0.0, descent = 0.0, leading = 0.0;
        const double width = CTLineGetTypographicBounds(line, &ascent, &descent, &leading);
        if (!isfinite(width) || !isfinite(ascent) || !isfinite(descent) || !isfinite(leading)) {
            CFRelease(line);
            return false;
        }
        outFrame.singleLine = line;
        outFrame.frameWidth = static_cast<CGFloat>(width > 0.0 ? width : 0.0);
        outFrame.frameHeight = ascent + descent + (leading > 0.0 ? leading : 0.0);
        outFrame.multiline = false;
        return true;
    }

    CTFramesetterRef framesetter = CTFramesetterCreateWithAttributedString((__bridge CFAttributedStringRef)input);
    if (!framesetter) {
        return false;
    }
    const CGFloat maxW = constrained ? static_cast<CGFloat>(request.maxWidthPx) : CGFLOAT_MAX;
    CFRange fitRange = CFRangeMake(0, 0);
    const CGSize suggested = CTFramesetterSuggestFrameSizeWithConstraints(
        framesetter, CFRangeMake(0, 0), nullptr, CGSizeMake(maxW, CGFLOAT_MAX), &fitRange);
    const CGFloat boxW = constrained ? maxW : fmax(1.0, ceil(suggested.width));
    const CGFloat boxH = fmax(1.0, ceil(suggested.height) + 1.0);
    CGPathRef path = CGPathCreateWithRect(CGRectMake(0.0, 0.0, boxW, boxH), nullptr);
    if (!path) {
        CFRelease(framesetter);
        return false;
    }
    CTFrameRef frame = CTFramesetterCreateFrame(framesetter, CFRangeMake(0, 0), path, nullptr);
    CGPathRelease(path);
    if (!frame) {
        CFRelease(framesetter);
        return false;
    }
    outFrame.framesetter = framesetter;
    outFrame.frame = frame;
    outFrame.frameWidth = suggested.width > 0.0 ? suggested.width : 0.0;
    outFrame.frameHeight = boxH;
    outFrame.multiline = true;
    return true;
}

bool ExtractLineClustersAndRuns(CTLineRef line, uint32_t lineIndex, float lineOriginX,
                                Span<const uint32_t> utf16ToUtf8, uint32_t totalUtf16Length,
                                CoreTextLayoutBuffers buffers, uint32_t& ioRunCursor, uint32_t& ioClusterCursor,
                                CoreTextParagraphMetrics& ioMetrics, CoreTextLineMetrics& outLineMetrics,
                                CoreTextLayoutCounts& ioCounts) {
    const CFRange lineRange = CTLineGetStringRange(line);
    if (lineRange.location < 0 || lineRange.length < 0 ||
        static_cast<uint64_t>(lineRange.location) + static_cast<uint64_t>(lineRange.length) > totalUtf16Length) {
        return false;
    }
    const uint32_t lineU16Start = static_cast<uint32_t>(lineRange.location);
    const uint32_t lineU16Len = static_cast<uint32_t>(lineRange.length);
    bool clamped = false;
    const uint32_t lineU8Start = Utf16IndexToUtf8Byte(utf16ToUtf8, totalUtf16Length, lineU16Start, false, clamped);
    const uint32_t lineU8End =
        Utf16IndexToUtf8Byte(utf16ToUtf8, totalUtf16Length, lineU16Start + lineU16Len, true, clamped);

    outLineMetrics.lineIndex = lineIndex;
    outLineMetrics.utf16Start = lineU16Start;
    outLineMetrics.utf16Length = lineU16Len;
    outLineMetrics.utf8Start = lineU8Start;
    outLineMetrics.utf8Length = lineU8End >= lineU8Start ? (lineU8End - lineU8Start) : 0u;
    outLineMetrics.firstRunIndex = ioRunCursor;
    outLineMetrics.firstClusterIndex = ioClusterCursor;

    CFArrayRef cfRuns = CTLineGetGlyphRuns(line);
    const CFIndex runCount = cfRuns ? CFArrayGetCount(cfRuns) : 0;
    uint32_t writtenRuns = 0u;
    uint32_t writtenClusters = 0u;

    for (CFIndex r = 0; r < runCount; ++r) {
        CTRunRef run = static_cast<CTRunRef>(CFArrayGetValueAtIndex(cfRuns, r));
        if (!run) {
            continue;
        }
        const CFIndex glyphCount = CTRunGetGlyphCount(run);
        const CFRange runRange = CTRunGetStringRange(run);
        if (glyphCount < 0 || runRange.location < 0 || runRange.length < 0 ||
            static_cast<uint64_t>(runRange.location) + static_cast<uint64_t>(runRange.length) > totalUtf16Length) {
            return false;
        }
        const CTRunStatus status = CTRunGetStatus(run);
        const bool isRtl = (status & kCTRunStatusRightToLeft) != 0;
        const bool isNonMonotonic = (status & kCTRunStatusNonMonotonic) != 0;

        CFDictionaryRef runAttrs = CTRunGetAttributes(run);
        CTFontRef runFont = runAttrs ? static_cast<CTFontRef>(CFDictionaryGetValue(runAttrs, kCTFontAttributeName))
                                     : nullptr;
        const bool hasColor = FontHasColorGlyphs(runFont);

        CGFloat runAscent = 0.0, runDescent = 0.0, runLeading = 0.0;
        const double runWidth = CTRunGetTypographicBounds(run, CFRangeMake(0, 0), &runAscent, &runDescent, &runLeading);

        const uint32_t runU16Start = static_cast<uint32_t>(runRange.location);
        const uint32_t runU16Len = static_cast<uint32_t>(runRange.length);
        const uint32_t runU8Start = Utf16IndexToUtf8Byte(utf16ToUtf8, totalUtf16Length, runU16Start, false, clamped);
        const uint32_t runU8End =
            Utf16IndexToUtf8Byte(utf16ToUtf8, totalUtf16Length, runU16Start + runU16Len, true, clamped);

        // Compute visual left origin of the run inside the line.
        CGFloat edgeStart = CTLineGetOffsetForStringIndex(line, runRange.location, nullptr);
        CGFloat edgeEnd = CTLineGetOffsetForStringIndex(line, runRange.location + runRange.length, nullptr);
        const float runVisualLeft = lineOriginX + static_cast<float>(fmin(edgeStart, edgeEnd));

        CoreTextRunInfo runInfo{};
        runInfo.lineIndex = lineIndex;
        runInfo.visualOrder = static_cast<uint32_t>(r);
        runInfo.utf16Start = runU16Start;
        runInfo.utf16Length = runU16Len;
        runInfo.utf8Start = runU8Start;
        runInfo.utf8Length = runU8End >= runU8Start ? (runU8End - runU8Start) : 0u;
        runInfo.glyphCount = static_cast<uint32_t>(glyphCount);
        runInfo.actualFontId = FontId(runFont);
        runInfo.originX = runVisualLeft;
        runInfo.advanceWidth = isfinite(runWidth) ? static_cast<float>(runWidth) : 0.0f;
        runInfo.ascent = isfinite(runAscent) ? static_cast<float>(runAscent) : 0.0f;
        runInfo.descent = isfinite(runDescent) ? static_cast<float>(runDescent) : 0.0f;
        runInfo.leading = isfinite(runLeading) ? static_cast<float>(runLeading) : 0.0f;
        uint8_t flags = 0u;
        if (isRtl) flags |= static_cast<uint8_t>(CoreTextRunFlags::RightToLeft);
        if (isNonMonotonic) flags |= static_cast<uint8_t>(CoreTextRunFlags::NonMonotonic);
        if (hasColor) flags |= static_cast<uint8_t>(CoreTextRunFlags::HasColorGlyphs);
        runInfo.flags = flags;

        ++ioCounts.requiredRuns;
        ++ioMetrics.totalRunCount;
        ioMetrics.totalGlyphCount += static_cast<uint32_t>(glyphCount);
        if (hasColor) {
            ++ioMetrics.colorEmojiRunCount;
            outLineMetrics.hasColorGlyphs = true;
        }

        const uint32_t logicalRunIdx = ioMetrics.totalRunCount - 1u;
        if (ioRunCursor < buffers.runs.Size() && buffers.runs.Data()) {
            buffers.runs.Data()[ioRunCursor++] = runInfo;
            ++writtenRuns;
        } else if (buffers.runs.Data() != nullptr) {
            ioCounts.bufferTooSmall = true;
        }

        // Extract per-glyph UTF-16 string indices via CTRunGetStringIndicesPtr / CTRunGetStringIndices.
        if (glyphCount > 0) {
            int64_t stackIndices[kCoreTextMaxClusters]{};
            int64_t* indicesBuf = stackIndices;
            bool heapAllocated = false;
            if (static_cast<uint32_t>(glyphCount) > kCoreTextMaxClusters) {
                indicesBuf = static_cast<int64_t*>(malloc(static_cast<size_t>(glyphCount) * sizeof(int64_t)));
                if (!indicesBuf) {
                    return false;
                }
                heapAllocated = true;
            }
            const CFIndex* directPtr = CTRunGetStringIndicesPtr(run);
            if (directPtr) {
                for (CFIndex g = 0; g < glyphCount; ++g) {
                    indicesBuf[g] = static_cast<int64_t>(directPtr[g]);
                }
            } else {
                CFIndex cfStack[kCoreTextMaxClusters]{};
                CFIndex* cfBuf = cfStack;
                bool cfHeap = false;
                if (static_cast<uint32_t>(glyphCount) > kCoreTextMaxClusters) {
                    cfBuf = static_cast<CFIndex*>(malloc(static_cast<size_t>(glyphCount) * sizeof(CFIndex)));
                    if (!cfBuf) {
                        if (heapAllocated) free(indicesBuf);
                        return false;
                    }
                    cfHeap = true;
                }
                CTRunGetStringIndices(run, CFRangeMake(0, glyphCount), cfBuf);
                for (CFIndex g = 0; g < glyphCount; ++g) {
                    indicesBuf[g] = static_cast<int64_t>(cfBuf[g]);
                }
                if (cfHeap) free(cfBuf);
            }

            CoreTextClusterInfo scratchClusters[kCoreTextMaxClusters]{};
            uint32_t runClusterCount = 0u;
            uint32_t runRequiredClusters = 0u;
            const bool extracted = ExtractClustersFromRunIndices(
                {indicesBuf, static_cast<size_t>(glyphCount)}, lineIndex, logicalRunIdx, runU16Start,
                runU16Start + runU16Len, isRtl, hasColor, utf16ToUtf8, totalUtf16Length,
                {scratchClusters, kCoreTextMaxClusters}, runClusterCount, runRequiredClusters);
            if (heapAllocated) {
                free(indicesBuf);
            }
            if (!extracted) {
                return false;
            }

            // Populate exact leadingX / trailingX for each cluster via CTLineGetOffsetForStringIndex.
            for (uint32_t c = 0u; c < runClusterCount; ++c) {
                CoreTextClusterInfo& cl = scratchClusters[c];
                const CGFloat lead = CTLineGetOffsetForStringIndex(line, static_cast<CFIndex>(cl.utf16Start), nullptr);
                const CGFloat trail =
                    CTLineGetOffsetForStringIndex(line, static_cast<CFIndex>(cl.utf16Start + cl.utf16Length), nullptr);
                cl.leadingX = lineOriginX + (isfinite(lead) ? static_cast<float>(lead) : 0.0f);
                cl.trailingX = lineOriginX + (isfinite(trail) ? static_cast<float>(trail) : 0.0f);
                ++ioCounts.requiredClusters;
                ++ioMetrics.totalClusterCount;
                if (ioClusterCursor < buffers.clusters.Size() && buffers.clusters.Data()) {
                    buffers.clusters.Data()[ioClusterCursor++] = cl;
                    ++writtenClusters;
                } else if (buffers.clusters.Data() != nullptr) {
                    ioCounts.bufferTooSmall = true;
                }
            }
        }
    }

    outLineMetrics.runCount = writtenRuns;
    outLineMetrics.clusterCount = writtenClusters;
    if (writtenRuns > 1u && buffers.runs.Data()) {
        SortCoreTextRunsVisual({buffers.runs.Data() + outLineMetrics.firstRunIndex, writtenRuns}, ioMetrics.baseRtl);
    }
    return true;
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
    if (!request.IsValidRunSpacing()) {
        info.hostFailed = true;
        return false;
    }
    const uint32_t cp = request.codepoint;
    if (request.runUtf8.IsEmpty() && (cp > 0x10ffffu || (cp >= 0xd800u && cp <= 0xdfffu))) {
        return false;
    }
    UIFont* base = Face(request.family, request.pixelSize, request.weight, request.scale, request.style != 0);
    if (!base) {
        info.hostFailed = true;
        return false;
    }
    info.actualScale = request.scale;
    if (!request.runUtf8.IsEmpty()) {
        @autoreleasepool {
            const bool spaced = request.letterSpacingPx != 0;
            // Keep failures observable until the entire line has been accepted.
            info.hostFailed = spaced;
            if (!request.runUtf8.Data() || (spaced && request.runUtf8.Size() > 4096u)) return false;
            NSString* text = [[NSString alloc] initWithBytes:request.runUtf8.Data() length:request.runUtf8.Size()
                                                   encoding:NSUTF8StringEncoding];
            if (!text.length) return false;
            NSMutableParagraphStyle* style = [[NSMutableParagraphStyle alloc] init];
            style.baseWritingDirection = request.runRtl ? NSWritingDirectionRightToLeft : NSWritingDirectionLeftToRight;
            NSDictionary* attributes = @{NSFontAttributeName:base, NSParagraphStyleAttributeName:style,
                                         NSForegroundColorAttributeName:UIColor.whiteColor};
            if (spaced) {
                // The bitmap uses backing pixels. The caller has already applied the scale.
                NSMutableDictionary* adjusted = [attributes mutableCopy];
                if (!adjusted) return false;
                adjusted[NSKernAttributeName] = @(request.letterSpacingPx);
                attributes = adjusted;
            }
            NSAttributedString* input = [[NSAttributedString alloc] initWithString:text attributes:attributes];
            if (!input) return false;
            CTLineRef line = CTLineCreateWithAttributedString((__bridge CFAttributedStringRef)input);
            if (!line) {
                info.hostFailed = true;
                return false;
            }
            const CGRect bounds = CGRectIntegral(CTLineGetBoundsWithOptions(line, kCTLineBoundsUseGlyphPathBounds));
            const double advance = CTLineGetTypographicBounds(line, nullptr, nullptr, nullptr);
            if (!isfinite(advance) || advance < INT32_MIN || advance > INT32_MAX) {
                CFRelease(line);
                info.hostFailed = true;
                return false;
            }
            info.advancePx = static_cast<int32_t>(lround(advance));
            info.actualFontId = FontId((__bridge CTFontRef)base);
            if (spaced && [text rangeOfCharacterFromSet:
                    NSCharacterSet.whitespaceAndNewlineCharacterSet.invertedSet].location == NSNotFound) {
                CFRelease(line);
                if (info.advancePx < 0) return false;
                info.isWhitespace = true;
                info.found = true;
                info.hostFailed = false;
                info.appliedLetterSpacingPx = request.letterSpacingPx;
                return true;
            }
            if (CGRectIsEmpty(bounds) || (spaced && info.advancePx <= 0)) {
                CFRelease(line);
                return false;
            }
            const CGFloat left = CGRectGetMinX(bounds);
            const CGFloat top = CGRectGetMaxY(bounds);
            if (!isfinite(bounds.size.width) || !isfinite(bounds.size.height) ||
                !isfinite(left) || !isfinite(top) ||
                bounds.size.width > INT32_MAX || bounds.size.height > INT32_MAX ||
                left < INT32_MIN || left > INT32_MAX || top < INT32_MIN || top > INT32_MAX) {
                CFRelease(line);
                info.hostFailed = true;
                return false;
            }
            info.bitmapWidth = static_cast<int32_t>(bounds.size.width);
            info.bitmapHeight = static_cast<int32_t>(bounds.size.height);
            info.bearingX = static_cast<int32_t>(CGRectGetMinX(bounds));
            info.bearingY = static_cast<int32_t>(CGRectGetMaxY(bounds));
            const size_t width = static_cast<size_t>(info.bitmapWidth);
            const size_t height = static_cast<size_t>(info.bitmapHeight);
            CGContextRef bitmap = nullptr;
            if (width && height <= pixels.Size() / width && pixels.Data()) {
                memset(pixels.Data(), 0, width * height);
                bitmap = CGBitmapContextCreate(pixels.Data(), width, height, 8, width, nullptr, kCGImageAlphaOnly);
            }
            if (bitmap) {
                CGContextSetShouldSmoothFonts(bitmap, false);
                CGContextSetTextPosition(bitmap, -CGRectGetMinX(bounds), -CGRectGetMinY(bounds));
                CTLineDraw(line, bitmap);
                CGContextRelease(bitmap);
                info.found = true;
                info.appliedLetterSpacingPx = request.letterSpacingPx;
            }
            CFRelease(line);
            info.hostFailed = !info.found;
            return info.found;
        }
    }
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

bool CoreText::AnalyzeLayout(const CoreTextLayoutRequest& request, CoreTextLayoutBuffers buffers,
                             CoreTextParagraphMetrics& outMetrics,
                             CoreTextLayoutCounts& outCounts) const noexcept {
    outMetrics = {};
    outCounts = {};
    outMetrics.baseRtl = request.baseRtl;
    outMetrics.utf8ByteLength = static_cast<uint32_t>(request.textUtf8.Size());

    uint32_t utf16ToUtf8[kCoreTextMaxUtf16Units + 1u]{};
    uint32_t utf16Length = 0u;
    if (!BuildUtf8Utf16Map(request.textUtf8, {utf16ToUtf8, kCoreTextMaxUtf16Units + 1u}, utf16Length)) {
        return false;
    }
    outMetrics.utf16UnitLength = utf16Length;
    if (utf16Length == 0u) {
        return true;
    }

    @autoreleasepool {
        OwnedCoreTextFrame owned;
        if (!BuildCoreTextFrame(request, owned)) {
            return false;
        }
        uint32_t runCursor = 0u;
        uint32_t clusterCursor = 0u;

        if (!owned.multiline) {
            CGFloat ascent = 0.0, descent = 0.0, leading = 0.0;
            const double lineW = CTLineGetTypographicBounds(owned.singleLine, &ascent, &descent, &leading);
            CoreTextLineMetrics lineMetrics{};
            lineMetrics.originX = 0.0f;
            lineMetrics.top = 0.0f;
            lineMetrics.baselineY = static_cast<float>(ascent);
            lineMetrics.ascent = static_cast<float>(ascent);
            lineMetrics.descent = static_cast<float>(descent);
            lineMetrics.leading = static_cast<float>(leading > 0.0 ? leading : 0.0);
            lineMetrics.width = isfinite(lineW) ? static_cast<float>(lineW) : 0.0f;
            lineMetrics.height = lineMetrics.ascent + lineMetrics.descent + lineMetrics.leading;

            if (!ExtractLineClustersAndRuns(owned.singleLine, 0u, 0.0f, {utf16ToUtf8, utf16Length + 1u}, utf16Length,
                                            buffers, runCursor, clusterCursor, outMetrics, lineMetrics, outCounts)) {
                return false;
            }
            outCounts.requiredLines = 1u;
            outMetrics.lineCount = 1u;
            outMetrics.width = lineMetrics.width;
            outMetrics.height = lineMetrics.height;
            if (!buffers.lines.IsEmpty() && buffers.lines.Data()) {
                buffers.lines.Data()[0] = lineMetrics;
                outCounts.lineCount = 1u;
            } else if (buffers.lines.Size() == 0u && buffers.lines.Data() != nullptr) {
                outCounts.bufferTooSmall = true;
            }
            outCounts.runCount = runCursor;
            outCounts.clusterCount = clusterCursor;
            return !outCounts.bufferTooSmall;
        }

        CFArrayRef cfLines = CTFrameGetLines(owned.frame);
        const CFIndex lineCount = cfLines ? CFArrayGetCount(cfLines) : 0;
        const CFRange visibleRange = CTFrameGetVisibleStringRange(owned.frame);
        outMetrics.truncated = (visibleRange.location + visibleRange.length) < static_cast<CFIndex>(utf16Length);
        if (lineCount == 0) {
            return true;
        }
        const uint32_t clampedLines =
            static_cast<uint32_t>(lineCount) > kCoreTextMaxLines ? kCoreTextMaxLines : static_cast<uint32_t>(lineCount);
        CGPoint origins[kCoreTextMaxLines]{};
        CTFrameGetLineOrigins(owned.frame, CFRangeMake(0, static_cast<CFIndex>(clampedLines)), origins);

        float maxLineW = 0.0f;
        float totalBottom = 0.0f;
        outCounts.requiredLines = static_cast<uint32_t>(lineCount);
        outMetrics.lineCount = clampedLines;

        for (uint32_t li = 0u; li < clampedLines; ++li) {
            CTLineRef line = static_cast<CTLineRef>(CFArrayGetValueAtIndex(cfLines, static_cast<CFIndex>(li)));
            CGFloat ascent = 0.0, descent = 0.0, leading = 0.0;
            const double lineW = CTLineGetTypographicBounds(line, &ascent, &descent, &leading);
            CoreTextLineMetrics lm{};
            lm.originX = static_cast<float>(origins[li].x);
            lm.ascent = static_cast<float>(ascent);
            lm.descent = static_cast<float>(descent);
            lm.leading = static_cast<float>(leading > 0.0 ? leading : 0.0);
            lm.width = isfinite(lineW) ? static_cast<float>(lineW) : 0.0f;
            ConvertCoreTextLineOriginToTopDown(static_cast<float>(owned.frameHeight), static_cast<float>(origins[li].y),
                                               lm.ascent, lm.descent, lm.leading, lm.top, lm.baselineY, lm.height);
            if (!ExtractLineClustersAndRuns(line, li, lm.originX, {utf16ToUtf8, utf16Length + 1u}, utf16Length, buffers,
                                            runCursor, clusterCursor, outMetrics, lm, outCounts)) {
                return false;
            }
            if (lm.width > maxLineW) maxLineW = lm.width;
            const float bottom = lm.top + lm.height;
            if (bottom > totalBottom) totalBottom = bottom;
            if (li < buffers.lines.Size() && buffers.lines.Data()) {
                buffers.lines.Data()[li] = lm;
                outCounts.lineCount = li + 1u;
            } else if (buffers.lines.Data() != nullptr) {
                outCounts.bufferTooSmall = true;
            }
        }
        outMetrics.width = maxLineW;
        outMetrics.height = totalBottom;
        outCounts.runCount = runCursor;
        outCounts.clusterCount = clusterCursor;
        return !outCounts.bufferTooSmall;
    }
}

bool CoreText::CaretForUtf8Index(const CoreTextLayoutRequest& request, uint32_t utf8ByteOffset,
                                 CoreTextCaretResult& outCaret) const noexcept {
    outCaret = {};
    uint32_t utf16Index = 0u;
    bool indexClamped = false;
    if (!Utf8ByteToUtf16Index(request.textUtf8, utf8ByteOffset, utf16Index, indexClamped)) {
        return false;
    }
    const uint32_t clampedUtf8 = ClampCoreTextCaretUtf8Index(request.textUtf8, utf8ByteOffset, indexClamped);

    @autoreleasepool {
        OwnedCoreTextFrame owned;
        if (!BuildCoreTextFrame(request, owned)) {
            return false;
        }
        if (!owned.multiline) {
            CGFloat ascent = 0.0, descent = 0.0, leading = 0.0;
            const double lineW = CTLineGetTypographicBounds(owned.singleLine, &ascent, &descent, &leading);
            CGFloat secondary = 0.0;
            const CGFloat primary =
                CTLineGetOffsetForStringIndex(owned.singleLine, static_cast<CFIndex>(utf16Index), &secondary);
            bool xClamped = false;
            outCaret.lineIndex = 0u;
            outCaret.utf16Index = utf16Index;
            outCaret.utf8ByteOffset = clampedUtf8;
            outCaret.x = ClampCoreTextCaretX(static_cast<float>(primary), 0.0f, static_cast<float>(lineW), xClamped);
            bool secClamped = false;
            outCaret.secondaryX =
                ClampCoreTextCaretX(static_cast<float>(secondary), 0.0f, static_cast<float>(lineW), secClamped);
            outCaret.top = 0.0f;
            outCaret.height = static_cast<float>(ascent + descent + (leading > 0.0 ? leading : 0.0));
            outCaret.isRtl = request.baseRtl;
            outCaret.clamped = indexClamped || xClamped;
            return true;
        }

        CFArrayRef cfLines = CTFrameGetLines(owned.frame);
        const CFIndex lineCount = cfLines ? CFArrayGetCount(cfLines) : 0;
        if (lineCount == 0) {
            outCaret.utf8ByteOffset = clampedUtf8;
            outCaret.utf16Index = utf16Index;
            outCaret.clamped = true;
            return true;
        }
        const uint32_t clampedLines =
            static_cast<uint32_t>(lineCount) > kCoreTextMaxLines ? kCoreTextMaxLines : static_cast<uint32_t>(lineCount);
        CGPoint origins[kCoreTextMaxLines]{};
        CTFrameGetLineOrigins(owned.frame, CFRangeMake(0, static_cast<CFIndex>(clampedLines)), origins);

        uint32_t targetLine = clampedLines - 1u;
        for (uint32_t li = 0u; li < clampedLines; ++li) {
            CTLineRef line = static_cast<CTLineRef>(CFArrayGetValueAtIndex(cfLines, static_cast<CFIndex>(li)));
            const CFRange range = CTLineGetStringRange(line);
            const uint32_t rStart = static_cast<uint32_t>(range.location);
            const uint32_t rEnd = rStart + static_cast<uint32_t>(range.length);
            if (utf16Index >= rStart && (utf16Index < rEnd || (li + 1u == clampedLines && utf16Index == rEnd))) {
                targetLine = li;
                break;
            }
        }

        CTLineRef line = static_cast<CTLineRef>(CFArrayGetValueAtIndex(cfLines, static_cast<CFIndex>(targetLine)));
        CGFloat ascent = 0.0, descent = 0.0, leading = 0.0;
        const double lineW = CTLineGetTypographicBounds(line, &ascent, &descent, &leading);
        float top = 0.0f, baseline = 0.0f, height = 0.0f;
        ConvertCoreTextLineOriginToTopDown(static_cast<float>(owned.frameHeight),
                                           static_cast<float>(origins[targetLine].y), static_cast<float>(ascent),
                                           static_cast<float>(descent), static_cast<float>(leading), top, baseline,
                                           height);
        CGFloat secondary = 0.0;
        const CGFloat primary = CTLineGetOffsetForStringIndex(line, static_cast<CFIndex>(utf16Index), &secondary);
        const float originX = static_cast<float>(origins[targetLine].x);
        bool xClamped = false, secClamped = false;
        outCaret.lineIndex = targetLine;
        outCaret.utf16Index = utf16Index;
        outCaret.utf8ByteOffset = clampedUtf8;
        outCaret.x = ClampCoreTextCaretX(originX + static_cast<float>(primary), originX, static_cast<float>(lineW), xClamped);
        outCaret.secondaryX =
            ClampCoreTextCaretX(originX + static_cast<float>(secondary), originX, static_cast<float>(lineW), secClamped);
        outCaret.top = top;
        outCaret.height = height;
        outCaret.isRtl = request.baseRtl;
        outCaret.clamped = indexClamped || xClamped;
        return true;
    }
}

bool CoreText::HitTestPosition(const CoreTextLayoutRequest& request, float xPx, float yPx,
                               CoreTextCaretResult& outCaret) const noexcept {
    outCaret = {};
    uint32_t utf16ToUtf8[kCoreTextMaxUtf16Units + 1u]{};
    uint32_t utf16Length = 0u;
    if (!BuildUtf8Utf16Map(request.textUtf8, {utf16ToUtf8, kCoreTextMaxUtf16Units + 1u}, utf16Length)) {
        return false;
    }
    if (utf16Length == 0u) {
        outCaret.clamped = true;
        return true;
    }

    @autoreleasepool {
        OwnedCoreTextFrame owned;
        if (!BuildCoreTextFrame(request, owned)) {
            return false;
        }
        CTLineRef targetLine = owned.singleLine;
        uint32_t targetLineIndex = 0u;
        float lineOriginX = 0.0f;
        float lineTop = 0.0f;
        float lineHeight = 0.0f;
        float lineWidth = 0.0f;
        bool yClamped = false;

        if (!owned.multiline) {
            CGFloat ascent = 0.0, descent = 0.0, leading = 0.0;
            const double w = CTLineGetTypographicBounds(targetLine, &ascent, &descent, &leading);
            lineWidth = isfinite(w) ? static_cast<float>(w) : 0.0f;
            lineHeight = static_cast<float>(ascent + descent + (leading > 0.0 ? leading : 0.0));
            yClamped = !isfinite(yPx) || yPx < 0.0f || yPx > lineHeight;
        } else {
            CFArrayRef cfLines = CTFrameGetLines(owned.frame);
            const CFIndex lineCount = cfLines ? CFArrayGetCount(cfLines) : 0;
            if (lineCount == 0) {
                outCaret.clamped = true;
                return true;
            }
            const uint32_t clampedLines = static_cast<uint32_t>(lineCount) > kCoreTextMaxLines
                                              ? kCoreTextMaxLines
                                              : static_cast<uint32_t>(lineCount);
            CGPoint origins[kCoreTextMaxLines]{};
            CTFrameGetLineOrigins(owned.frame, CFRangeMake(0, static_cast<CFIndex>(clampedLines)), origins);

            const float queryY = isfinite(yPx) ? yPx : 0.0f;
            float bestDist = 1e30f;
            for (uint32_t li = 0u; li < clampedLines; ++li) {
                CTLineRef line = static_cast<CTLineRef>(CFArrayGetValueAtIndex(cfLines, static_cast<CFIndex>(li)));
                CGFloat ascent = 0.0, descent = 0.0, leading = 0.0;
                const double w = CTLineGetTypographicBounds(line, &ascent, &descent, &leading);
                float top = 0.0f, base = 0.0f, h = 0.0f;
                ConvertCoreTextLineOriginToTopDown(static_cast<float>(owned.frameHeight),
                                                   static_cast<float>(origins[li].y), static_cast<float>(ascent),
                                                   static_cast<float>(descent), static_cast<float>(leading), top, base, h);
                if (queryY >= top && queryY <= top + h) {
                    targetLine = line;
                    targetLineIndex = li;
                    lineOriginX = static_cast<float>(origins[li].x);
                    lineTop = top;
                    lineHeight = h;
                    lineWidth = isfinite(w) ? static_cast<float>(w) : 0.0f;
                    yClamped = !isfinite(yPx);
                    break;
                }
                const float midY = top + 0.5f * h;
                const float dist = fabsf(queryY - midY);
                if (dist < bestDist) {
                    bestDist = dist;
                    targetLine = line;
                    targetLineIndex = li;
                    lineOriginX = static_cast<float>(origins[li].x);
                    lineTop = top;
                    lineHeight = h;
                    lineWidth = isfinite(w) ? static_cast<float>(w) : 0.0f;
                    yClamped = true;
                }
            }
        }

        bool xClamped = false;
        const float clampedX = ClampCoreTextCaretX(xPx, lineOriginX, lineWidth, xClamped);
        const CGPoint localPos = CGPointMake(clampedX - lineOriginX, 0.0);
        const CFIndex hit = CTLineGetStringIndexForPosition(targetLine, localPos);
        if (hit == kCFNotFound) {
            return false;
        }
        bool u8Clamped = false;
        const uint32_t u8 = Utf16IndexToUtf8Byte({utf16ToUtf8, utf16Length + 1u}, utf16Length,
                                                 static_cast<int64_t>(hit), false, u8Clamped);
        CGFloat secondary = 0.0;
        const CGFloat primary = CTLineGetOffsetForStringIndex(targetLine, hit, &secondary);
        bool pxClamped = false, secClamped = false;

        outCaret.lineIndex = targetLineIndex;
        outCaret.utf16Index = static_cast<uint32_t>(hit < 0 ? 0 : (hit > static_cast<CFIndex>(utf16Length) ? utf16Length : hit));
        outCaret.utf8ByteOffset = u8;
        outCaret.x = ClampCoreTextCaretX(lineOriginX + static_cast<float>(primary), lineOriginX, lineWidth, pxClamped);
        outCaret.secondaryX =
            ClampCoreTextCaretX(lineOriginX + static_cast<float>(secondary), lineOriginX, lineWidth, secClamped);
        outCaret.top = lineTop;
        outCaret.height = lineHeight;
        outCaret.isRtl = request.baseRtl;
        outCaret.clamped = xClamped || yClamped || u8Clamped || pxClamped;
        return true;
    }
}

bool CoreText::QuerySelectionRects(const CoreTextLayoutRequest& request, uint32_t selUtf8Start, uint32_t selUtf8End,
                                   Span<CoreTextSelectionRect> outRects, uint32_t& outRectCount) const noexcept {
    outRectCount = 0u;
    if (selUtf8Start == selUtf8End || request.textUtf8.IsEmpty()) {
        return true;
    }
    CoreTextLineMetrics lines[kCoreTextMaxLines]{};
    CoreTextClusterInfo clusters[kCoreTextMaxClusters]{};
    CoreTextParagraphMetrics metrics{};
    CoreTextLayoutCounts counts{};
    const CoreTextLayoutBuffers buffers{
        {lines, kCoreTextMaxLines},
        {},
        {clusters, kCoreTextMaxClusters},
    };
    if (!AnalyzeLayout(request, buffers, metrics, counts)) {
        return false;
    }
    uint32_t totalWritten = 0u;
    for (uint32_t li = 0u; li < counts.lineCount; ++li) {
        const CoreTextLineMetrics& lm = lines[li];
        if (lm.clusterCount == 0u || lm.firstClusterIndex + lm.clusterCount > counts.clusterCount) {
            continue;
        }
        uint32_t lineRects = 0u;
        const size_t remaining = outRects.Size() > totalWritten ? (outRects.Size() - totalWritten) : 0u;
        Span<CoreTextSelectionRect> dst = remaining > 0u && outRects.Data()
                                              ? Span<CoreTextSelectionRect>{outRects.Data() + totalWritten, remaining}
                                              : Span<CoreTextSelectionRect>{};
        if (!BuildSelectionRectsFromClusters({clusters + lm.firstClusterIndex, lm.clusterCount}, li, lm.top, lm.height,
                                             selUtf8Start, selUtf8End, dst, lineRects)) {
            return false;
        }
        totalWritten += lineRects;
    }
    outRectCount = totalWritten;
    return true;
}

bool CoreText::HasColorEmojiGlyphs(const ui::GlyphRasterizeRequest& request,
                                   bool& outHasColorGlyphs) const noexcept {
    outHasColorGlyphs = false;
    UIFont* base = Face(request.family, request.pixelSize, request.weight, request.scale, request.style != 0u);
    if (!base) {
        return false;
    }
    @autoreleasepool {
        if (!request.runUtf8.IsEmpty()) {
            CoreTextLayoutRequest layoutReq{};
            layoutReq.family = request.family;
            layoutReq.textUtf8 = request.runUtf8;
            layoutReq.pixelSize = request.pixelSize;
            layoutReq.weight = request.weight;
            layoutReq.scale = request.scale;
            layoutReq.style = request.style;
            layoutReq.baseRtl = request.runRtl;
            layoutReq.letterSpacingPx = request.letterSpacingPx;
            NSAttributedString* input = BuildAttributedText(layoutReq, base);
            if (!input) {
                return false;
            }
            CTLineRef line = CTLineCreateWithAttributedString((__bridge CFAttributedStringRef)input);
            if (!line) {
                return false;
            }
            CFArrayRef cfRuns = CTLineGetGlyphRuns(line);
            const CFIndex runCount = cfRuns ? CFArrayGetCount(cfRuns) : 0;
            for (CFIndex r = 0; r < runCount; ++r) {
                CTRunRef run = static_cast<CTRunRef>(CFArrayGetValueAtIndex(cfRuns, r));
                CFDictionaryRef attrs = run ? CTRunGetAttributes(run) : nullptr;
                CTFontRef runFont =
                    attrs ? static_cast<CTFontRef>(CFDictionaryGetValue(attrs, kCTFontAttributeName)) : nullptr;
                if (FontHasColorGlyphs(runFont)) {
                    outHasColorGlyphs = true;
                    break;
                }
            }
            CFRelease(line);
            return true;
        }
        const uint32_t cp = request.codepoint;
        if (cp > 0x10FFFFu || (cp >= 0xD800u && cp <= 0xDFFFu)) {
            return false;
        }
        UniChar text[2] = {static_cast<UniChar>(cp), 0};
        if (cp > 0xFFFFu) {
            text[0] = static_cast<UniChar>(0xD800u + ((cp - 0x10000u) >> 10u));
            text[1] = static_cast<UniChar>(0xDC00u + (cp & 1023u));
        }
        const CFIndex count = cp > 0xFFFFu ? 2 : 1;
        NSString* value = [NSString stringWithCharacters:text length:static_cast<NSUInteger>(count)];
        UIFont* actual = CFBridgingRelease(
            CTFontCreateForString((__bridge CTFontRef)base, (__bridge CFStringRef)value, CFRangeMake(0, count)));
        CTFontRef font = (__bridge CTFontRef)actual;
        if (!font) {
            return false;
        }
        outHasColorGlyphs = FontHasColorGlyphs(font);
        return true;
    }
}

} // namespace nova::ios_host

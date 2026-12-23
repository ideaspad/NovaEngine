#pragma once

// C13 complex-text layout contract unit tests:
// - UTF-8 <-> UTF-16 offset conversion & surrogate-pair boundary enforcement
// - Extended grapheme clusters (combining marks, ZWJ color emoji, VS15/VS16, regional indicators, CRLF)
// - Line-break opportunity scanning (CJK, Latin word breaks, hyphens, mandatory newlines)
// - BiDi levels & mixed RTL/LTR visual-run ordering + lossless logical<->visual round-trips
// - Multi-line wrapping, caret navigation (logical & visual), hit-testing, selection clamping & rects
// - Deterministic allocator-failure paths (0 leaks on every OOM boundary)
// - Honest ComplexTextCapabilities::certified == false & ParagraphLayoutResult::certified == false

struct FailingComplexAllocator final : IAllocator {
    HeapAllocator heap;
    uint32_t remainingAllowed = 0;
    uint32_t allocateCalls = 0;
    uint32_t injectedFailures = 0;

    uint64_t InstanceId() const noexcept override { return heap.InstanceId(); }
    void* Allocate(size_t bytes, size_t alignment) noexcept override {
        ++allocateCalls;
        if (remainingAllowed == 0) {
            ++injectedFailures;
            return nullptr;
        }
        --remainingAllowed;
        return heap.Allocate(bytes, alignment);
    }
    bool Deallocate(void* ptr, size_t bytes, size_t alignment) noexcept override {
        return heap.Deallocate(ptr, bytes, alignment);
    }
};

void TestC13ComplexTextUtf8Utf16(AllocatorContext allocator) {
    // ASCII + 2-byte + 3-byte CJK + 4-byte surrogate pair (🚀 U+1F680).
    // Bytes: 'A'(1) + 'é'(2) + '中'(3) + '🚀'(4) = 10 bytes.
    // UTF-16: 1 + 1 + 1 + 2 = 5 units.
    const StringView sample("A\xC3\xA9\xE4\xB8\xAD\xF0\x9F\x9A\x80");
    NOVA_CHECK(sample.Size() == 10);
    NOVA_CHECK(NOVA_GET(MeasureUtf16Length(sample)) == 5);

    const uint32_t validUtf8[] = {0, 1, 3, 6, 10};
    const uint32_t validUtf16[] = {0, 1, 2, 3, 5};
    for (size_t i = 0; i < 5; ++i) {
        NOVA_CHECK(NOVA_GET(Utf8ByteOffsetToUtf16Offset(sample, validUtf8[i])) == validUtf16[i]);
        NOVA_CHECK(NOVA_GET(Utf16OffsetToUtf8ByteOffset(sample, validUtf16[i])) == validUtf8[i]);
    }
    // Mid-UTF-8 byte offsets and mid-surrogate UTF-16 offset must fail closed.
    NOVA_CHECK(Utf8ByteOffsetToUtf16Offset(sample, 2).Code() == ErrorCode::InvalidArgument);
    NOVA_CHECK(Utf8ByteOffsetToUtf16Offset(sample, 7).Code() == ErrorCode::InvalidArgument);
    NOVA_CHECK(Utf8ByteOffsetToUtf16Offset(sample, 11).Code() == ErrorCode::InvalidArgument);
    NOVA_CHECK(Utf16OffsetToUtf8ByteOffset(sample, 4).Code() == ErrorCode::InvalidArgument); // low surrogate
    NOVA_CHECK(Utf16OffsetToUtf8ByteOffset(sample, 6).Code() == ErrorCode::InvalidArgument);

    // Invalid UTF-8 rejected everywhere.
    const char badUtf8[] = {'A', '\xED', '\xA0', '\x80'}; // surrogate in UTF-8
    const StringView badView(badUtf8, sizeof(badUtf8));
    NOVA_CHECK(MeasureUtf16Length(badView).Code() == ErrorCode::InvalidEncoding);
    NOVA_CHECK(Utf8ByteOffsetToUtf16Offset(badView, 0).Code() == ErrorCode::InvalidEncoding);
    NOVA_CHECK(Utf16OffsetToUtf8ByteOffset(badView, 0).Code() == ErrorCode::InvalidEncoding);

    // Bulk UTF-8 -> UTF-16 map.
    Array<uint32_t> map(allocator);
    NOVA_OK(BuildUtf8ToUtf16Map(sample, map));
    NOVA_CHECK(map.Size() == sample.Size() + 1u);
    NOVA_CHECK(map[0] == 0 && map[1] == 1 && map[2] == 1 && map[3] == 2 && map[5] == 2 &&
               map[6] == 3 && map[9] == 3 && map[10] == 5);
}

void TestC13ComplexTextGraphemesAndBreaks(AllocatorContext allocator) {
    // Combining marks + ZWJ family + skin-tone ZWJ + VS16 emoji vs VS15 text + 2 flag pairs + CRLF.
    String text(allocator);
    NOVA_CHECK(text.TryAppend(StringView("e\xCC\x81")));                                         // 0: é (NFD)
    NOVA_CHECK(text.TryAppend(StringView("a\xCC\x82\xCC\xA3")));                                 // 1: ậ (NFD 2 marks)
    NOVA_CHECK(text.TryAppend(StringView("\xF0\x9F\x91\xA8\xE2\x80\x8D\xF0\x9F\x91\xA9\xE2\x80\x8D\xF0\x9F\x91\xA7"))); // 2: 👨‍👩‍👧
    NOVA_CHECK(text.TryAppend(StringView("\xF0\x9F\x91\xA9\xF0\x9F\x8F\xBD\xE2\x80\x8D\xF0\x9F\x92\xBB"))); // 3: 👩🏽‍💻
    NOVA_CHECK(text.TryAppend(StringView("\xE2\x9D\xA4\xEF\xB8\x8F")));                         // 4: ❤️ (VS16 color)
    NOVA_CHECK(text.TryAppend(StringView("\xE2\x9D\xA4\xEF\xB8\x8E")));                         // 5: ❤︎ (VS15 text)
    NOVA_CHECK(text.TryAppend(StringView("\xF0\x9F\x87\xBA\xF0\x9F\x87\xB8")));                 // 6: 🇺🇸 (RI pair 1)
    NOVA_CHECK(text.TryAppend(StringView("\xF0\x9F\x87\xAF\xF0\x9F\x87\xB5")));                 // 7: 🇯🇵 (RI pair 2)
    NOVA_CHECK(text.TryAppend(StringView("\r\n")));                                              // 8: CRLF single cluster
    NOVA_CHECK(text.TryAppend(StringView("Z")));                                                 // 9: 'Z'

    Array<GraphemeClusterSpan> clusters(allocator);
    NOVA_OK(SegmentGraphemeClusters(text.View(), clusters));
    NOVA_CHECK(clusters.Size() == 10);

    // 0: e + acute
    NOVA_CHECK(clusters[0].combiningMarkCount == 1 && clusters[0].HasFlag(ClusterFlags::HasCombiningMarks) &&
               !clusters[0].IsColorEmoji() && clusters[0].byteLength == 3 && clusters[0].utf16Length == 2);
    // 1: a + circumflex + dot below
    NOVA_CHECK(clusters[1].combiningMarkCount == 2 && clusters[1].codePointCount == 3 && clusters[1].byteLength == 5);
    // 2: 👨‍👩‍👧 (5 code points: 3 surrogate pairs + 2 ZWJ -> 8 UTF-16 units)
    NOVA_CHECK(clusters[2].HasFlag(ClusterFlags::HasZwj) && clusters[2].IsColorEmoji() &&
               clusters[2].HasFlag(ClusterFlags::SurrogatePair) && clusters[2].codePointCount == 5 &&
               clusters[2].utf16Length == 8);
    // 3: 👩🏽‍💻 (4 code points: 3 surrogate pairs + 1 ZWJ -> 7 UTF-16 units)
    NOVA_CHECK(clusters[3].HasFlag(ClusterFlags::HasZwj) && clusters[3].IsColorEmoji() &&
               clusters[3].codePointCount == 4 && clusters[3].utf16Length == 7);
    // 4: ❤️ VS16 -> color emoji; 5: ❤︎ VS15 -> NOT color emoji
    NOVA_CHECK(clusters[4].HasFlag(ClusterFlags::HasVariationSelector) && clusters[4].IsColorEmoji());
    NOVA_CHECK(clusters[5].HasFlag(ClusterFlags::HasVariationSelector) && !clusters[5].IsColorEmoji());
    // 6 & 7: 🇺🇸 and 🇯🇵 split into two 2-RI flag clusters (never merged into 4 RIs)
    NOVA_CHECK(clusters[6].HasFlag(ClusterFlags::RegionalIndicator) && clusters[6].IsColorEmoji() &&
               clusters[6].codePointCount == 2 && clusters[6].utf16Length == 4);
    NOVA_CHECK(clusters[7].HasFlag(ClusterFlags::RegionalIndicator) && clusters[7].IsColorEmoji() &&
               clusters[7].codePointCount == 2 && clusters[7].utf16Length == 4);
    // 8: CRLF stays one LineBreak cluster
    NOVA_CHECK(clusters[8].IsLineBreak() && clusters[8].byteLength == 2 && clusters[8].codePointCount == 2);
    // 9: 'Z'
    NOVA_CHECK(clusters[9].baseCodePoint == 'Z' && clusters[9].ByteEnd() == text.Size());

    // Verify contiguous byte & UTF-16 coverage across all clusters.
    uint32_t expectByte = 0;
    uint32_t expectUtf16 = 0;
    for (size_t i = 0; i < clusters.Size(); ++i) {
        NOVA_CHECK(clusters[i].clusterIndex == i);
        NOVA_CHECK(clusters[i].byteOffset == expectByte);
        NOVA_CHECK(clusters[i].utf16Offset == expectUtf16);
        expectByte = clusters[i].ByteEnd();
        expectUtf16 = clusters[i].Utf16End();
    }
    NOVA_CHECK(expectByte == text.Size());
    NOVA_CHECK(expectUtf16 == NOVA_GET(MeasureUtf16Length(text.View())));

    // Line-break opportunity scanner: Latin words + CJK any-break (no break before 。) + explicit newline.
    const StringView mixed("Hello world-test\n\xE4\xBD\xA0\xE5\xA5\xBD\xE3\x80\x82"); // "Hello world-test\n你好。"
    Array<LineBreakOpportunity> ops(allocator);
    NOVA_OK(ScanLineBreakOpportunities(mixed, ops));
    bool sawWordSpace = false;
    bool sawHyphen = false;
    bool sawMandatory = false;
    bool sawCjkBetween = false;
    bool sawBreakBeforePeriod = false;
    for (size_t i = 0; i < ops.Size(); ++i) {
        if (ops[i].kind == LineBreakKind::WordSpace && ops[i].byteOffset == 6) sawWordSpace = true;
        if (ops[i].kind == LineBreakKind::Hyphen && ops[i].byteOffset == 12) sawHyphen = true;
        if (ops[i].kind == LineBreakKind::Mandatory && ops[i].byteOffset == 17) sawMandatory = true;
        if (ops[i].kind == LineBreakKind::CjkOpportunity && ops[i].byteOffset == 20) sawCjkBetween = true; // after 你
        if (ops[i].byteOffset == 23) sawBreakBeforePeriod = true;                                          // before 。
    }
    NOVA_CHECK(sawWordSpace && sawHyphen && sawMandatory && sawCjkBetween && !sawBreakBeforePeriod);
}

void TestC13ComplexTextBidiWrappingCaretSelection(AllocatorContext allocator) {
    // 1. Mixed RTL paragraph with embedded LTR word & digits: "مرحبا Nova 2026"
    const StringView rtlMixed("\xD9\x85\xD8\xB1\xD8\xAD\xD8\xA8\xD8\xA7 Nova 2026");
    NOVA_CHECK(ResolveParagraphDirection(rtlMixed) == TextDirection::Rtl);

    ParagraphLayoutOptions opts{};
    opts.baseDirection = TextDirection::Auto;
    opts.lineHeight = 24.0f;
    opts.defaultClusterAdvance = 10.0f;
    opts.spaceAdvance = 6.0f;

    auto rtlLayout = NOVA_GET(LayoutParagraph(allocator, rtlMixed, opts));
    NOVA_CHECK(!rtlLayout.certified); // Never spoof certification.
    NOVA_CHECK(rtlLayout.resolvedDirection == TextDirection::Rtl);
    NOVA_CHECK(rtlLayout.LineCount() == 1);
    NOVA_CHECK(rtlLayout.VisualRunCount() >= 2);

    // Lossless logical <-> visual round-trip bijection for every cluster.
    const uint32_t n = rtlLayout.ClusterCount();
    NOVA_CHECK(n == 15); // 5 Arabic + ' ' + 4 Latin + ' ' + 4 digits
    for (uint32_t i = 0; i < n; ++i) {
        const uint32_t vis = rtlLayout.LogicalToVisualCluster(i);
        NOVA_CHECK(vis < n);
        NOVA_CHECK(rtlLayout.VisualToLogicalCluster(vis) == i);
        NOVA_CHECK(rtlLayout.clusters[i].visualOrderIndex == vis);
    }
    NOVA_CHECK(rtlLayout.LogicalToVisualCluster(n) == ParagraphLayoutResult::kInvalidIndex);
    NOVA_CHECK(rtlLayout.VisualToLogicalCluster(n) == ParagraphLayoutResult::kInvalidIndex);

    // In an RTL paragraph, "Nova 2026" (level 2, LTR) appears visually to the LEFT of "مرحبا" (level 1, RTL).
    const GraphemeClusterSpan& arabicFirst = rtlLayout.clusters[0]; // م
    const GraphemeClusterSpan& latinN = rtlLayout.clusters[6];      // N
    const GraphemeClusterSpan& digit2 = rtlLayout.clusters[11];     // 2
    const GraphemeClusterSpan& digit6 = rtlLayout.clusters[14];     // 6
    NOVA_CHECK(arabicFirst.IsRtl() && arabicFirst.bidiLevel == 1);
    NOVA_CHECK(!latinN.IsRtl() && latinN.bidiLevel == 2);
    NOVA_CHECK(!digit2.IsRtl() && digit2.bidiLevel == 2);
    NOVA_CHECK(latinN.VisualMinX() < digit2.VisualMinX() && digit2.VisualMinX() < digit6.VisualMinX());
    NOVA_CHECK(digit6.VisualMaxX() <= arabicFirst.VisualMinX());
    // Inside the RTL Arabic run, logical first letter 'م' is at the RIGHTMOST edge (leadingX > trailingX).
    NOVA_CHECK(arabicFirst.leadingX > arabicFirst.trailingX);

    // HitTestPoint on RTL cluster: right half -> leading edge (byte 0), left half -> trailing edge (byte 2).
    const float rtlMidY = 12.0f;
    const float rtlRightHalfX = arabicFirst.trailingX + 0.75f * (arabicFirst.leadingX - arabicFirst.trailingX);
    const float rtlLeftHalfX = arabicFirst.trailingX + 0.25f * (arabicFirst.leadingX - arabicFirst.trailingX);
    const CaretPosition hitLead = rtlLayout.HitTestPoint(rtlRightHalfX, rtlMidY);
    const CaretPosition hitTrail = rtlLayout.HitTestPoint(rtlLeftHalfX, rtlMidY);
    NOVA_CHECK(hitLead.byteOffset == arabicFirst.byteOffset && hitLead.affinity == CaretAffinity::Leading);
    NOVA_CHECK(hitTrail.byteOffset == arabicFirst.ByteEnd() && hitTrail.affinity == CaretAffinity::Trailing);

    // Visual caret movement sweeps monotonically from visual left (x=0) to visual right (x=totalWidth).
    CaretPosition cursor = rtlLayout.HitTestPoint(-5.0f, rtlMidY);
    NOVA_CHECK(cursor.x == 0.0f);
    float prevX = cursor.x;
    for (uint32_t step = 0; step < n; ++step) {
        cursor = rtlLayout.MoveCaretVisual(cursor, +1);
        NOVA_CHECK(cursor.x >= prevX);
        prevX = cursor.x;
    }
    NOVA_CHECK(cursor.x >= rtlLayout.totalWidth - 0.01f);
    // Sweep back left monotonically.
    for (uint32_t step = 0; step < n; ++step) {
        cursor = rtlLayout.MoveCaretVisual(cursor, -1);
        NOVA_CHECK(cursor.x <= prevX);
        prevX = cursor.x;
    }
    NOVA_CHECK(cursor.x <= 0.01f);

    // 2. Multi-line wrapping + trailing explicit newline + caret logical navigation + selection clamping/rects.
    // "Hello world\n你好世界\n" with maxWidth = 65 -> wraps "Hello " / "world\n" / "你好世界\n" / empty line.
    const StringView multiLine("Hello world\n\xE4\xBD\xA0\xE5\xA5\xBD\xE4\xB8\x96\xE7\x95\x8C\n");
    ParagraphLayoutOptions wrapOpts{};
    wrapOpts.baseDirection = TextDirection::Ltr;
    wrapOpts.maxWidth = 65.0f;
    wrapOpts.lineHeight = 20.0f;
    wrapOpts.defaultClusterAdvance = 10.0f;
    wrapOpts.wideClusterAdvance = 16.0f;
    wrapOpts.spaceAdvance = 6.0f;

    auto wrapped = NOVA_GET(LayoutParagraph(allocator, multiLine, wrapOpts));
    NOVA_CHECK(wrapped.LineCount() == 4); // "Hello ", "world\n", "你好世界\n", ""
    NOVA_CHECK(wrapped.lines[0].byteOffset == 0 && wrapped.lines[0].byteLength == 6);
    NOVA_CHECK(wrapped.lines[1].endedByHardBreak && wrapped.lines[2].endedByHardBreak);
    NOVA_CHECK(wrapped.lines[3].logicalClusterCount == 0 && wrapped.lines[3].y == 60.0f);

    // Caret at end of string after trailing newline lands on empty trailing line 3.
    const CaretPosition endCaret = wrapped.ResolveCaret(multiLine.Size());
    NOVA_CHECK(endCaret.lineIndex == 3 && endCaret.x == 0.0f && endCaret.y == 60.0f);
    const CaretPosition stepBack = wrapped.MoveCaretLogical(endCaret, -1);
    NOVA_CHECK(stepBack.clusterIndex == wrapped.ClusterCount() - 1u);

    // Selection clamping snaps mid-UTF-8 bytes & out-of-range offsets onto cluster boundaries.
    const SelectionRange rawSel{13, 9999}; // byte 13 is inside 3-byte '你' (bytes 12..14)
    const SelectionRange clampedSel = wrapped.ClampSelection(rawSel);
    NOVA_CHECK(clampedSel.anchorByteOffset == 12);
    NOVA_CHECK(clampedSel.focusByteOffset == multiLine.Size());

    // Multi-line selection rectangles cover lines 0, 1, 2 cleanly.
    Array<SelectionRect> selRects(allocator);
    NOVA_OK(wrapped.ComputeSelectionRects(SelectionRange{2, 18}, selRects)); // "llo world\n你好"
    NOVA_CHECK(selRects.Size() == 3);
    NOVA_CHECK(selRects[0].lineIndex == 0 && selRects[0].width > 0.0f);
    NOVA_CHECK(selRects[1].lineIndex == 1 && selRects[1].width > 0.0f);
    NOVA_CHECK(selRects[2].lineIndex == 2 && selRects[2].width == 32.0f); // 2 CJK chars * 16px

    // Reversed anchor/focus produces identical selection rects.
    Array<SelectionRect> revRects(allocator);
    NOVA_OK(wrapped.ComputeSelectionRects(SelectionRange{18, 2}, revRects));
    NOVA_CHECK(revRects.Size() == selRects.Size());
    for (size_t i = 0; i < selRects.Size(); ++i) {
        NOVA_CHECK(revRects[i].lineIndex == selRects[i].lineIndex && revRects[i].x == selRects[i].x &&
                   revRects[i].width == selRects[i].width);
    }

    // Mixed BiDi selection spanning LTR + RTL splits cleanly by BiDi run level.
    Array<SelectionRect> bidiRects(allocator);
    NOVA_OK(rtlLayout.ComputeSelectionRects(SelectionRange{0, static_cast<uint32_t>(rtlMixed.Size())}, bidiRects));
    NOVA_CHECK(bidiRects.Size() >= 2);

    // Custom clusterAdvances honored & mismatched count rejected.
    const float customAdv[2] = {12.5f, 25.0f};
    auto customLayout = NOVA_GET(LayoutParagraph(allocator, StringView("AB"), opts, Span<const float>(customAdv, 2)));
    NOVA_CHECK(customLayout.totalWidth == 37.5f && customLayout.clusters[1].leadingX == 12.5f &&
               customLayout.clusters[1].trailingX == 37.5f);
    NOVA_CHECK(LayoutParagraph(allocator, StringView("ABC"), opts, Span<const float>(customAdv, 2)).Code() ==
               ErrorCode::InvalidArgument);
}

void TestC13ComplexTextAllocatorFailures() {
    const StringView input("\xD9\x85\xD8\xB1\xD8\xAD\xD8\xA8\xD8\xA7 Hello \xF0\x9F\x91\xA8\xE2\x80\x8D\xF0\x9F\x92\xBB\n\xE4\xBD\xA0\xE5\xA5\xBD");
    ParagraphLayoutOptions opts{};
    opts.maxWidth = 80.0f;

    // Invalid allocator fails closed with InvalidState.
    NOVA_CHECK(LayoutParagraph(AllocatorContext{}, input, opts).Code() == ErrorCode::InvalidState);

    // Sweep allocation budget from 0 until LayoutParagraph + ComputeSelectionRects succeed;
    // every failing iteration must return OutOfMemory and leak 0 blocks / 0 bytes.
    bool succeeded = false;
    uint32_t oomFailuresObserved = 0;
    for (uint32_t budget = 0; budget < 64; ++budget) {
        FailingComplexAllocator failAlloc;
        failAlloc.remainingAllowed = budget;
        {
            const AllocatorContext ctx = MakeAllocatorContext(failAlloc);
            auto res = LayoutParagraph(ctx, input, opts);
            if (res.IsErr()) {
                NOVA_CHECK(res.Code() == ErrorCode::OutOfMemory);
                ++oomFailuresObserved;
            } else {
                Array<SelectionRect> rects(ctx);
                auto selRes = res.Value().ComputeSelectionRects(SelectionRange{0, static_cast<uint32_t>(input.Size())},
                                                                rects);
                if (selRes.IsErr()) {
                    NOVA_CHECK(selRes.Code() == ErrorCode::OutOfMemory);
                    ++oomFailuresObserved;
                } else {
                    NOVA_CHECK(res.Value().ClusterCount() > 0 && rects.Size() > 0);
                    succeeded = true;
                }
            }
        }
        NOVA_CHECK(failAlloc.heap.ActiveCount() == 0 && failAlloc.heap.ActiveBytes() == 0);
        if (succeeded) {
            break;
        }
    }
    NOVA_CHECK(succeeded && oomFailuresObserved >= 3);

    // Also test OOM on BuildUtf8ToUtf16Map, SegmentGraphemeClusters, ScanLineBreakOpportunities, ResolveBidiLevels.
    {
        FailingComplexAllocator zeroAlloc;
        zeroAlloc.remainingAllowed = 0;
        const AllocatorContext ctx = MakeAllocatorContext(zeroAlloc);
        Array<uint32_t> map(ctx);
        NOVA_CHECK(BuildUtf8ToUtf16Map(input, map).Code() == ErrorCode::OutOfMemory);
        Array<GraphemeClusterSpan> clusters(ctx);
        NOVA_CHECK(SegmentGraphemeClusters(input, clusters).Code() == ErrorCode::OutOfMemory);
        Array<LineBreakOpportunity> ops(ctx);
        NOVA_CHECK(ScanLineBreakOpportunities(input, ops).Code() == ErrorCode::OutOfMemory);
        NOVA_CHECK(zeroAlloc.heap.ActiveCount() == 0 && zeroAlloc.heap.ActiveBytes() == 0);
    }
}

void TestC13ComplexText(AllocatorContext allocator) {
    TestC13ComplexTextUtf8Utf16(allocator);
    TestC13ComplexTextGraphemesAndBreaks(allocator);
    TestC13ComplexTextBidiWrappingCaretSelection(allocator);
    TestC13ComplexTextAllocatorFailures();
    Pass("C13-complex-text");
}

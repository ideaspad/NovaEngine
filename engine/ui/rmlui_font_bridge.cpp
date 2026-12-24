#define NOVA_UI_INTERNAL_BRIDGE 1
#include "rmlui_bridge_private.h"

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <dwrite.h>
#include <dwrite_1.h>
#endif

namespace nova::ui::detail {

namespace {

constexpr uint32_t kUiMaxBidiDepth = 125u;

[[nodiscard]] constexpr bool IsUiControlOrLineBreak(uint32_t cp) noexcept {
    return cp == 0x000Au || cp == 0x000Du || cp == 0x0085u || cp == 0x2028u || cp == 0x2029u;
}

[[nodiscard]] constexpr bool IsUiGraphemeControl(uint32_t cp) noexcept {
    if (cp == 0x200Cu || cp == 0x200Du) {
        return false;
    }
    if (cp <= 0x001Fu || (cp >= 0x007Fu && cp <= 0x009Fu)) {
        return true;
    }
    return cp == 0x00ADu || cp == 0x061Cu || cp == 0x180Eu || cp == 0x200Bu || cp == 0x200Eu || cp == 0x200Fu ||
           (cp >= 0x2028u && cp <= 0x202Eu) || (cp >= 0x2060u && cp <= 0x206Fu) || cp == 0xFEFFu;
}

[[nodiscard]] constexpr bool IsUiVariationSelector(uint32_t cp) noexcept {
    return (cp >= 0xFE00u && cp <= 0xFE0Fu) || (cp >= 0xE0100u && cp <= 0xE01EFu);
}

[[nodiscard]] constexpr bool IsUiRegionalIndicator(uint32_t cp) noexcept {
    return cp >= 0x1F1E6u && cp <= 0x1F1FFu;
}

[[nodiscard]] constexpr bool IsUiEmojiModifier(uint32_t cp) noexcept {
    return cp >= 0x1F3FBu && cp <= 0x1F3FFu;
}

[[nodiscard]] constexpr bool IsUiBidiControlCodePoint(uint32_t cp) noexcept {
    return cp == 0x061Cu || cp == 0x200Eu || cp == 0x200Fu || (cp >= 0x202Au && cp <= 0x202Eu) ||
           (cp >= 0x2066u && cp <= 0x2069u);
}

[[nodiscard]] constexpr bool IsUiCombiningMark(uint32_t cp) noexcept {
    if (cp >= 0x0300u && cp <= 0x036Fu) return true;
    if (cp >= 0x0483u && cp <= 0x0489u) return true;
    if (cp >= 0x0591u && cp <= 0x05BDu) return true;
    if (cp == 0x05BFu || cp == 0x05C1u || cp == 0x05C2u || cp == 0x05C4u || cp == 0x05C5u || cp == 0x05C7u) {
        return true;
    }
    if (cp >= 0x0610u && cp <= 0x061Au) return true;
    if (cp >= 0x064Bu && cp <= 0x065Fu) return true;
    if (cp == 0x0670u) return true;
    if (cp >= 0x06D6u && cp <= 0x06EDu && cp != 0x06DDu && cp != 0x06DEu && cp != 0x06E5u && cp != 0x06E6u &&
        cp != 0x06E9u) {
        return true;
    }
    if (cp >= 0x0900u && cp <= 0x0903u) return true;
    if (cp >= 0x093Au && cp <= 0x094Fu) return true;
    if (cp >= 0x0951u && cp <= 0x0957u) return true;
    if (cp == 0x0962u || cp == 0x0963u) return true;
    if (cp == 0x09CDu || cp == 0x0ACDu || cp == 0x0B4Du || cp == 0x0C4Du || cp == 0x0D4Du) return true;
    if (cp == 0x0E31u || (cp >= 0x0E34u && cp <= 0x0E3Au) || (cp >= 0x0E47u && cp <= 0x0E4Eu)) return true;
    if (cp >= 0x1AB0u && cp <= 0x1AFFu) return true;
    if (cp >= 0x1DC0u && cp <= 0x1DFFu) return true;
    if (cp >= 0x20D0u && cp <= 0x20FFu) return true;
    if (cp == 0x3099u || cp == 0x309Au) return true;
    if (cp >= 0xFE20u && cp <= 0xFE2Fu) return true;
    return false;
}

[[nodiscard]] constexpr bool IsUiGraphemeExtend(uint32_t cp) noexcept {
    if (cp == 0x200Cu) return true;
    if (IsUiCombiningMark(cp)) return true;
    if (IsUiVariationSelector(cp)) return true;
    if (IsUiEmojiModifier(cp)) return true;
    if (cp >= 0xE0020u && cp <= 0xE007Fu) return true;
    return false;
}

[[nodiscard]] constexpr bool IsUiGraphemePrepend(uint32_t cp) noexcept {
    return (cp >= 0x0600u && cp <= 0x0605u) || cp == 0x06DDu || cp == 0x070Fu || cp == 0x0890u || cp == 0x0891u ||
           cp == 0x08E2u || cp == 0x110BDu || cp == 0x110CDu;
}

[[nodiscard]] constexpr bool IsUiIndicConjunctConsonant(uint32_t cp) noexcept {
    if ((cp >= 0x0915u && cp <= 0x0939u) || (cp >= 0x0958u && cp <= 0x095Fu)) return true;
    if ((cp >= 0x0995u && cp <= 0x09B9u) || cp == 0x09DCu || cp == 0x09DDu || cp == 0x09DFu || cp == 0x09F0u ||
        cp == 0x09F1u) {
        return true;
    }
    if (cp >= 0x0A95u && cp <= 0x0AB9u) return true;
    if ((cp >= 0x0B15u && cp <= 0x0B39u) || cp == 0x0B5Cu || cp == 0x0B5Du || cp == 0x0B5Fu || cp == 0x0B71u) {
        return true;
    }
    if (cp >= 0x0C15u && cp <= 0x0C39u) return true;
    if (cp >= 0x0D15u && cp <= 0x0D3Au) return true;
    return false;
}

[[nodiscard]] constexpr bool IsUiIndicConjunctLinker(uint32_t cp) noexcept {
    return cp == 0x094Du || cp == 0x09CDu || cp == 0x0ACDu || cp == 0x0B4Du || cp == 0x0C4Du || cp == 0x0D4Du;
}

[[nodiscard]] constexpr bool IsUiIndicConjunctExtend(uint32_t cp) noexcept {
    return IsUiCombiningMark(cp) || cp == 0x200Cu || cp == 0x200Du;
}

[[nodiscard]] constexpr bool IsUiHangulL(uint32_t cp) noexcept {
    return (cp >= 0x1100u && cp <= 0x115Fu) || (cp >= 0xA960u && cp <= 0xA97Cu);
}

[[nodiscard]] constexpr bool IsUiHangulV(uint32_t cp) noexcept {
    return (cp >= 0x1160u && cp <= 0x11A7u) || (cp >= 0xD7B0u && cp <= 0xD7C6u);
}

[[nodiscard]] constexpr bool IsUiHangulT(uint32_t cp) noexcept {
    return (cp >= 0x11A8u && cp <= 0x11FFu) || (cp >= 0xD7CBu && cp <= 0xD7FBu);
}

[[nodiscard]] constexpr bool IsUiHangulSyllable(uint32_t cp) noexcept {
    return cp >= 0xAC00u && cp <= 0xD7A3u;
}

[[nodiscard]] constexpr bool IsUiHangulLV(uint32_t cp) noexcept {
    return IsUiHangulSyllable(cp) && ((cp - 0xAC00u) % 28u == 0u);
}

[[nodiscard]] constexpr bool IsUiHangulLVT(uint32_t cp) noexcept {
    return IsUiHangulSyllable(cp) && ((cp - 0xAC00u) % 28u != 0u);
}

[[nodiscard]] constexpr bool IsUiExtendedPictographic(uint32_t cp) noexcept {
    if (IsUiRegionalIndicator(cp) || IsUiEmojiModifier(cp)) {
        return false;
    }
    if (cp == 0x00A9u || cp == 0x00AEu || cp == 0x203Cu || cp == 0x2049u || cp == 0x2122u || cp == 0x2139u) {
        return true;
    }
    if ((cp >= 0x2194u && cp <= 0x2199u) || cp == 0x21A9u || cp == 0x21AAu) return true;
    if ((cp >= 0x231Au && cp <= 0x231Bu) || cp == 0x2328u || cp == 0x23CFu || (cp >= 0x23E9u && cp <= 0x23F3u) ||
        (cp >= 0x23F8u && cp <= 0x23FAu) || cp == 0x24C2u || cp == 0x25AAu || cp == 0x25ABu || cp == 0x25B6u ||
        cp == 0x25C0u || (cp >= 0x25FBu && cp <= 0x25FEu)) {
        return true;
    }
    if (cp >= 0x2600u && cp <= 0x27BFu) return true;
    if (cp == 0x2934u || cp == 0x2935u || (cp >= 0x2B05u && cp <= 0x2B07u) || cp == 0x2B1Bu || cp == 0x2B1Cu ||
        cp == 0x2B50u || cp == 0x2B55u || cp == 0x3030u || cp == 0x303Du || cp == 0x3297u || cp == 0x3299u) {
        return true;
    }
    if (cp >= 0x1F000u && cp <= 0x1FAFFu) return true;
    return false;
}

[[nodiscard]] constexpr bool IsUiNoBreakGlueCodePoint(uint32_t cp) noexcept {
    return cp == 0x00A0u || cp == 0x2007u || cp == 0x2011u || cp == 0x202Fu;
}

[[nodiscard]] constexpr bool IsUiWordJoinerCodePoint(uint32_t cp) noexcept {
    return cp == 0x2060u || cp == 0xFEFFu;
}

[[nodiscard]] constexpr bool IsUiWhitespaceCodePoint(uint32_t cp) noexcept {
    return cp == 0x0020u || cp == 0x0009u || cp == 0x000Bu || cp == 0x000Cu || cp == 0x00A0u || cp == 0x1680u ||
           (cp >= 0x2000u && cp <= 0x200Au) || cp == 0x202Fu || cp == 0x205Fu || cp == 0x3000u;
}

[[nodiscard]] constexpr bool IsUiBreakableWhitespaceCodePoint(uint32_t cp) noexcept {
    return IsUiWhitespaceCodePoint(cp) && !IsUiNoBreakGlueCodePoint(cp);
}

[[nodiscard]] constexpr bool IsUiCjkCodePoint(uint32_t cp) noexcept {
    if (cp >= 0x3000u && cp <= 0x30FFu) return true;
    if (cp >= 0x3100u && cp <= 0x31FFu) return true;
    if (cp >= 0x3400u && cp <= 0x4DBFu) return true;
    if (cp >= 0x4E00u && cp <= 0x9FFFu) return true;
    if (cp >= 0xAC00u && cp <= 0xD7AFu) return true;
    if (cp >= 0xF900u && cp <= 0xFAFFu) return true;
    if (cp >= 0xFF00u && cp <= 0xFFEFu) return true;
    if (cp >= 0x20000u && cp <= 0x2FA1Fu) return true;
    return false;
}

[[nodiscard]] constexpr bool IsUiArabicCodePoint(uint32_t cp) noexcept {
    return (cp >= 0x0600u && cp <= 0x06FFu) || (cp >= 0x0750u && cp <= 0x077Fu) || (cp >= 0x08A0u && cp <= 0x08FFu) ||
           (cp >= 0xFB50u && cp <= 0xFDFFu) || (cp >= 0xFE70u && cp <= 0xFEFEu);
}

[[nodiscard]] constexpr bool IsUiHebrewCodePoint(uint32_t cp) noexcept {
    return (cp >= 0x0590u && cp <= 0x05FFu) || (cp >= 0xFB1Du && cp <= 0xFB4Fu);
}

[[nodiscard]] constexpr bool IsUiDevanagariCodePoint(uint32_t cp) noexcept {
    return (cp >= 0x0900u && cp <= 0x097Fu) || (cp >= 0xA8E0u && cp <= 0xA8FFu);
}

[[nodiscard]] constexpr bool IsUiThaiCodePoint(uint32_t cp) noexcept {
    return cp >= 0x0E00u && cp <= 0x0E7Fu;
}

[[nodiscard]] constexpr bool IsUiLatinCodePoint(uint32_t cp) noexcept {
    return (cp >= 'A' && cp <= 'Z') || (cp >= 'a' && cp <= 'z') || (cp >= 0x00C0u && cp <= 0x024Fu) ||
           (cp >= 0x1E00u && cp <= 0x1EFFu);
}

[[nodiscard]] constexpr bool IsUiCjkNoBreakBefore(uint32_t cp) noexcept {
    return cp == 0x3001u || cp == 0x3002u || cp == 0x3009u || cp == 0x300Bu || cp == 0x300Du || cp == 0x300Fu ||
           cp == 0x3011u || cp == 0x3015u || cp == 0xFF01u || cp == 0xFF09u || cp == 0xFF0Cu || cp == 0xFF0Eu ||
           cp == 0xFF1Au || cp == 0xFF1Bu || cp == 0xFF1Fu || cp == 0xFF3Du || cp == 0xFF5Du || cp == ',' ||
           cp == '.' || cp == '!' || cp == '?' || cp == ':' || cp == ';' || cp == ')' || cp == ']' || cp == '}';
}

[[nodiscard]] constexpr bool IsUiCjkNoBreakAfter(uint32_t cp) noexcept {
    return cp == 0x3008u || cp == 0x300Au || cp == 0x300Cu || cp == 0x300Eu || cp == 0x3010u || cp == 0x3014u ||
           cp == 0xFF08u || cp == 0xFF3Bu || cp == 0xFF5Bu;
}

[[nodiscard]] constexpr bool IsUiHyphenBreakChar(uint32_t cp) noexcept {
    return cp == '-' || cp == 0x00ADu || cp == 0x2010u || cp == 0x2013u || cp == 0x2014u;
}

enum class UiBidiClass : uint8_t {
    L = 0,
    R,
    AL,
    EN,
    AN,
    ES,
    ET,
    CS,
    WS,
    ON,
    LRI,
    RLI,
    FSI,
    PDI,
    LRE,
    RLE,
    LRO,
    RLO,
    PDF,
    B,
};

[[nodiscard]] constexpr UiBidiClass ClassifyUiBidi(uint32_t cp) noexcept {
    if (cp == 0x2066u) return UiBidiClass::LRI;
    if (cp == 0x2067u) return UiBidiClass::RLI;
    if (cp == 0x2068u) return UiBidiClass::FSI;
    if (cp == 0x2069u) return UiBidiClass::PDI;
    if (cp == 0x202Au) return UiBidiClass::LRE;
    if (cp == 0x202Bu) return UiBidiClass::RLE;
    if (cp == 0x202Du) return UiBidiClass::LRO;
    if (cp == 0x202Eu) return UiBidiClass::RLO;
    if (cp == 0x202Cu) return UiBidiClass::PDF;
    if (cp == 0x200Eu) return UiBidiClass::L;
    if (cp == 0x200Fu || cp == 0x061Cu) return UiBidiClass::R;
    if (IsUiControlOrLineBreak(cp)) return UiBidiClass::B;
    if (cp == 0x00A0u || cp == 0x202Fu || cp == 0x060Cu || cp == 0x066Cu) return UiBidiClass::CS;
    if (IsUiWhitespaceCodePoint(cp)) return UiBidiClass::WS;
    if ((cp >= '0' && cp <= '9') || (cp >= 0x06F0u && cp <= 0x06F9u)) return UiBidiClass::EN;
    if ((cp >= 0x0660u && cp <= 0x0669u) || cp == 0x066Bu || (cp >= 0x0600u && cp <= 0x0605u)) return UiBidiClass::AN;
    if (cp == '+' || cp == '-') return UiBidiClass::ES;
    if (cp == '%' || cp == '$' || cp == '#' || cp == 0x066Au || cp == 0x20ACu || cp == 0x00A3u || cp == 0x00A5u) {
        return UiBidiClass::ET;
    }
    if (cp == '.' || cp == ',' || cp == ':' || cp == '/') return UiBidiClass::CS;
    if (IsUiCombiningMark(cp)) return UiBidiClass::ON;
    if (IsUiArabicCodePoint(cp)) return UiBidiClass::AL;
    if (IsUiHebrewCodePoint(cp) || (cp >= 0x0700u && cp <= 0x074Fu) || (cp >= 0x0780u && cp <= 0x07BFu) ||
        (cp >= 0x10800u && cp <= 0x10FFFu) || (cp >= 0x1E800u && cp <= 0x1EEFFu)) {
        return UiBidiClass::R;
    }
    if (IsUiLatinCodePoint(cp) || IsUiDevanagariCodePoint(cp) || IsUiThaiCodePoint(cp)) {
        return UiBidiClass::L;
    }
    if (IsUiCjkCodePoint(cp)) {
        if ((cp >= 0x3000u && cp <= 0x303Fu) || (cp >= 0xFF00u && cp <= 0xFF0Fu) ||
            (cp >= 0xFF1Au && cp <= 0xFF20u) || (cp >= 0xFF3Bu && cp <= 0xFF40u) ||
            (cp >= 0xFF5Bu && cp <= 0xFF65u)) {
            return UiBidiClass::ON;
        }
        return UiBidiClass::L;
    }
    if ((cp >= 0x0370u && cp <= 0x058Fu) || (cp >= 0x0980u && cp <= 0x1DFFu)) {
        return UiBidiClass::L;
    }
    return UiBidiClass::ON;
}

[[nodiscard]] constexpr bool IsUiStrongRtlClass(UiBidiClass cls) noexcept {
    return cls == UiBidiClass::R || cls == UiBidiClass::AL;
}

[[nodiscard]] constexpr bool IsUiExplicitIsolateOpen(UiBidiClass cls) noexcept {
    return cls == UiBidiClass::LRI || cls == UiBidiClass::RLI || cls == UiBidiClass::FSI;
}

[[nodiscard]] constexpr bool IsUiExplicitBidiFormat(UiBidiClass cls) noexcept {
    return IsUiExplicitIsolateOpen(cls) || cls == UiBidiClass::PDI || cls == UiBidiClass::LRE ||
           cls == UiBidiClass::RLE || cls == UiBidiClass::LRO || cls == UiBidiClass::RLO ||
           cls == UiBidiClass::PDF;
}

[[nodiscard]] constexpr uint8_t LeastUiGreaterOdd(uint8_t level) noexcept {
    return static_cast<uint8_t>((level + 1u) | 1u);
}

[[nodiscard]] constexpr uint8_t LeastUiGreaterEven(uint8_t level) noexcept {
    return static_cast<uint8_t>((level + 2u) & ~1u);
}

[[nodiscard]] UiTextDirection ResolveUiParagraphDirection(StringView utf8, UiTextDirection requested) noexcept {
    if (requested == UiTextDirection::Ltr || requested == UiTextDirection::Rtl) {
        return requested;
    }
    if (utf8.IsEmpty() || utf8.Data() == nullptr) {
        return UiTextDirection::Ltr;
    }
    const uint8_t* bytes = reinterpret_cast<const uint8_t*>(utf8.Data());
    size_t offset = 0u;
    uint32_t isolateDepth = 0u;
    while (offset < utf8.Size()) {
        const Utf8Decoded dec = DecodeUtf8(bytes, utf8.Size(), offset);
        if (dec.error != Utf8Error::Ok) {
            offset += 1u;
            continue;
        }
        offset += dec.byteLength;
        const UiBidiClass cls = ClassifyUiBidi(dec.codePoint);
        if (IsUiExplicitIsolateOpen(cls)) {
            ++isolateDepth;
            continue;
        }
        if (cls == UiBidiClass::PDI) {
            if (isolateDepth > 0u) {
                --isolateDepth;
            }
            continue;
        }
        if (isolateDepth != 0u) {
            continue;
        }
        if (cls == UiBidiClass::L) {
            return UiTextDirection::Ltr;
        }
        if (IsUiStrongRtlClass(cls)) {
            return UiTextDirection::Rtl;
        }
    }
    return UiTextDirection::Ltr;
}

// Keep the inexpensive scalar path for ordinary Latin and CJK runs. For
// combining sequences, emoji, joining scripts and bidirectional text, give
// the *entire* string supplied by RmlUi to the platform layout engine.
// This is a dispatch decision, not a Unicode segmentation or bidi algorithm.
struct RunPlan {
    size_t start = 0;
    size_t end = 0;
    bool whole = false;
    bool rtl = false;
};

[[nodiscard]] RunPlan PlanRun(const uint8_t* bytes, size_t len, size_t start,
                               Rml::Style::Direction direction) noexcept {
    // RmlUi owns line breaking. Preserve the legacy summed-advance metric
    // without forcing the text on both sides of a break down the scalar path.
    RunPlan plan{};
    plan.start = start;
    plan.end = start;
    while (plan.end < len && bytes[plan.end] != 10 && bytes[plan.end] != 13) ++plan.end;
    if (plan.end == start) {
        ++plan.end;
        return plan;
    }
    if (direction == Rml::Style::Direction::Rtl) {
        plan.rtl = true;
    } else if (direction == Rml::Style::Direction::Ltr) {
        plan.rtl = false;
    } else {
        const StringView lineSlice(reinterpret_cast<const char*>(bytes + start), plan.end - start);
        plan.rtl = (ResolveUiParagraphDirection(lineSlice, UiTextDirection::Auto) == UiTextDirection::Rtl);
    }
    plan.whole = plan.rtl;
    for (size_t pos = start; pos < plan.end;) {
        const Utf8Decoded dec = DecodeUtf8(bytes, plan.end, pos);
        if (dec.error != Utf8Error::Ok) {
            // Never fragment a malformed combining sequence into independently
            // cacheable scalars. ResolveRun counts a single failed fragment.
            plan.whole = true;
            return plan;
        }
        const auto cp = dec.codePoint;
        pos += dec.byteLength;
        // Only fast-path ranges that do not include combining marks or
        // joining controls. Let the host handle unfamiliar scripts, enclosing
        // marks and new Unicode blocks without a brittle list of exceptions.
        const bool scalar = cp < 0x300 || (cp >= 0x2010 && cp <= 0x2027) ||
                            (cp >= 0x3000 && cp <= 0x3029) ||
                            (cp >= 0x3041 && cp <= 0x3098) || (cp >= 0x309b && cp <= 0x30ff) ||
                            (cp >= 0x3400 && cp <= 0x4dbf) || (cp >= 0x4e00 && cp <= 0x9fff) ||
                            (cp >= 0xac00 && cp <= 0xd7a3) || (cp >= 0xf900 && cp <= 0xfaff) ||
                            (cp >= 0xff01 && cp <= 0xff5e) || cp == 0x200b;
        if (!scalar) plan.whole = true;
    }
    return plan;
}

[[nodiscard]] bool IsColorEmojiCandidateCodepoint(uint32_t cp) noexcept {
    return (cp >= 0x1F000u && cp <= 0x1FAFFu) || (cp >= 0x2600u && cp <= 0x27BFu) ||
           (cp >= 0x2300u && cp <= 0x23FFu) || (cp >= 0x2B00u && cp <= 0x2BFFu) ||
           (cp >= 0x25A0u && cp <= 0x25FFu) || (cp >= 0x2190u && cp <= 0x21FFu) ||
           cp == 0x00A9u || cp == 0x00AEu || cp == 0x203Cu || cp == 0x2049u || cp == 0x2122u || cp == 0x2139u ||
           cp == 0x24C2u || cp == 0x2934u || cp == 0x2935u || cp == 0x3030u || cp == 0x303Du || cp == 0x3297u ||
           cp == 0x3299u || cp == 0xFE0Fu || cp == 0x20E3u;
}

[[nodiscard]] bool RunMayContainColorEmoji(StringView runUtf8) noexcept {
    const uint8_t* bytes = reinterpret_cast<const uint8_t*>(runUtf8.Data());
    const size_t len = runUtf8.Size();
    for (size_t pos = 0u; pos < len;) {
        const Utf8Decoded dec = DecodeUtf8(bytes, len, pos);
        if (dec.error != Utf8Error::Ok) {
            return false;
        }
        if (IsColorEmojiCandidateCodepoint(dec.codePoint)) {
            return true;
        }
        pos += dec.byteLength;
    }
    return false;
}

[[nodiscard]] bool TryDecodeSingleCodepoint(StringView runUtf8, uint32_t& outCp) noexcept {
    outCp = 0u;
    if (runUtf8.IsEmpty() || runUtf8.Data() == nullptr) {
        return false;
    }
    const Utf8Decoded dec = DecodeUtf8(reinterpret_cast<const uint8_t*>(runUtf8.Data()), runUtf8.Size(), 0u);
    if (dec.error != Utf8Error::Ok || dec.byteLength != runUtf8.Size()) {
        return false;
    }
    outCp = dec.codePoint;
    return true;
}

[[nodiscard]] bool ShouldTryColorRun(const DynamicGlyphAtlas* atlas, const IGlyphRasterizer* rasterizer,
                                     StringView runUtf8) noexcept {
    return atlas != nullptr && rasterizer != nullptr && rasterizer->SupportsColorGlyphs() &&
           atlas->Stats().colorMaxPages > 0u && RunMayContainColorEmoji(runUtf8);
}

[[nodiscard]] bool HasFontExtension(StringView path) noexcept {
    if (path.Size() < 4u) {
        return false;
    }
    auto endsWithCi = [path](const char* suffix, size_t suffixLen) noexcept -> bool {
        if (path.Size() < suffixLen) {
            return false;
        }
        const char* tail = path.Data() + (path.Size() - suffixLen);
        for (size_t i = 0u; i < suffixLen; ++i) {
            char a = tail[i];
            if (a >= 'A' && a <= 'Z') {
                a = static_cast<char>(a - 'A' + 'a');
            }
            if (a != suffix[i]) {
                return false;
            }
        }
        return true;
    };
    return endsWithCi(".woff2", 6u) || endsWithCi(".woff", 5u) || endsWithCi(".ttf", 4u) || endsWithCi(".otf", 4u);
}

[[nodiscard]] bool IsValidFontBinaryHeader(Span<const uint8_t> bytes) noexcept {
    if (bytes.Data() == nullptr || bytes.Size() < 12u) {
        return false;
    }
    const uint8_t* p = bytes.Data();
    const bool sfntTrueType = (p[0] == 0x00u && p[1] == 0x01u && p[2] == 0x00u && p[3] == 0x00u);
    const bool appleTrue = (p[0] == 't' && p[1] == 'r' && p[2] == 'u' && p[3] == 'e');
    const bool postscriptTyp1 = (p[0] == 't' && p[1] == 'y' && p[2] == 'p' && p[3] == '1');
    const bool openTypeCff = (p[0] == 'O' && p[1] == 'T' && p[2] == 'T' && p[3] == 'O');
    const bool ttCollection = (p[0] == 't' && p[1] == 't' && p[2] == 'c' && p[3] == 'f');
    const bool woff = (p[0] == 'w' && p[1] == 'O' && p[2] == 'F' && p[3] == 'F');
    const bool woff2 = (p[0] == 'w' && p[1] == 'O' && p[2] == 'F' && p[3] == '2');
    return sfntTrueType || appleTrue || postscriptTyp1 || openTypeCff || ttCollection || woff || woff2;
}

void DeriveFamilyFromPath(StringView path, UiFixedText<64>& outFamily) noexcept {
    outFamily.Clear();
    if (path.IsEmpty()) {
        outFamily.Assign(StringView("NovaCJK"));
        return;
    }
    size_t start = 0u;
    for (size_t i = 0u; i < path.Size(); ++i) {
        if (path.Data()[i] == '/' || path.Data()[i] == '\\') {
            start = i + 1u;
        }
    }
    size_t end = path.Size();
    for (size_t i = path.Size(); i > start; --i) {
        if (path.Data()[i - 1u] == '.') {
            end = i - 1u;
            break;
        }
    }
    if (end > start) {
        outFamily.Assign(StringView(path.Data() + start, end - start));
    } else {
        outFamily.Assign(path);
    }
}

} // namespace

void NovaRmlFontEngine::Configure(AllocatorContext allocator, DynamicGlyphAtlas* atlas, IGlyphRasterizer* rasterizer,
                                  NovaRmlRenderInterface* render, NovaRmlFileInterface* files) noexcept {
    ReleaseFontResources();
    m_render = render;
    m_files = files;
    m_allocator = allocator;
    m_atlas = atlas;
    m_rasterizer = rasterizer;
    for (uint32_t i = 0; i < kMaxFontFaces; ++i) {
        m_faces[i] = FaceEntry{};
    }
    for (uint32_t i = 0; i < kMaxCachedParagraphLayouts; ++i) {
        m_layoutCache[i].valid = false;
        m_layoutCache[i].text.Clear();
        m_layoutCache[i].runs.Clear();
        m_layoutCache[i].clusters.Clear();
#if defined(_WIN32)
        ReleaseCachedDWriteLayout(m_layoutCache[i]);
#endif
    }
    m_layoutEpoch = 1u;
    m_layoutCacheSeq = 0u;
    for (uint32_t p = 0; p < kMaxAtlasPagesHardLimit; ++p) {
        m_pageTextures[p].Release();
        m_pageBridgeHandles[p] = 0u;
        m_pageUploadedGen[p] = 0u;
        m_pageUploaded[p] = false;
        m_pageTextureDirty[p] = true;
    }
    for (uint32_t p = 0; p < kMaxColorAtlasPagesHardLimit; ++p) {
        m_colorPageTextures[p].Release();
        m_colorPageUploadedGen[p] = 0u;
        m_colorPageUploadedGlyphCount[p] = 0u;
        m_colorPageUploaded[p] = false;
        m_colorPageTextureDirty[p] = true;
        m_colorPagePinnedGen[p] = 0u;
    }
    m_versionBumps = 0u;
    m_generateStringCalls = 0u;
    m_activeScale = 1.0f;
    m_fontKeyVersion = 1u;
    m_webFontChanged = false;
    m_lastWebFontGen = GetWebFontLoadGeneration();
    (void)FindOrCreateFaceIndex(StringView("NovaCJK"), 20, 400, 0u);
}

void NovaRmlFontEngine::SetRasterizer(IGlyphRasterizer* rasterizer) noexcept {
    m_rasterizer = rasterizer;
    if (m_fontKeyVersion == 255u && m_atlas != nullptr) {
        m_atlas->ForgetKeysOnFontVersionWrap();
    }
    m_fontKeyVersion = m_fontKeyVersion == 255u ? 1u : static_cast<uint8_t>(m_fontKeyVersion + 1u);
    for (uint32_t i = 0; i < kMaxFontFaces; ++i) {
        if (m_faces[i].used) {
            RefreshFaceMetrics(m_faces[i]);
        }
    }
    if (m_render != nullptr) {
        m_render->NotifyExternalInvalidation(rhi::TextureHandle{}, UiBridgeTextureInvalidationReason::FontChanged);
    }
    BumpAllFaceVersions();
    const int numContexts = Rml::GetNumContexts();
    for (int c = 0; c < numContexts; ++c) {
        if (Rml::Context* rmlCtx = Rml::GetContext(c)) {
            const int numDocs = rmlCtx->GetNumDocuments();
            for (int d = 0; d < numDocs; ++d) {
                if (auto* doc = rmlui_dynamic_cast<NovaTrackedDocument*>(rmlCtx->GetDocument(d))) {
                    doc->InvalidateLayout();
                }
            }
        }
    }
}

void NovaRmlFontEngine::SetActiveScale(float scale) noexcept {
    const float clamped = (std::isfinite(scale) && scale >= 0.25f) ? (scale <= 4.0f ? scale : 4.0f) : 1.0f;
    if (fabsf(clamped - m_activeScale) > 1e-4f) {
        m_activeScale = clamped;
        for (uint32_t i = 0; i < kMaxFontFaces; ++i) {
            if (m_faces[i].used) {
                RefreshFaceMetrics(m_faces[i]);
            }
        }
        BumpAllFaceVersions();
    }
}

bool NovaRmlFontEngine::LoadFontFace(const Rml::String& fileName, int /*faceIndex*/, bool /*fallbackFace*/,
                                     Rml::Style::FontWeight weight) {
    const StringView path(fileName.c_str(), fileName.size());
    UiFixedText<64> derivedFamily{};
    if (HasFontExtension(path)) {
        DeriveFamilyFromPath(path, derivedFamily);
    } else {
        derivedFamily.Assign(path);
    }

    // If virtual file bytes exist for this font path, register them via browser FontFace API on Web.
    bool registeredWeb = false;
    if (m_files != nullptr && !path.IsEmpty()) {
        bool failed = false;
        const String* fileData = m_files->TryReadFile(path, &failed);
        if (!failed && fileData != nullptr && !fileData->IsEmpty()) {
            registeredWeb = RegisterWebFontFace(
                derivedFamily.View(),
                Span<const uint8_t>(reinterpret_cast<const uint8_t*>(fileData->Data()), fileData->Size()),
                static_cast<uint16_t>(weight), 0u);
        }
    }
    if (!registeredWeb && HasFontExtension(path)) {
        registeredWeb = RegisterWebFontFaceFromUrl(derivedFamily.View(), path, static_cast<uint16_t>(weight), 0u);
    }

    (void)FindOrCreateFaceIndex(derivedFamily.View(), 20, static_cast<uint16_t>(weight), 0u);
    if (registeredWeb) {
        HandleWebFontRegistered();
    } else {
        InvalidateLayoutCache();
    }
    return true;
}

bool NovaRmlFontEngine::LoadFontFace(Rml::Span<const Rml::byte> data, int /*faceIndex*/, const Rml::String& family,
                                     Rml::Style::FontStyle style, Rml::Style::FontWeight weight,
                                     bool /*fallbackFace*/) {
    const StringView fam(family.c_str(), family.size());
    const Span<const uint8_t> bytes(data.data(), data.size());
    if (fam.IsEmpty() || !IsValidFontBinaryHeader(bytes)) {
        return false;
    }
    const bool registeredWeb =
        RegisterWebFontFace(fam, bytes, static_cast<uint16_t>(weight), static_cast<uint8_t>(style));
    (void)FindOrCreateFaceIndex(fam, 20, static_cast<uint16_t>(weight), static_cast<uint8_t>(style));
    if (registeredWeb) {
        HandleWebFontRegistered();
    } else {
        BumpAllFaceVersions();
    }
    return true;
}

Rml::FontFaceHandle NovaRmlFontEngine::GetFontFaceHandle(const Rml::String& family, Rml::Style::FontStyle style,
                                                         Rml::Style::FontWeight weight, int size) {
    const StringView fam(family.c_str(), family.size());
    const int32_t idx =
        FindOrCreateFaceIndex(fam, size > 0 ? size : 20, static_cast<uint16_t>(weight), static_cast<uint8_t>(style));
    return idx >= 0 ? static_cast<Rml::FontFaceHandle>(idx + 1) : 0;
}

Rml::FontEffectsHandle NovaRmlFontEngine::PrepareFontEffects(Rml::FontFaceHandle /*handle*/,
                                                             const Rml::FontEffectList& /*fontEffects*/) {
    return 0;
}

const Rml::FontMetrics& NovaRmlFontEngine::GetFontMetrics(Rml::FontFaceHandle handle) {
    FaceEntry* face = ResolveFace(handle);
    if (face == nullptr) {
        const int32_t idx = FindOrCreateFaceIndex(StringView("NovaCJK"), 20, 400, 0u);
        face = &m_faces[static_cast<size_t>(idx)];
    }
    return face->rmlMetrics;
}

int NovaRmlFontEngine::GetStringWidth(Rml::FontFaceHandle handle, Rml::StringView text,
                                      const Rml::TextShapingContext& textShapingContext,
                                      Rml::Character /*priorCharacter*/) {
    if (m_atlas == nullptr || m_rasterizer == nullptr) {
        return 0;
    }
    FaceEntry* face = ResolveFace(handle);
    const uint16_t pixelSize = face != nullptr ? face->pixelSize : 20u;
    const uint32_t familyHash = face != nullptr ? face->familyHash : 1u;
    const StringView family = face != nullptr ? face->family.View() : StringView("NovaCJK");
    const int32_t letterSpacingPx = RoundToInt32(textShapingContext.letter_spacing);

    const uint8_t* bytes = reinterpret_cast<const uint8_t*>(text.begin());
    const size_t len = text.size();
    RunPlan plan{};
    size_t offset = 0u;
    int64_t totalWidth = 0;
    bool evictedAny = false;

    while (offset < len) {
        if (offset == plan.end) plan = PlanRun(bytes, len, offset, textShapingContext.text_direction);
        const Utf8Decoded dec = DecodeUtf8(bytes, len, offset);
        uint32_t cp = 0xFFFDu;
        if (dec.error == Utf8Error::Ok) {
            cp = dec.codePoint;
            offset += dec.byteLength;
        } else {
            offset += 1u;
        }
        // Skip zero-width control/break codepoints (\n, \r, U+200B) cleanly without rasterizing or adding spacing.
        if (IsZeroWidthWhitespace(cp)) {
            continue;
        }
        const GlyphKey key = MakeGlyphKey(face, familyHash, cp, pixelSize);
        bool pageEvicted = false;
        AtlasGlyphEntry entry{};
        if (plan.whole) {
            const StringView runView(text.begin() + plan.start, plan.end - plan.start);
            if (ShouldTryColorRun(m_atlas, m_rasterizer, runView)) {
                uint32_t singleCp = 0u;
                const uint64_t missingBefore = m_atlas->Stats().missingCodepointCount;
                const uint64_t colorFullBefore = m_atlas->Stats().colorAtlasFullCount;
                if (!plan.rtl && letterSpacingPx == 0 && TryDecodeSingleCodepoint(runView, singleCp)) {
                    const GlyphKey singleKey = MakeGlyphKey(face, familyHash, singleCp, pixelSize);
                    entry = m_atlas->ResolveColorGlyph(singleKey, family, *m_rasterizer, &pageEvicted);
                } else {
                    entry = m_atlas->ResolveColorRun(key, family, *m_rasterizer, runView, plan.rtl, &pageEvicted,
                                                     letterSpacingPx);
                }
                // Graceful R8 fallback when a wide color run cannot fit the color page pool.
                if (entry.isPlaceholder && m_atlas->Stats().missingCodepointCount == missingBefore &&
                    m_atlas->Stats().colorAtlasFullCount > colorFullBefore) {
                    bool r8Evicted = false;
                    entry = m_atlas->ResolveRunImpl(key, family, *m_rasterizer, runView, plan.rtl, &r8Evicted,
                                                    letterSpacingPx, true, false);
                    pageEvicted = pageEvicted || r8Evicted;
                }
            } else {
                // Layout retains only the advance. No UV from this lookup escapes to a mesh.
                entry = m_atlas->ResolveRunImpl(key, family, *m_rasterizer, runView, plan.rtl, &pageEvicted,
                                                letterSpacingPx, true, false);
            }
            offset = plan.end;
        } else {
            entry = m_atlas->ResolveImpl(key, family, *m_rasterizer, &pageEvicted, {}, false, 0, false, false);
        }
        if (pageEvicted) {
            evictedAny = true;
        }
        totalWidth += static_cast<int64_t>(entry.advancePx) + (plan.whole ? 0 : letterSpacingPx);
    }

    if (evictedAny) {
        OnAtlasPageEvicted();
    }
    if (totalWidth <= 0) {
        return 0;
    }
    return totalWidth > INT32_MAX ? INT32_MAX : static_cast<int>(totalWidth);
}

int NovaRmlFontEngine::GenerateString(Rml::RenderManager& renderManager, Rml::FontFaceHandle faceHandle,
                                      Rml::FontEffectsHandle /*fontEffectsHandle*/, Rml::StringView text,
                                      Rml::Vector2f position, Rml::ColourbPremultiplied colour, float /*opacity*/,
                                      const Rml::TextShapingContext& textShapingContext,
                                      Rml::TexturedMeshList& meshList) {
    ++m_generateStringCalls;
    // RmlUi releases the previous layout into empty buffers, then appends
    // every line of this text node into the same list. Keep all prior ink.
    while (!meshList.empty() && meshList.back().mesh.vertices.empty()) meshList.pop_back();
    if (m_atlas == nullptr || m_rasterizer == nullptr) {
        return 0;
    }

    FaceEntry* face = ResolveFace(faceHandle);
    const uint16_t pixelSize = face != nullptr ? face->pixelSize : 20u;
    const uint32_t familyHash = face != nullptr ? face->familyHash : 1u;
    const StringView family = face != nullptr ? face->family.View() : StringView("NovaCJK");
    const int32_t letterSpacingPx = RoundToInt32(textShapingContext.letter_spacing);

    const float originX = std::isfinite(position.x) ? floorf(position.x + 0.5f) : 0.0f;
    const float baselineY = std::isfinite(position.y) ? floorf(position.y + 0.5f) : 0.0f;

    const GlyphAtlasStats& aStats = m_atlas->Stats();
    const float invW = aStats.pageWidth > 0u ? (1.0f / static_cast<float>(aStats.pageWidth)) : 1.0f;
    const float invH = aStats.pageHeight > 0u ? (1.0f / static_cast<float>(aStats.pageHeight)) : 1.0f;
    const float invColorW = aStats.colorPageWidth > 0u ? (1.0f / static_cast<float>(aStats.colorPageWidth)) : 1.0f;
    const float invColorH = aStats.colorPageHeight > 0u ? (1.0f / static_cast<float>(aStats.colorPageHeight)) : 1.0f;

    uint32_t lastPage = UINT32_MAX;
    bool lastPageIsColor = false;

    const uint8_t* bytes = reinterpret_cast<const uint8_t*>(text.begin());
    const size_t len = text.size();
    RunPlan plan{};
    size_t offset = 0u;
    int64_t penX = 0;
    bool evictedAny = false;

    while (offset < len) {
        if (offset == plan.end) plan = PlanRun(bytes, len, offset, textShapingContext.text_direction);
        const Utf8Decoded dec = DecodeUtf8(bytes, len, offset);
        uint32_t cp = 0xFFFDu;
        if (dec.error == Utf8Error::Ok) {
            cp = dec.codePoint;
            offset += dec.byteLength;
        } else {
            offset += 1u;
        }
        if (IsZeroWidthWhitespace(cp)) {
            continue;
        }

        const GlyphKey key = MakeGlyphKey(face, familyHash, cp, pixelSize);
        bool pageEvicted = false;
        const uint64_t missingBefore = aStats.missingCodepointCount;
        AtlasGlyphEntry glyph{};
        if (plan.whole) {
            const StringView runView(text.begin() + plan.start, plan.end - plan.start);
            if (ShouldTryColorRun(m_atlas, m_rasterizer, runView)) {
                uint32_t singleCp = 0u;
                const uint64_t colorFullBefore = aStats.colorAtlasFullCount;
                if (!plan.rtl && letterSpacingPx == 0 && TryDecodeSingleCodepoint(runView, singleCp)) {
                    const GlyphKey singleKey = MakeGlyphKey(face, familyHash, singleCp, pixelSize);
                    glyph = m_atlas->ResolveColorGlyph(singleKey, family, *m_rasterizer, &pageEvicted);
                } else {
                    glyph = m_atlas->ResolveColorRun(key, family, *m_rasterizer, runView, plan.rtl, &pageEvicted,
                                                     letterSpacingPx);
                }
                if (glyph.isPlaceholder && aStats.missingCodepointCount == missingBefore &&
                    aStats.colorAtlasFullCount > colorFullBefore) {
                    bool r8Evicted = false;
                    glyph = m_atlas->ResolveRunImpl(key, family, *m_rasterizer, runView, plan.rtl, &r8Evicted,
                                                    letterSpacingPx, true);
                    pageEvicted = pageEvicted || r8Evicted;
                }
            } else {
                glyph = m_atlas->ResolveRunImpl(key, family, *m_rasterizer, runView, plan.rtl, &pageEvicted,
                                                letterSpacingPx, true);
            }
            offset = plan.end;
        } else {
            glyph = m_atlas->ResolveGlyph(key, family, *m_rasterizer, &pageEvicted);
        }
        if (pageEvicted) {
            evictedAny = true;
        }

        // Missing coverage can use the usual visible marker. A host or
        // capacity failure must not cache a marker as a successful line.
        if (plan.whole && glyph.isPlaceholder && aStats.missingCodepointCount == missingBefore) {
            if (evictedAny) OnAtlasPageEvicted();
            BumpAllFaceVersions();
            if (m_render != nullptr) m_render->RejectDraw();
            return 0;
        }
        const bool isColorGlyph = glyph.isColorGlyph && glyph.pixelFormat == GlyphPixelFormat::RGBA8Unorm;
        const uint32_t pageLimit = isColorGlyph ? kMaxColorAtlasPagesHardLimit : kMaxAtlasPagesHardLimit;
        if (glyph.bitmapWidth > 0 && glyph.bitmapHeight > 0 && glyph.pageIndex < pageLimit) {
            const uint32_t p = glyph.pageIndex;
            if (p != lastPage || isColorGlyph != lastPageIsColor) {
                // Merge adjacent lines only when they sample the same page.
                // Regrouping non-adjacent pages would reorder overlapping ink.
                if (evictedAny) {
                    OnAtlasPageEvicted();
                    evictedAny = false;
                }
                const auto texture =
                    isColorGlyph ? EnsureColorPageTexture(renderManager, p) : EnsurePageTexture(renderManager, p);
                if (!texture) {
                    BumpAllFaceVersions();
                    if (m_render != nullptr) m_render->RejectDraw();
                    return 0;
                }
                if (meshList.empty() || !(meshList.back().texture == texture)) {
                    meshList.resize(meshList.size() + 1u);
                    meshList.back().texture = texture;
                }
                lastPage = p;
                lastPageIsColor = isColorGlyph;
            }
            Rml::Mesh& mesh = meshList.back().mesh;
            const uint32_t width = static_cast<uint32_t>(glyph.bitmapWidth);
            if (isColorGlyph) {
                // Preserve full RGBA8 color emoji channels while honoring element alpha/opacity.
                const Rml::ColourbPremultiplied quadColour(colour.alpha, colour.alpha, colour.alpha, colour.alpha);
                const float x0 = originX + static_cast<float>(penX + static_cast<int64_t>(glyph.bearingX));
                const float y0 = baselineY - static_cast<float>(glyph.bearingY);
                const float x1 = x0 + static_cast<float>(width);
                const float y1 = y0 + static_cast<float>(glyph.bitmapHeight);

                const float u0 = static_cast<float>(glyph.atlasX) * invColorW;
                const float v0 = static_cast<float>(glyph.atlasY) * invColorH;
                const float u1 = static_cast<float>(glyph.atlasX + width) * invColorW;
                const float v1 = static_cast<float>(glyph.atlasY + static_cast<uint32_t>(glyph.bitmapHeight)) * invColorH;

                const int baseVertex = static_cast<int>(mesh.vertices.size());
                mesh.vertices.push_back(Rml::Vertex{Rml::Vector2f(x0, y0), quadColour, Rml::Vector2f(u0, v0)});
                mesh.vertices.push_back(Rml::Vertex{Rml::Vector2f(x1, y0), quadColour, Rml::Vector2f(u1, v0)});
                mesh.vertices.push_back(Rml::Vertex{Rml::Vector2f(x1, y1), quadColour, Rml::Vector2f(u1, v1)});
                mesh.vertices.push_back(Rml::Vertex{Rml::Vector2f(x0, y1), quadColour, Rml::Vector2f(u0, v1)});

                mesh.indices.push_back(baseVertex + 0);
                mesh.indices.push_back(baseVertex + 1);
                mesh.indices.push_back(baseVertex + 2);
                mesh.indices.push_back(baseVertex + 0);
                mesh.indices.push_back(baseVertex + 2);
                mesh.indices.push_back(baseVertex + 3);
            } else {
                const uint32_t strip = m_atlas->RunStripWidth(width);
                const uint32_t atlasX = glyph.atlasX + (strip < width ? 1u : 0u);
                uint32_t atlasY = glyph.atlasY;
                for (uint32_t offsetX = 0; offsetX < width; offsetX += strip) {
                    const uint32_t band = width - offsetX < strip ? width - offsetX : strip;
                    const float x0 =
                        originX + static_cast<float>(penX + static_cast<int64_t>(glyph.bearingX) + offsetX);
                    const float y0 = baselineY - static_cast<float>(glyph.bearingY);
                    const float x1 = x0 + static_cast<float>(band);
                    const float y1 = y0 + static_cast<float>(glyph.bitmapHeight);

                    const float u0 = static_cast<float>(atlasX) * invW;
                    const float v0 = static_cast<float>(atlasY) * invH;
                    const float u1 = static_cast<float>(atlasX + static_cast<uint32_t>(band)) * invW;
                    const float v1 = static_cast<float>(atlasY + static_cast<uint32_t>(glyph.bitmapHeight)) * invH;

                    const int baseVertex = static_cast<int>(mesh.vertices.size());
                    mesh.vertices.push_back(Rml::Vertex{Rml::Vector2f(x0, y0), colour, Rml::Vector2f(u0, v0)});
                    mesh.vertices.push_back(Rml::Vertex{Rml::Vector2f(x1, y0), colour, Rml::Vector2f(u1, v0)});
                    mesh.vertices.push_back(Rml::Vertex{Rml::Vector2f(x1, y1), colour, Rml::Vector2f(u1, v1)});
                    mesh.vertices.push_back(Rml::Vertex{Rml::Vector2f(x0, y1), colour, Rml::Vector2f(u0, v1)});

                    mesh.indices.push_back(baseVertex + 0);
                    mesh.indices.push_back(baseVertex + 1);
                    mesh.indices.push_back(baseVertex + 2);
                    mesh.indices.push_back(baseVertex + 0);
                    mesh.indices.push_back(baseVertex + 2);
                    mesh.indices.push_back(baseVertex + 3);
                    atlasY += static_cast<uint32_t>(glyph.bitmapHeight) + aStats.paddingPx;
                }
            }
        }

        penX += static_cast<int64_t>(glyph.advancePx) + (plan.whole ? 0 : letterSpacingPx);
    }

    if (evictedAny) OnAtlasPageEvicted();

    if (penX <= 0) {
        return 0;
    }
    return penX > INT32_MAX ? INT32_MAX : static_cast<int>(penX);
}

int NovaRmlFontEngine::GetVersion(Rml::FontFaceHandle handle) {
    const FaceEntry* face = ResolveFaceConst(handle);
    return face != nullptr ? face->version : 0;
}

void NovaRmlFontEngine::ReleaseFontResources() {
    InvalidateLayoutCache();
    for (uint32_t i = 0; i < kMaxCachedParagraphLayouts; ++i) {
        m_layoutCache[i].text = String{};
        m_layoutCache[i].runs.Reset();
        m_layoutCache[i].clusters.Reset();
#if defined(_WIN32)
        ReleaseCachedDWriteLayout(m_layoutCache[i]);
#endif
    }
#if defined(_WIN32)
    ReleaseDirectWrite();
#endif
    for (uint32_t p = 0; p < kMaxAtlasPagesHardLimit; ++p) {
        m_pageTextures[p].Release();
        m_pageBridgeHandles[p] = 0u;
        m_pageTextureDirty[p] = true;
        m_pageUploadedGen[p] = 0u;
        m_pageUploaded[p] = false;
    }
    ReleaseColorPageResources();
}

void NovaRmlFontEngine::ReleaseColorPageResources() noexcept {
    for (uint32_t p = 0; p < kMaxColorAtlasPagesHardLimit; ++p) {
        if (m_colorPagePinnedGen[p] != 0u && m_atlas != nullptr) {
            m_atlas->UnpinColorPage(p, m_colorPagePinnedGen[p]);
        }
        m_colorPagePinnedGen[p] = 0u;
        m_colorPageTextures[p].Release();
        m_colorPageUploadedGen[p] = 0u;
        m_colorPageUploadedGlyphCount[p] = 0u;
        m_colorPageUploaded[p] = false;
        m_colorPageTextureDirty[p] = true;
    }
}

void NovaRmlFontEngine::PinUploadedColorPages() noexcept {
    if (m_atlas == nullptr) {
        return;
    }
    for (uint32_t p = 0; p < kMaxColorAtlasPagesHardLimit; ++p) {
        if (m_colorPageUploaded[p] && m_colorPagePinnedGen[p] == 0u) {
            const uint32_t gen = m_colorPageUploadedGen[p];
            if (gen != 0u && m_atlas->PinColorPage(p, gen)) {
                m_colorPagePinnedGen[p] = gen;
            }
        }
    }
}

void NovaRmlFontEngine::NotifyColorPagesSubmitted(rhi::SubmissionToken token, bool finalBatch) noexcept {
    if (m_atlas == nullptr) {
        for (uint32_t p = 0; p < kMaxColorAtlasPagesHardLimit; ++p) {
            m_colorPagePinnedGen[p] = 0u;
        }
        return;
    }
    for (uint32_t p = 0; p < kMaxColorAtlasPagesHardLimit; ++p) {
        const uint32_t pinnedGen = m_colorPagePinnedGen[p];
        if (pinnedGen == 0u) {
            continue;
        }
        if (token.IsValid()) {
            (void)m_atlas->NotifyColorPageSubmitted(p, pinnedGen, token);
        }
        if (finalBatch) {
            m_atlas->UnpinColorPage(p, pinnedGen);
            m_colorPagePinnedGen[p] = 0u;
        }
    }
}

void NovaRmlFontEngine::MarkColorPageTexturesDirty() noexcept {
    for (uint32_t p = 0; p < kMaxColorAtlasPagesHardLimit; ++p) {
        m_colorPageTextureDirty[p] = true;
        m_colorPageUploaded[p] = false;
    }
}

bool NovaRmlFontEngine::TakeWebFontChange() noexcept {
    const uint32_t curWebFontGen = GetWebFontLoadGeneration();
    if (curWebFontGen != m_lastWebFontGen) {
        HandleWebFontRegistered();
    }
    const bool changed = m_webFontChanged;
    m_webFontChanged = false;
    return changed;
}

void NovaRmlFontEngine::CheckPageVersions() noexcept {
    bool evicted = false;
    for (uint32_t p = 0; p < kMaxAtlasPagesHardLimit; ++p) {
        if (m_pageTextures[p] && m_atlas != nullptr && m_atlas->PageGeneration(p) != m_pageUploadedGen[p]) {
            evicted = true;
            break;
        }
    }
    if (!evicted && m_atlas != nullptr) {
        for (uint32_t p = 0; p < kMaxColorAtlasPagesHardLimit; ++p) {
            if (m_colorPageTextures[p] && m_atlas->ColorPageGeneration(p) != m_colorPageUploadedGen[p]) {
                evicted = true;
                break;
            }
        }
    }
    if (evicted) {
        OnAtlasPageEvicted();
    }
    (void)SyncDirtyPageTextures();
}

uint32_t NovaRmlFontEngine::SyncDirtyPageTextures() noexcept {
    if (m_atlas == nullptr || m_render == nullptr) {
        return 0u;
    }
    uint32_t syncedPages = 0u;
    for (uint32_t p = 0u; p < kMaxAtlasPagesHardLimit; ++p) {
        if (!m_pageUploaded[p] || m_pageBridgeHandles[p] == 0u) {
            continue;
        }
        const uint32_t curGen = m_atlas->PageGeneration(p);
        if (curGen != m_pageUploadedGen[p]) {
            continue;
        }
        if (m_atlas->HasRgbaDirtyRects(p) && SyncSinglePageDirtyRects(p)) {
            ++syncedPages;
        }
    }
    return syncedPages;
}

void NovaRmlFontEngine::OnAtlasPageEvicted() noexcept {
    bool evictedAny = false;
    for (uint32_t p = 0; p < kMaxAtlasPagesHardLimit; ++p) {
        if (m_atlas != nullptr && m_atlas->PageGeneration(p) != m_pageUploadedGen[p]) {
            m_pageTextures[p].Release();
            m_pageBridgeHandles[p] = 0u;
            m_pageTextureDirty[p] = true;
            m_pageUploaded[p] = false;
            evictedAny = true;
        }
    }
    for (uint32_t p = 0; p < kMaxColorAtlasPagesHardLimit; ++p) {
        if (m_atlas != nullptr && m_colorPageTextures[p] &&
            m_atlas->ColorPageGeneration(p) != m_colorPageUploadedGen[p]) {
            m_colorPageTextures[p].Release();
            m_colorPageTextureDirty[p] = true;
            m_colorPageUploaded[p] = false;
            m_colorPageUploadedGlyphCount[p] = 0u;
            evictedAny = true;
        }
    }
    if (evictedAny && m_render != nullptr) {
        m_render->NotifyExternalInvalidation(rhi::TextureHandle{}, UiBridgeTextureInvalidationReason::GlyphPageEvicted);
    }
    BumpAllFaceVersions();
}

void NovaRmlFontEngine::InvalidateLayoutCache() noexcept {
    ++m_layoutEpoch;
    if (m_layoutEpoch == 0u) {
        m_layoutEpoch = 1u;
    }
    for (uint32_t i = 0; i < kMaxCachedParagraphLayouts; ++i) {
        m_layoutCache[i].valid = false;
#if defined(_WIN32)
        ReleaseCachedDWriteLayout(m_layoutCache[i]);
#endif
    }
}

void NovaRmlFontEngine::BumpAllFaceVersions() noexcept {
    for (uint32_t i = 0; i < kMaxFontFaces; ++i) {
        if (m_faces[i].used) {
            ++m_faces[i].version;
        }
    }
    ++m_versionBumps;
    InvalidateLayoutCache();
}

Result<UiTextMetrics> NovaRmlFontEngine::MeasureDetailed(StringView utf8, int32_t pixelSize, float scale) noexcept {
    if (m_atlas == nullptr || m_rasterizer == nullptr) {
        return Result<UiTextMetrics>::Failure(MakeUiError(ErrorCode::InvalidState, "font engine not configured", 1));
    }
    const int32_t clampedSize =
        pixelSize <= 0 ? 20 : (pixelSize > static_cast<int32_t>(kMaxGlyphPixelSize) ? static_cast<int32_t>(kMaxGlyphPixelSize) : pixelSize);
    const float effectiveScale =
        (std::isfinite(scale) && scale >= 0.25f) ? (scale <= 4.0f ? scale : 4.0f) : 1.0f;
    const FontFaceMetrics fm = m_rasterizer->QueryFaceMetrics(
        StringView("NovaCJK"), static_cast<uint16_t>(clampedSize), 400u, effectiveScale);

    UiTextMetrics out{};
    out.lineHeightPx = RoundToInt32(fm.lineSpacing);
    out.ascentPx = RoundToInt32(fm.ascent);
    out.descentPx = RoundToInt32(fm.descent);
    out.actualFontId = fm.actualFontId;
    out.actualScale = fm.scale;

    const uint8_t* bytes = reinterpret_cast<const uint8_t*>(utf8.Data());
    const size_t len = utf8.Size();
    RunPlan plan{};
    size_t offset = 0u;
    int64_t widthAccum = 0;
    bool measuredRun = false;
    bool evictedAny = false;
    const uint32_t familyHash = HashStringView32(StringView("NovaCJK"));

    while (offset < len) {
        if (offset == plan.end) {
            plan = PlanRun(bytes, len, offset, Rml::Style::Direction::Auto);
            measuredRun = false;
        }
        const Utf8Decoded dec = DecodeUtf8(bytes, len, offset);
        uint32_t cp = 0xFFFDu;
        if (dec.error == Utf8Error::Ok) {
            cp = dec.codePoint;
            offset += dec.byteLength;
        } else {
            ++out.utf8Errors;
            offset += 1u;
        }
        ++out.codepointCount;
        if (IsZeroWidthWhitespace(cp)) {
            continue;
        }
        if (IsCjkCodepoint(cp)) {
            ++out.cjkCount;
        } else if (IsAsciiPrintable(cp)) {
            ++out.asciiCount;
        }

        if (measuredRun) continue;
        measuredRun = plan.whole;
        GlyphKey key;
        key.fontFamilyHash = familyHash;
        key.codepoint = cp;
        key.pixelSize = static_cast<uint16_t>(clampedSize);
        key.weight = 400u;
        key.scaleMilli = static_cast<uint16_t>(RoundToInt32(fm.scale * 1000.0f));
        key.style = 0u;
        key.fontVersion = m_fontKeyVersion;

        bool pageEvicted = false;
        AtlasGlyphEntry entry{};
        if (plan.whole) {
            const StringView runView(utf8.Data() + plan.start, plan.end - plan.start);
            if (ShouldTryColorRun(m_atlas, m_rasterizer, runView)) {
                uint32_t singleCp = 0u;
                const uint64_t missingBefore = m_atlas->Stats().missingCodepointCount;
                const uint64_t colorFullBefore = m_atlas->Stats().colorAtlasFullCount;
                if (!plan.rtl && TryDecodeSingleCodepoint(runView, singleCp)) {
                    GlyphKey singleKey = key;
                    singleKey.codepoint = singleCp;
                    entry = m_atlas->ResolveColorGlyph(singleKey, StringView("NovaCJK"), *m_rasterizer, &pageEvicted);
                } else {
                    entry = m_atlas->ResolveColorRun(key, StringView("NovaCJK"), *m_rasterizer, runView, plan.rtl,
                                                     &pageEvicted, 0);
                }
                if (entry.isPlaceholder && m_atlas->Stats().missingCodepointCount == missingBefore &&
                    m_atlas->Stats().colorAtlasFullCount > colorFullBefore) {
                    bool r8Evicted = false;
                    entry = m_atlas->ResolveRunImpl(key, StringView("NovaCJK"), *m_rasterizer, runView, plan.rtl,
                                                    &r8Evicted, 0, true);
                    pageEvicted = pageEvicted || r8Evicted;
                }
            } else {
                entry = m_atlas->ResolveRunImpl(key, StringView("NovaCJK"), *m_rasterizer, runView, plan.rtl,
                                                &pageEvicted, 0, true);
            }
        } else {
            entry = m_atlas->ResolveGlyph(key, StringView("NovaCJK"), *m_rasterizer, &pageEvicted);
        }
        if (pageEvicted) {
            evictedAny = true;
        }
        if (!entry.isPlaceholder && !entry.isColorGlyph && entry.bitmapWidth > 0 &&
            entry.pageIndex < kMaxAtlasPagesHardLimit) {
            out.pageMask |= 1u << entry.pageIndex;
        }
        widthAccum += static_cast<int64_t>(entry.advancePx);
        if (entry.isPlaceholder) {
            ++out.missingCount;
        }
    }
    if (widthAccum <= 0) {
        out.widthPx = 0;
    } else if (widthAccum > INT32_MAX) {
        out.widthPx = INT32_MAX;
    } else {
        out.widthPx = static_cast<int32_t>(widthAccum);
    }
    if (evictedAny) {
        OnAtlasPageEvicted();
    }
    return Result<UiTextMetrics>::Success(out);
}

namespace {

struct UiRawCluster {
    uint32_t startByte = 0u;
    uint32_t endByte = 0u;
    uint32_t baseCodePoint = 0u;
    float advancePx = 0.0f;
    bool isLineBreak = false;
    bool isZeroWidthControl = false;
    bool breakableAfter = false;
};

[[nodiscard]] bool IsScalarFastCluster(StringView clusterUtf8, uint32_t& outCp) noexcept {
    outCp = 0xFFFDu;
    if (clusterUtf8.IsEmpty()) {
        return false;
    }
    const uint8_t* bytes = reinterpret_cast<const uint8_t*>(clusterUtf8.Data());
    const Utf8Decoded dec = DecodeUtf8(bytes, clusterUtf8.Size(), 0u);
    if (dec.error != Utf8Error::Ok || dec.byteLength != clusterUtf8.Size()) {
        return false;
    }
    const uint32_t cp = dec.codePoint;
    outCp = cp;
    return cp < 0x300u || (cp >= 0x2010u && cp <= 0x2027u) || (cp >= 0x3000u && cp <= 0x3029u) ||
           (cp >= 0x3041u && cp <= 0x3098u) || (cp >= 0x309Bu && cp <= 0x30FFu) ||
           (cp >= 0x3400u && cp <= 0x4DBFu) || (cp >= 0x4E00u && cp <= 0x9FFFu) ||
           (cp >= 0xAC00u && cp <= 0xD7A3u) || (cp >= 0xF900u && cp <= 0xFAFFu) ||
           (cp >= 0xFF01u && cp <= 0xFF5Eu) || cp == 0x200Bu;
}

// UAX #29 extended grapheme cluster stepper (parity with engine/localization/complex_text.cpp).
// Gracefully advances 1 byte on malformed UTF-8 so callers can preserve hasUtf8Errors degradation.
[[nodiscard]] UiRawCluster StepUiGraphemeCluster(const uint8_t* bytes, uint32_t len, uint32_t startPos) noexcept {
    UiRawCluster rc{};
    rc.startByte = startPos;
    if (startPos >= len) {
        rc.endByte = len;
        return rc;
    }
    const Utf8Decoded first = DecodeUtf8(bytes, len, startPos);
    if (first.error != Utf8Error::Ok || first.byteLength == 0u) {
        rc.endByte = startPos + 1u;
        rc.baseCodePoint = 0xFFFDu;
        return rc;
    }
    uint32_t cursor = startPos + first.byteLength;
    uint32_t prevCp = first.codePoint;
    rc.baseCodePoint = prevCp;
    rc.isLineBreak = IsUiControlOrLineBreak(prevCp);
    rc.isZeroWidthControl = IsUiBidiControlCodePoint(prevCp) || IsUiWordJoinerCodePoint(prevCp) ||
                            IsZeroWidthWhitespace(prevCp);

    // GB3: CR x LF
    if (prevCp == 0x000Du) {
        if (cursor < len && bytes[cursor] == 0x0Au) {
            ++cursor;
        }
        rc.endByte = cursor;
        rc.isLineBreak = true;
        return rc;
    }
    // GB4: (Control | CR | LF) ÷
    if (rc.isLineBreak || IsUiGraphemeControl(prevCp)) {
        rc.endByte = cursor;
        return rc;
    }

    enum class Gb11State : uint8_t { None = 0, ExtPict = 1, ExtPictZwj = 2 };
    enum class Gb9cState : uint8_t { None = 0, Consonant = 1, ConsonantLinker = 2 };

    Gb11State gb11State = IsUiExtendedPictographic(prevCp) ? Gb11State::ExtPict : Gb11State::None;
    Gb9cState gb9cState = IsUiIndicConjunctConsonant(prevCp) ? Gb9cState::Consonant : Gb9cState::None;
    uint32_t riCount = IsUiRegionalIndicator(prevCp) ? 1u : 0u;

    while (cursor < len) {
        const Utf8Decoded next = DecodeUtf8(bytes, len, cursor);
        if (next.error != Utf8Error::Ok || next.byteLength == 0u) {
            break;
        }
        const uint32_t cp = next.codePoint;

        // GB5: ÷ (Control | CR | LF)
        if (IsUiControlOrLineBreak(cp) || IsUiGraphemeControl(cp)) {
            break;
        }

        bool join = false;
        // GB6, GB7, GB8: Hangul syllable sequences
        if (IsUiHangulL(prevCp) &&
            (IsUiHangulL(cp) || IsUiHangulV(cp) || IsUiHangulLV(cp) || IsUiHangulLVT(cp))) {
            join = true;
        } else if ((IsUiHangulLV(prevCp) || IsUiHangulV(prevCp)) && (IsUiHangulV(cp) || IsUiHangulT(cp))) {
            join = true;
        } else if ((IsUiHangulLVT(prevCp) || IsUiHangulT(prevCp)) && IsUiHangulT(cp)) {
            join = true;
        }
        // GB9: x (Extend | ZWJ)
        else if (IsUiGraphemeExtend(cp) || cp == 0x200Du) {
            join = true;
        }
        // GB9b: Prepend x
        else if (IsUiGraphemePrepend(prevCp)) {
            join = true;
        }
        // GB9c: Indic conjunct Consonant [Extend Linker]* Linker [Extend Linker]* x Consonant
        else if (gb9cState == Gb9cState::ConsonantLinker && IsUiIndicConjunctConsonant(cp)) {
            join = true;
        }
        // GB11: Extended_Pictographic Extend* ZWJ x Extended_Pictographic
        else if (gb11State == Gb11State::ExtPictZwj && IsUiExtendedPictographic(cp)) {
            join = true;
        }
        // GB12/GB13: Regional indicator pairs
        else if (IsUiRegionalIndicator(cp) && riCount == 1u && IsUiRegionalIndicator(prevCp)) {
            join = true;
        }

        if (!join) {
            break;
        }

        cursor += next.byteLength;
        rc.isZeroWidthControl = false;

        if (IsUiExtendedPictographic(cp)) {
            gb11State = Gb11State::ExtPict;
        } else if (cp == 0x200Du) {
            gb11State = (gb11State == Gb11State::ExtPict) ? Gb11State::ExtPictZwj : Gb11State::None;
        } else if (IsUiGraphemeExtend(cp)) {
            gb11State = (gb11State == Gb11State::ExtPict) ? Gb11State::ExtPict : Gb11State::None;
        } else {
            gb11State = Gb11State::None;
        }

        if (IsUiIndicConjunctConsonant(cp)) {
            gb9cState = Gb9cState::Consonant;
        } else if (IsUiIndicConjunctLinker(cp)) {
            gb9cState = (gb9cState != Gb9cState::None) ? Gb9cState::ConsonantLinker : Gb9cState::None;
        } else if (IsUiIndicConjunctExtend(cp)) {
            // Preserve GB9c state across InCB=Extend (combining marks, ZWNJ, ZWJ).
        } else {
            gb9cState = Gb9cState::None;
        }

        if (IsUiRegionalIndicator(cp)) {
            riCount = (riCount == 1u && IsUiRegionalIndicator(prevCp)) ? 2u : 1u;
        } else {
            riCount = 0u;
        }
        prevCp = cp;
    }

    rc.endByte = cursor;
    return rc;
}

[[nodiscard]] bool SegmentUiGraphemeClusters(StringView utf8, Array<UiRawCluster>& outClusters) noexcept {
    outClusters.Clear();
    if (utf8.IsEmpty() || utf8.Data() == nullptr) {
        return true;
    }
    const uint8_t* bytes = reinterpret_cast<const uint8_t*>(utf8.Data());
    const uint32_t len = static_cast<uint32_t>(utf8.Size());
    if (!outClusters.Reserve(len < 256u ? len : 256u)) {
        return false;
    }
    uint32_t pos = 0u;
    while (pos < len) {
        const UiRawCluster rc = StepUiGraphemeCluster(bytes, len, pos);
        if (outClusters.Size() >= outClusters.Capacity() &&
            !outClusters.Reserve(outClusters.Capacity() * 2u + 32u)) {
            return false;
        }
        if (!outClusters.TryPushBack(rc)) {
            return false;
        }
        pos = rc.endByte > pos ? rc.endByte : (pos + 1u);
    }
    return true;
}

// UAX #14 line-break opportunities (parity with engine/localization/complex_text.cpp ScanLineBreaksFromClusters).
void MarkUiLineBreakOpportunities(Array<UiRawCluster>& clusters) noexcept {
    const size_t count = clusters.Size();
    for (size_t i = 0u; i < count; ++i) {
        UiRawCluster& cur = clusters.Data()[i];
        cur.breakableAfter = false;
        if (cur.isLineBreak) {
            continue;
        }
        if (i + 1u >= count) {
            continue;
        }
        const UiRawCluster& next = clusters.Data()[i + 1u];
        if (next.isLineBreak) {
            continue;
        }
        const uint32_t cp = cur.baseCodePoint;
        const uint32_t nextCp = next.baseCodePoint;
        // LB11/LB12/LB12a: Never break before or after Word Joiner or no-break glue.
        if (IsUiWordJoinerCodePoint(cp) || IsUiWordJoinerCodePoint(nextCp)) {
            continue;
        }
        if (IsUiNoBreakGlueCodePoint(cp) || IsUiNoBreakGlueCodePoint(nextCp)) {
            continue;
        }
        if (IsUiBreakableWhitespaceCodePoint(cp)) {
            if (!IsUiBreakableWhitespaceCodePoint(nextCp)) {
                cur.breakableAfter = true;
            }
            continue;
        }
        if (IsUiHyphenBreakChar(cp) && !IsUiCjkNoBreakBefore(nextCp)) {
            cur.breakableAfter = true;
            continue;
        }
        const bool curCjk = IsUiCjkCodePoint(cp);
        const bool nextCjk = IsUiCjkCodePoint(nextCp);
        if ((curCjk || nextCjk) && !IsUiCjkNoBreakAfter(cp) && !IsUiCjkNoBreakBefore(nextCp) &&
            !IsUiBreakableWhitespaceCodePoint(nextCp)) {
            cur.breakableAfter = true;
        }
    }
}

[[nodiscard]] UiTextDirection DetectUiFirstStrongDirectionInRange(Span<const UiRawCluster> clusters,
                                                                  uint32_t startIndex, uint32_t endIndex) noexcept {
    uint32_t isolateDepth = 0u;
    for (uint32_t i = startIndex; i < endIndex; ++i) {
        const UiBidiClass cls = ClassifyUiBidi(clusters[i].baseCodePoint);
        if (IsUiExplicitIsolateOpen(cls)) {
            ++isolateDepth;
            continue;
        }
        if (cls == UiBidiClass::PDI) {
            if (isolateDepth == 0u) {
                break;
            }
            --isolateDepth;
            continue;
        }
        if (isolateDepth != 0u) {
            continue;
        }
        if (cls == UiBidiClass::L) {
            return UiTextDirection::Ltr;
        }
        if (IsUiStrongRtlClass(cls)) {
            return UiTextDirection::Rtl;
        }
    }
    return UiTextDirection::Ltr;
}

// UAX #9 BiDi level resolution (parity with engine/localization/complex_text.cpp ResolveBidiLevels).
[[nodiscard]] bool ResolveUiBidiLevels(Span<const UiRawCluster> clusters, bool baseRtl, AllocatorContext allocator,
                                       Array<uint8_t>& outLevels) noexcept {
    outLevels.Clear();
    const size_t count = clusters.Size();
    if (count == 0u) {
        return true;
    }
    if (!outLevels.Reserve(count)) {
        return false;
    }
    Array<UiBidiClass> types(allocator);
    if (!types.Reserve(count)) {
        return false;
    }

    const uint8_t paragraphLevel = baseRtl ? 1u : 0u;
    struct StatusEntry {
        uint8_t level = 0u;
        uint8_t overrideDir = 0u;
        bool isolate = false;
    };
    FixedArray<StatusEntry, kUiMaxBidiDepth + 2u> stack{};
    uint32_t stackTop = 0u;
    stack[0] = StatusEntry{paragraphLevel, 0u, false};
    uint32_t overflowIsolateCount = 0u;
    uint32_t overflowEmbeddingCount = 0u;
    uint32_t validIsolateCount = 0u;

    // Pass 1: Explicit embeddings, overrides, and isolates (UAX #9 X1..X8).
    for (size_t i = 0u; i < count; ++i) {
        const UiBidiClass raw = clusters[i].isLineBreak ? UiBidiClass::B : ClassifyUiBidi(clusters[i].baseCodePoint);
        uint8_t level = stack[stackTop].level;
        UiBidiClass effective = raw;

        if (raw == UiBidiClass::B) {
            stackTop = 0u;
            stack[0] = StatusEntry{paragraphLevel, 0u, false};
            overflowIsolateCount = 0u;
            overflowEmbeddingCount = 0u;
            validIsolateCount = 0u;
            level = paragraphLevel;
            effective = UiBidiClass::B;
        } else if (raw == UiBidiClass::LRE || raw == UiBidiClass::RLE || raw == UiBidiClass::LRO ||
                   raw == UiBidiClass::RLO) {
            const bool rtl = (raw == UiBidiClass::RLE || raw == UiBidiClass::RLO);
            const uint8_t nextLevel = rtl ? LeastUiGreaterOdd(level) : LeastUiGreaterEven(level);
            if (nextLevel <= kUiMaxBidiDepth && overflowIsolateCount == 0u && overflowEmbeddingCount == 0u) {
                ++stackTop;
                const uint8_t overrideDir = (raw == UiBidiClass::LRO) ? 1u : (raw == UiBidiClass::RLO ? 2u : 0u);
                stack[stackTop] = StatusEntry{nextLevel, overrideDir, false};
                level = nextLevel;
            } else if (overflowIsolateCount == 0u) {
                ++overflowEmbeddingCount;
            }
            effective = UiBidiClass::ON;
        } else if (IsUiExplicitIsolateOpen(raw)) {
            if (stack[stackTop].overrideDir == 1u) {
                effective = UiBidiClass::L;
            } else if (stack[stackTop].overrideDir == 2u) {
                effective = UiBidiClass::R;
            } else {
                effective = UiBidiClass::ON;
            }
            bool rtl = (raw == UiBidiClass::RLI);
            if (raw == UiBidiClass::FSI) {
                rtl = DetectUiFirstStrongDirectionInRange(clusters, static_cast<uint32_t>(i + 1u),
                                                          static_cast<uint32_t>(count)) == UiTextDirection::Rtl;
            }
            const uint8_t nextLevel = rtl ? LeastUiGreaterOdd(level) : LeastUiGreaterEven(level);
            if (nextLevel <= kUiMaxBidiDepth && overflowIsolateCount == 0u && overflowEmbeddingCount == 0u) {
                ++validIsolateCount;
                ++stackTop;
                stack[stackTop] = StatusEntry{nextLevel, 0u, true};
            } else {
                ++overflowIsolateCount;
            }
        } else if (raw == UiBidiClass::PDI) {
            if (overflowIsolateCount > 0u) {
                --overflowIsolateCount;
            } else if (validIsolateCount > 0u) {
                overflowEmbeddingCount = 0u;
                while (stackTop > 0u && !stack[stackTop].isolate) {
                    --stackTop;
                }
                if (stackTop > 0u) {
                    --stackTop;
                }
                --validIsolateCount;
            }
            level = stack[stackTop].level;
            effective = stack[stackTop].overrideDir == 1u
                            ? UiBidiClass::L
                            : (stack[stackTop].overrideDir == 2u ? UiBidiClass::R : UiBidiClass::ON);
        } else if (raw == UiBidiClass::PDF) {
            if (overflowIsolateCount == 0u) {
                if (overflowEmbeddingCount > 0u) {
                    --overflowEmbeddingCount;
                } else if (stackTop > 0u && !stack[stackTop].isolate) {
                    --stackTop;
                }
            }
            level = stack[stackTop].level;
            effective = UiBidiClass::ON;
        } else {
            if (stack[stackTop].overrideDir == 1u) {
                effective = UiBidiClass::L;
            } else if (stack[stackTop].overrideDir == 2u) {
                effective = UiBidiClass::R;
            }
        }

        if (!outLevels.TryPushBack(level) || !types.TryPushBack(effective)) {
            outLevels.Clear();
            return false;
        }
    }

    // Pass 2: Weak & Neutral resolution per contiguous embedding-level run (W2..W7, N1..N2, I1..I2).
    size_t runStart = 0u;
    while (runStart < count) {
        if (types[runStart] == UiBidiClass::B) {
            ++runStart;
            continue;
        }
        const uint8_t runLevel = outLevels[runStart];
        const UiBidiClass embedDir = (runLevel & 1u) != 0u ? UiBidiClass::R : UiBidiClass::L;
        size_t runEnd = runStart + 1u;
        while (runEnd < count && outLevels[runEnd] == runLevel && types[runEnd] != UiBidiClass::B) {
            ++runEnd;
        }

        // W2/W3: Convert EN to AN after AL; convert AL to R.
        UiBidiClass prevStrong = embedDir;
        for (size_t i = runStart; i < runEnd; ++i) {
            if (types[i] == UiBidiClass::L || types[i] == UiBidiClass::R || types[i] == UiBidiClass::AL) {
                prevStrong = types[i];
            } else if (types[i] == UiBidiClass::EN && prevStrong == UiBidiClass::AL) {
                types[i] = UiBidiClass::AN;
            }
        }
        for (size_t i = runStart; i < runEnd; ++i) {
            if (types[i] == UiBidiClass::AL) {
                types[i] = UiBidiClass::R;
            }
        }

        // W4: Single ES between EN/EN; single CS between same numeric types.
        for (size_t i = runStart + 1u; i + 1u < runEnd; ++i) {
            if (types[i] == UiBidiClass::ES && types[i - 1u] == UiBidiClass::EN && types[i + 1u] == UiBidiClass::EN) {
                types[i] = UiBidiClass::EN;
            } else if (types[i] == UiBidiClass::CS &&
                       ((types[i - 1u] == UiBidiClass::EN && types[i + 1u] == UiBidiClass::EN) ||
                        (types[i - 1u] == UiBidiClass::AN && types[i + 1u] == UiBidiClass::AN))) {
                types[i] = types[i - 1u];
            }
        }

        // W5: ET adjacent to EN becomes EN.
        for (size_t i = runStart; i < runEnd; ++i) {
            if (types[i] != UiBidiClass::ET) {
                continue;
            }
            size_t etEnd = i + 1u;
            while (etEnd < runEnd && types[etEnd] == UiBidiClass::ET) {
                ++etEnd;
            }
            const bool prevEn = i > runStart && types[i - 1u] == UiBidiClass::EN;
            const bool nextEn = etEnd < runEnd && types[etEnd] == UiBidiClass::EN;
            if (prevEn || nextEn) {
                for (size_t j = i; j < etEnd; ++j) {
                    types[j] = UiBidiClass::EN;
                }
            }
            i = etEnd - 1u;
        }

        // W6: Remaining ES/ET/CS become ON.
        for (size_t i = runStart; i < runEnd; ++i) {
            if (types[i] == UiBidiClass::ES || types[i] == UiBidiClass::ET || types[i] == UiBidiClass::CS) {
                types[i] = UiBidiClass::ON;
            }
        }

        // W7: EN after strong L becomes L.
        prevStrong = embedDir;
        for (size_t i = runStart; i < runEnd; ++i) {
            if (types[i] == UiBidiClass::L || types[i] == UiBidiClass::R) {
                prevStrong = types[i];
            } else if (types[i] == UiBidiClass::EN && prevStrong == UiBidiClass::L) {
                types[i] = UiBidiClass::L;
            }
        }

        // N1/N2: Resolve neutrals (WS / ON) with EN/AN counting as R for N1.
        for (size_t i = runStart; i < runEnd; ++i) {
            if (types[i] != UiBidiClass::WS && types[i] != UiBidiClass::ON) {
                continue;
            }
            size_t nEnd = i + 1u;
            while (nEnd < runEnd && (types[nEnd] == UiBidiClass::WS || types[nEnd] == UiBidiClass::ON)) {
                ++nEnd;
            }
            UiBidiClass leftDir = embedDir;
            if (i > runStart) {
                const UiBidiClass p = types[i - 1u];
                leftDir = (p == UiBidiClass::L) ? UiBidiClass::L : UiBidiClass::R;
            }
            UiBidiClass rightDir = embedDir;
            if (nEnd < runEnd) {
                const UiBidiClass n = types[nEnd];
                rightDir = (n == UiBidiClass::L) ? UiBidiClass::L : UiBidiClass::R;
            }
            const UiBidiClass resolved = (leftDir == rightDir) ? leftDir : embedDir;
            for (size_t j = i; j < nEnd; ++j) {
                types[j] = resolved;
            }
            i = nEnd - 1u;
        }

        // I1/I2: Resolve implicit levels.
        for (size_t i = runStart; i < runEnd; ++i) {
            if ((runLevel & 1u) == 0u) {
                if (types[i] == UiBidiClass::R) {
                    outLevels[i] = static_cast<uint8_t>(runLevel + 1u);
                } else if (types[i] == UiBidiClass::AN || types[i] == UiBidiClass::EN) {
                    outLevels[i] = static_cast<uint8_t>(runLevel + 2u);
                }
            } else {
                if (types[i] == UiBidiClass::L || types[i] == UiBidiClass::EN || types[i] == UiBidiClass::AN) {
                    outLevels[i] = static_cast<uint8_t>(runLevel + 1u);
                }
            }
        }

        runStart = runEnd;
    }
    return true;
}

// UAX #9 L1 + L2 visual reordering for one line slice [startCluster .. startCluster + count).
// Outputs local logical indices [0..count) in visual left-to-right order and L1-synced logical levels.
[[nodiscard]] bool OrderUiVisualClusters(Span<const uint8_t> levels, Span<const UiRawCluster> clusters,
                                         size_t startCluster, size_t count, bool baseRtl, AllocatorContext allocator,
                                         Array<uint32_t>& outVisualToLocal, Array<uint8_t>& outLocalLevels) noexcept {
    outVisualToLocal.Clear();
    outLocalLevels.Clear();
    if (count == 0u) {
        return true;
    }
    if (!outVisualToLocal.Reserve(count) || !outLocalLevels.Reserve(count)) {
        return false;
    }
    Array<uint8_t> workLevels(allocator);
    if (!workLevels.Reserve(count)) {
        return false;
    }
    const uint8_t paragraphLevel = baseRtl ? 1u : 0u;
    for (size_t i = 0u; i < count; ++i) {
        const uint8_t lv = levels[startCluster + i];
        if (!outVisualToLocal.TryPushBack(static_cast<uint32_t>(i)) || !outLocalLevels.TryPushBack(lv) ||
            !workLevels.TryPushBack(lv)) {
            return false;
        }
    }

    // UAX #9 L1: Reset trailing WS / B / explicit format controls to paragraphLevel (preserving CS like NBSP/NNBSP).
    for (size_t i = count; i > 0u; --i) {
        const UiRawCluster& cl = clusters[startCluster + i - 1u];
        const UiBidiClass cls = ClassifyUiBidi(cl.baseCodePoint);
        if (cl.isLineBreak || cls == UiBidiClass::WS || IsUiExplicitBidiFormat(cls)) {
            outLocalLevels.Data()[i - 1u] = paragraphLevel;
            workLevels.Data()[i - 1u] = paragraphLevel;
        } else {
            break;
        }
    }

    // UAX #9 L2: Reverse contiguous spans from maxLevel down to minOddLevel.
    uint8_t maxLevel = 0u;
    uint8_t minOddLevel = 255u;
    for (size_t i = 0u; i < count; ++i) {
        const uint8_t lv = workLevels.Data()[i];
        if (lv > maxLevel) {
            maxLevel = lv;
        }
        if ((lv & 1u) != 0u && lv < minOddLevel) {
            minOddLevel = lv;
        }
    }
    if (minOddLevel <= maxLevel) {
        for (uint32_t lv = maxLevel; lv >= minOddLevel; --lv) {
            size_t i = 0u;
            while (i < count) {
                if (workLevels.Data()[i] < lv) {
                    ++i;
                    continue;
                }
                size_t end = i + 1u;
                while (end < count && workLevels.Data()[end] >= lv) {
                    ++end;
                }
                size_t left = i;
                size_t right = end - 1u;
                while (left < right) {
                    const uint32_t tmpIdx = outVisualToLocal.Data()[left];
                    outVisualToLocal.Data()[left] = outVisualToLocal.Data()[right];
                    outVisualToLocal.Data()[right] = tmpIdx;
                    const uint8_t tmpLv = workLevels.Data()[left];
                    workLevels.Data()[left] = workLevels.Data()[right];
                    workLevels.Data()[right] = tmpLv;
                    ++left;
                    --right;
                }
                i = end;
            }
            if (lv == 0u) {
                break;
            }
        }
    }
    return true;
}

[[nodiscard]] bool CopyLayoutToOutput(const Array<UiTextRunInfo>& srcRuns,
                                      const Array<UiTextClusterInfo>& srcClusters, AllocatorContext allocator,
                                      UiTextParagraphLayout& outLayout) noexcept {
    outLayout.runs = Array<UiTextRunInfo>(allocator);
    outLayout.clusters = Array<UiTextClusterInfo>(allocator);
    if (srcRuns.Size() > 0u) {
        if (!outLayout.runs.Reserve(srcRuns.Size())) {
            return false;
        }
        for (size_t i = 0u; i < srcRuns.Size(); ++i) {
            if (!outLayout.runs.TryPushBack(srcRuns.Data()[i])) {
                return false;
            }
        }
    }
    if (srcClusters.Size() > 0u) {
        if (!outLayout.clusters.Reserve(srcClusters.Size())) {
            return false;
        }
        for (size_t i = 0u; i < srcClusters.Size(); ++i) {
            if (!outLayout.clusters.TryPushBack(srcClusters.Data()[i])) {
                return false;
            }
        }
    }
    return true;
}

} // namespace

Result<void> NovaRmlFontEngine::QueryParagraphLayout(StringView utf8, const UiTextLayoutRequest& request,
                                                     AllocatorContext allocator,
                                                     UiTextParagraphLayout& outLayout) noexcept {
    if (m_atlas == nullptr || m_rasterizer == nullptr) {
        return Result<void>::Failure(MakeUiError(ErrorCode::InvalidState, "font engine not configured", 1));
    }
    if (!allocator.IsValid()) {
        return Result<void>::Failure(MakeUiError(ErrorCode::InvalidArgument, "invalid paragraph layout allocator", 2));
    }
    if (utf8.Size() > static_cast<size_t>(UINT32_MAX)) {
        return Result<void>::Failure(MakeUiError(ErrorCode::InvalidArgument, "paragraph text exceeds 32-bit length", 3));
    }
    if (request.maxWidthPx != 0.0f && !std::isfinite(request.maxWidthPx)) {
        return Result<void>::Failure(MakeUiError(ErrorCode::InvalidArgument, "non-finite maxWidthPx", 4));
    }

    const StringView family = request.family.IsEmpty() ? StringView("NovaCJK") : request.family;
    const uint32_t familyHash = HashStringView32(family);
    const int32_t clampedSize =
        request.pixelSize <= 0
            ? 20
            : (request.pixelSize > static_cast<int32_t>(kMaxGlyphPixelSize)
                   ? static_cast<int32_t>(kMaxGlyphPixelSize)
                   : request.pixelSize);
    const float effectiveScale =
        (std::isfinite(request.scale) && request.scale >= 0.25f)
            ? (request.scale <= 4.0f ? request.scale : 4.0f)
            : 1.0f;
    const uint16_t scaleMilli = static_cast<uint16_t>(RoundToInt32(effectiveScale * 1000.0f));
    const float maxWidth = request.maxWidthPx > 0.0f ? request.maxWidthPx : 0.0f;
    const int32_t maxWidthMilli = RoundToInt32(maxWidth * 1000.0f);
    const uint32_t faceVersion = static_cast<uint32_t>(PrimaryFontVersion(clampedSize));
    const uint64_t textHash = utf8.IsEmpty() ? UINT64_C(0x50415241)
                                             : Hash64(utf8.Data(), utf8.Size(), UINT64_C(0x50415241));

    // Check bounded cached paragraph layouts first.
    for (uint32_t i = 0u; i < kMaxCachedParagraphLayouts; ++i) {
        CachedParagraphLayout& entry = m_layoutCache[i];
        if (entry.valid && entry.layoutEpoch == m_layoutEpoch && entry.fontVersion == faceVersion &&
            entry.familyHash == familyHash && entry.pixelSize == clampedSize && entry.scaleMilli == scaleMilli &&
            entry.maxWidthMilli == maxWidthMilli && entry.requestedDirection == request.direction &&
            entry.textHash == textHash && entry.text.View() == utf8) {
            entry.lastUseSeq = ++m_layoutCacheSeq;
            outLayout.layoutEpoch = entry.layoutEpoch;
            outLayout.fontVersion = entry.fontVersion;
            outLayout.textLengthBytes = static_cast<uint32_t>(utf8.Size());
            outLayout.lineCount = entry.lineCount;
            outLayout.totalWidthPx = entry.totalWidthPx;
            outLayout.totalHeightPx = entry.totalHeightPx;
            outLayout.lineHeightPx = entry.lineHeightPx;
            outLayout.ascentPx = entry.ascentPx;
            outLayout.descentPx = entry.descentPx;
            outLayout.resolvedDirection = entry.resolvedDirection;
            outLayout.source = entry.source;
            outLayout.certifiedShaping = false;
            outLayout.webCanvasClusterApiAvailable = entry.webCanvasClusterApiAvailable;
            outLayout.usedWebCanvasFallback = entry.usedWebCanvasFallback;
            outLayout.fromCache = true;
            outLayout.hasMissingGlyphs = entry.hasMissingGlyphs;
            outLayout.hasUtf8Errors = entry.hasUtf8Errors;
            if (!CopyLayoutToOutput(entry.runs, entry.clusters, allocator, outLayout)) {
                return Result<void>::Failure(MakeUiError(ErrorCode::OutOfMemory, "layout cache copy OOM", 5));
            }
            return Result<void>::Success();
        }
    }

    const FontFaceMetrics fm =
        m_rasterizer->QueryFaceMetrics(family, static_cast<uint16_t>(clampedSize), 400u, effectiveScale);
    const float lineHeightPx = fm.lineSpacing > 0.0f ? fm.lineSpacing : static_cast<float>(clampedSize) * 1.2f;
    const float ascentPx = fm.ascent > 0.0f ? fm.ascent : static_cast<float>(clampedSize) * 0.8f;
    const float descentPx = fm.descent >= 0.0f ? fm.descent : static_cast<float>(clampedSize) * 0.2f;

    // Resolve paragraph base direction via UAX #9 first-strong (isolate-aware; excludes Arabic-Indic digits & marks).
    const bool baseRtl = (ResolveUiParagraphDirection(utf8, request.direction) == UiTextDirection::Rtl);

    const bool hasUtf8Errors = !utf8.IsEmpty() && !ValidateUtf8(utf8.Data(), utf8.Size()).IsValid();
#if defined(_WIN32)
    void* builtDWriteLayout = nullptr;
    uint32_t builtDWriteUtf16Length = 0u;
    Array<DWriteUnitEntry> builtDWriteUnits(m_allocator);
    Array<DWriteLineEntry> builtDWriteLines(m_allocator);
    bool builtViaDirectWrite = false;
    if (!utf8.IsEmpty() && !hasUtf8Errors && utf8.Size() <= 65536u &&
        m_rasterizer->BackendKind() == GlyphRasterizerBackend::WindowsDirectWrite) {
        builtViaDirectWrite = TryBuildDirectWriteParagraphLayout(
            utf8, family, clampedSize, effectiveScale, maxWidth, baseRtl, allocator, outLayout, builtDWriteLayout,
            builtDWriteUtf16Length, builtDWriteUnits, builtDWriteLines);
    }
    if (!builtViaDirectWrite) {
#endif
    bool hasMissingGlyphs = false;
    bool evictedAny = false;
    bool webHostAvailable = false;
    bool webHasIndexFromOffset = false;
    bool webHasTextClusters = false;
    bool webHasSelectionRects = false;
    const bool isWebRasterizer = (m_rasterizer->BackendKind() == GlyphRasterizerBackend::WebCanvasAdapter);
    if (isWebRasterizer) {
        QueryWebCanvasTextMetricsCaps(webHostAvailable, webHasIndexFromOffset, webHasTextClusters,
                                      webHasSelectionRects);
    }
    bool anyWebNativeClusterApi = false;
    bool anyWebFallback = false;

    Array<UiTextClusterInfo> clusters(allocator);
    Array<UiTextRunInfo> runs(allocator);
    if (!clusters.Reserve(utf8.Size() < 256u ? utf8.Size() + 1u : 256u) || !runs.Reserve(16u)) {
        return Result<void>::Failure(MakeUiError(ErrorCode::OutOfMemory, "paragraph layout array reserve OOM", 6));
    }

    // 1. Segment the entire paragraph into UAX #29 extended grapheme clusters.
    Array<UiRawCluster> rawClusters(allocator);
    if (!SegmentUiGraphemeClusters(utf8, rawClusters)) {
        return Result<void>::Failure(MakeUiError(ErrorCode::OutOfMemory, "cluster buffer OOM", 7));
    }

    // 2. Resolve UAX #9 BiDi levels across the paragraph (with BidiClass::B isolation across hard breaks).
    Array<uint8_t> bidiLevels(allocator);
    if (!ResolveUiBidiLevels(rawClusters.AsSpan(), baseRtl, allocator, bidiLevels)) {
        return Result<void>::Failure(MakeUiError(ErrorCode::OutOfMemory, "bidi levels OOM", 8));
    }

    // 3. Measure cluster advances per hard line (WebCanvas TextMetrics when attached, else atlas metrics).
    Array<uint32_t> webEnds(allocator);
    Array<float> webLeading(allocator);
    Array<float> webTrailing(allocator);
    for (size_t segStart = 0u; segStart < rawClusters.Size();) {
        if (rawClusters.Data()[segStart].isLineBreak) {
            rawClusters.Data()[segStart].advancePx = 0.0f;
            ++segStart;
            continue;
        }
        size_t segEnd = segStart;
        while (segEnd < rawClusters.Size() && !rawClusters.Data()[segEnd].isLineBreak) {
            ++segEnd;
        }
        const uint32_t lineStartByte = rawClusters.Data()[segStart].startByte;
        const uint32_t lineEndByte = rawClusters.Data()[segEnd - 1u].endByte;
        const StringView lineSlice(utf8.Data() + lineStartByte, lineEndByte - lineStartByte);
        const size_t segCount = segEnd - segStart;

        bool measuredViaWeb = false;
        if (isWebRasterizer && webHostAvailable && segCount > 0u && lineSlice.Size() <= 4096u && !hasUtf8Errors) {
            webEnds.Clear();
            webLeading.Clear();
            webTrailing.Clear();
            if (webEnds.Reserve(segCount) && webLeading.Reserve(segCount) && webTrailing.Reserve(segCount)) {
                for (size_t k = 0u; k < segCount; ++k) {
                    (void)webEnds.TryPushBack(rawClusters.Data()[segStart + k].endByte - lineStartByte);
                    (void)webLeading.TryPushBack(0.0f);
                    (void)webTrailing.TryPushBack(0.0f);
                }
                bool usedNative = false;
                if (MeasureWebCanvasLineClusters(family, static_cast<uint16_t>(clampedSize), 400u, 0u, fm.scale,
                                                 baseRtl, lineSlice, webEnds.AsSpan(), webLeading.AsSpan(),
                                                 webTrailing.AsSpan(), usedNative)) {
                    measuredViaWeb = true;
                    if (usedNative) {
                        anyWebNativeClusterApi = true;
                    } else {
                        anyWebFallback = true;
                    }
                    for (size_t k = 0u; k < segCount; ++k) {
                        UiRawCluster& rc = rawClusters.Data()[segStart + k];
                        rc.advancePx = rc.isZeroWidthControl
                                           ? 0.0f
                                           : fabsf(webTrailing.Data()[k] - webLeading.Data()[k]);
                    }
                }
            }
        }

        if (!measuredViaWeb) {
            for (size_t i = segStart; i < segEnd; ++i) {
                UiRawCluster& rc = rawClusters.Data()[i];
                if (rc.isZeroWidthControl) {
                    rc.advancePx = 0.0f;
                    continue;
                }
                const StringView cView(utf8.Data() + rc.startByte, rc.endByte - rc.startByte);
                uint32_t scalarCp = 0xFFFDu;
                const bool scalar = IsScalarFastCluster(cView, scalarCp);
                if (scalar && IsZeroWidthWhitespace(scalarCp)) {
                    rc.advancePx = 0.0f;
                    continue;
                }
                GlyphKey key{};
                key.fontFamilyHash = familyHash;
                key.codepoint = scalar ? scalarCp : 0xFFFCu;
                key.pixelSize = static_cast<uint16_t>(clampedSize);
                key.weight = 400u;
                key.scaleMilli = static_cast<uint16_t>(RoundToInt32(fm.scale * 1000.0f));
                key.style = 0u;
                key.fontVersion = m_fontKeyVersion;
                bool pageEvicted = false;
                AtlasGlyphEntry entry{};
                if (!scalar && m_rasterizer->SupportsTextRuns()) {
                    const bool clusterRtl = (bidiLevels.Data()[i] & 1u) != 0u;
                    entry = m_atlas->ResolveRunImpl(key, family, *m_rasterizer, cView, clusterRtl, &pageEvicted, 0,
                                                    true, false);
                } else {
                    const uint8_t* cb = reinterpret_cast<const uint8_t*>(cView.Data());
                    const Utf8Decoded dec = DecodeUtf8(cb, cView.Size(), 0u);
                    key.codepoint = (dec.error == Utf8Error::Ok) ? dec.codePoint : 0xFFFDu;
                    entry = m_atlas->ResolveImpl(key, family, *m_rasterizer, &pageEvicted, {}, false, 0, false, false);
                }
                if (pageEvicted) {
                    evictedAny = true;
                }
                if (entry.isPlaceholder) {
                    hasMissingGlyphs = true;
                }
                rc.advancePx = entry.advancePx > 0 ? static_cast<float>(entry.advancePx) : 0.0f;
            }
        }
        segStart = segEnd;
    }

    // 4. Mark UAX #14 line-break opportunities (respecting NBSP/NNBSP/WJ glue & CJK kinsoku).
    MarkUiLineBreakOpportunities(rawClusters);

    Array<uint32_t> lineVisualOrder(allocator);
    Array<uint8_t> lineFinalLevels(allocator);
    uint32_t currentLineIndex = 0u;
    float maxObservedLineWidth = 0.0f;
    const uint8_t baseLevel = baseRtl ? 1u : 0u;

    auto finalizeVisualLine = [&](size_t lineClusterStart, size_t count, bool hasTrailingBreak,
                                  const UiRawCluster* breakCluster) noexcept -> bool {
        const float lineY = static_cast<float>(currentLineIndex) * lineHeightPx;
        if (count == 0u) {
            if (hasTrailingBreak && breakCluster != nullptr) {
                UiTextClusterInfo brk{};
                brk.logicalStartByte = breakCluster->startByte;
                brk.logicalEndByte = breakCluster->endByte;
                brk.lineIndex = currentLineIndex;
                brk.visualOrder = 0u;
                brk.bidiLevel = baseLevel;
                brk.isRtl = baseRtl;
                brk.isLineBreak = true;
                brk.leadingX = 0.0f;
                brk.trailingX = 0.0f;
                brk.minX = 0.0f;
                brk.maxX = 0.0f;
                brk.y = lineY;
                brk.height = lineHeightPx;
                if (clusters.Size() >= clusters.Capacity() &&
                    !clusters.Reserve(clusters.Capacity() * 2u + 16u)) {
                    return false;
                }
                if (!clusters.TryPushBack(brk)) {
                    return false;
                }
            }
            return true;
        }

        if (!OrderUiVisualClusters(bidiLevels.AsSpan(), rawClusters.AsSpan(), lineClusterStart, count, baseRtl,
                                   allocator, lineVisualOrder, lineFinalLevels)) {
            return false;
        }

        const uint32_t clusterBaseIdx = static_cast<uint32_t>(clusters.Size());
        if (clusters.Size() + count + (hasTrailingBreak ? 1u : 0u) > clusters.Capacity()) {
            if (!clusters.Reserve(clusters.Size() + count + 16u)) {
                return false;
            }
        }
        for (size_t i = 0u; i < count; ++i) {
            const UiRawCluster& rc = rawClusters.Data()[lineClusterStart + i];
            UiTextClusterInfo ci{};
            ci.logicalStartByte = rc.startByte;
            ci.logicalEndByte = rc.endByte;
            ci.lineIndex = currentLineIndex;
            ci.bidiLevel = lineFinalLevels.Data()[i];
            ci.isRtl = (ci.bidiLevel & 1u) != 0u;
            ci.y = lineY;
            ci.height = lineHeightPx;
            if (!clusters.TryPushBack(ci)) {
                return false;
            }
        }

        // Lay out clusters in UAX #9 L2 visual left-to-right order and group contiguous runs.
        const size_t lineRunsStart = runs.Size();
        float penX = 0.0f;
        bool hasOpenRun = false;
        UiTextRunInfo currentRun{};
        uint32_t runMinLocal = 0u;
        uint32_t runMaxLocal = 0u;
        uint32_t nextRunVisualOrder = 0u;

        auto flushRun = [&]() noexcept -> bool {
            if (!hasOpenRun) {
                return true;
            }
            currentRun.clusterStart = clusterBaseIdx + runMinLocal;
            currentRun.clusterCount = (runMaxLocal - runMinLocal) + 1u;
            currentRun.logicalStartByte = clusters.Data()[currentRun.clusterStart].logicalStartByte;
            currentRun.logicalEndByte =
                clusters.Data()[currentRun.clusterStart + currentRun.clusterCount - 1u].logicalEndByte;
            if (runs.Size() >= runs.Capacity() && !runs.Reserve(runs.Capacity() * 2u + 8u)) {
                return false;
            }
            if (!runs.TryPushBack(currentRun)) {
                return false;
            }
            ++nextRunVisualOrder;
            hasOpenRun = false;
            return true;
        };

        for (size_t v = 0u; v < count; ++v) {
            const uint32_t li = lineVisualOrder.Data()[v];
            UiTextClusterInfo& ci = clusters.Data()[clusterBaseIdx + li];
            const float adv = rawClusters.Data()[lineClusterStart + li].advancePx;
            const float startX = penX;
            const float endX = penX + adv;
            ci.visualOrder = static_cast<uint32_t>(v);
            ci.minX = startX;
            ci.maxX = endX;
            if (ci.isRtl) {
                ci.leadingX = endX;
                ci.trailingX = startX;
            } else {
                ci.leadingX = startX;
                ci.trailingX = endX;
            }
            penX = endX;

            const bool canMerge =
                hasOpenRun && ci.bidiLevel == currentRun.bidiLevel &&
                ((!ci.isRtl && li == runMaxLocal + 1u) || (ci.isRtl && runMinLocal > 0u && li == runMinLocal - 1u));
            if (canMerge) {
                if (li < runMinLocal) runMinLocal = li;
                if (li > runMaxLocal) runMaxLocal = li;
                currentRun.width = endX - currentRun.x;
            } else {
                if (!flushRun()) {
                    return false;
                }
                currentRun = UiTextRunInfo{};
                currentRun.lineIndex = currentLineIndex;
                currentRun.visualOrder = nextRunVisualOrder;
                currentRun.bidiLevel = ci.bidiLevel;
                currentRun.isRtl = ci.isRtl;
                currentRun.x = startX;
                currentRun.y = lineY;
                currentRun.width = adv;
                currentRun.height = lineHeightPx;
                runMinLocal = li;
                runMaxLocal = li;
                hasOpenRun = true;
            }
        }
        if (!flushRun()) {
            return false;
        }
        if (penX > maxObservedLineWidth) {
            maxObservedLineWidth = penX;
        }

        // Sort this line's emitted runs into logicalStartByte order while preserving visualOrder.
        for (size_t i = lineRunsStart + 1u; i < runs.Size(); ++i) {
            const UiTextRunInfo keyRun = runs.Data()[i];
            size_t j = i;
            while (j > lineRunsStart && keyRun.logicalStartByte < runs.Data()[j - 1u].logicalStartByte) {
                runs.Data()[j] = runs.Data()[j - 1u];
                --j;
            }
            runs.Data()[j] = keyRun;
        }

        if (hasTrailingBreak && breakCluster != nullptr) {
            UiTextClusterInfo brk{};
            brk.logicalStartByte = breakCluster->startByte;
            brk.logicalEndByte = breakCluster->endByte;
            brk.lineIndex = currentLineIndex;
            brk.visualOrder = static_cast<uint32_t>(count);
            brk.bidiLevel = baseLevel;
            brk.isRtl = baseRtl;
            brk.isLineBreak = true;
            brk.leadingX = baseRtl ? 0.0f : penX;
            brk.trailingX = brk.leadingX;
            brk.minX = brk.leadingX;
            brk.maxX = brk.leadingX;
            brk.y = lineY;
            brk.height = lineHeightPx;
            if (!clusters.TryPushBack(brk)) {
                return false;
            }
        }
        return true;
    };

    // 5. Greedy UAX #14 line wrapping (never splitting inside a grapheme cluster or across no-break glue/WJ).
    const uint32_t totalLen = static_cast<uint32_t>(utf8.Size());
    const bool wrapping = maxWidth > 0.0f;
    size_t lineStart = 0u;
    bool endedWithHardBreak = false;
    while (lineStart < rawClusters.Size()) {
        float accumW = 0.0f;
        size_t cursor = lineStart;
        size_t lastOpportunityEnd = lineStart;
        bool hasBreak = false;
        const UiRawCluster* breakCluster = nullptr;

        while (cursor < rawClusters.Size()) {
            const UiRawCluster& rc = rawClusters.Data()[cursor];
            if (rc.isLineBreak) {
                hasBreak = true;
                breakCluster = &rc;
                break;
            }
            const float nextW = accumW + rc.advancePx;
            if (wrapping && cursor > lineStart && !IsUiBreakableWhitespaceCodePoint(rc.baseCodePoint) &&
                nextW > maxWidth) {
                if (lastOpportunityEnd > lineStart) {
                    cursor = lastOpportunityEnd;
                }
                break;
            }
            accumW = nextW;
            ++cursor;
            if (rc.breakableAfter) {
                lastOpportunityEnd = cursor;
            }
        }

        const size_t visCount = cursor - lineStart;
        if (!hasBreak && visCount == 0u && cursor < rawClusters.Size()) {
            ++cursor;
        }
        if (!finalizeVisualLine(lineStart, cursor - lineStart, hasBreak, breakCluster)) {
            return Result<void>::Failure(MakeUiError(ErrorCode::OutOfMemory, "visual line build OOM", 9));
        }
        ++currentLineIndex;
        endedWithHardBreak = hasBreak;
        lineStart = hasBreak ? (cursor + 1u) : cursor;
    }

    if (totalLen == 0u || endedWithHardBreak) {
        ++currentLineIndex;
    }
    if (evictedAny) {
        OnAtlasPageEvicted();
    }

    UiTextLayoutSource resolvedSource = UiTextLayoutSource::AtlasClusterMetrics;
    if (anyWebNativeClusterApi && !anyWebFallback) {
        resolvedSource = UiTextLayoutSource::WebCanvasTextMetrics;
    } else if (anyWebFallback || (isWebRasterizer && webHostAvailable && !webHasSelectionRects && !webHasTextClusters)) {
        resolvedSource = UiTextLayoutSource::WebCanvasPrefixFallback;
    }

    outLayout.layoutEpoch = m_layoutEpoch;
    outLayout.fontVersion = static_cast<uint32_t>(PrimaryFontVersion(clampedSize));
    outLayout.textLengthBytes = totalLen;
    outLayout.lineCount = currentLineIndex;
    outLayout.totalWidthPx = maxObservedLineWidth;
    outLayout.totalHeightPx = static_cast<float>(currentLineIndex) * lineHeightPx;
    outLayout.lineHeightPx = lineHeightPx;
    outLayout.ascentPx = ascentPx;
    outLayout.descentPx = descentPx;
    outLayout.resolvedDirection = baseRtl ? UiTextDirection::Rtl : UiTextDirection::Ltr;
    outLayout.source = resolvedSource;
    outLayout.certifiedShaping = false;
    outLayout.webCanvasClusterApiAvailable = isWebRasterizer && (webHasTextClusters || webHasSelectionRects);
    outLayout.usedWebCanvasFallback = (resolvedSource == UiTextLayoutSource::WebCanvasPrefixFallback);
    outLayout.fromCache = false;
    outLayout.hasMissingGlyphs = hasMissingGlyphs;
    outLayout.hasUtf8Errors = hasUtf8Errors;
    outLayout.runs = std::move(runs);
    outLayout.clusters = std::move(clusters);
#if defined(_WIN32)
    } else {
        outLayout.layoutEpoch = m_layoutEpoch;
        outLayout.fontVersion = static_cast<uint32_t>(PrimaryFontVersion(clampedSize));
        outLayout.textLengthBytes = static_cast<uint32_t>(utf8.Size());
        outLayout.source = UiTextLayoutSource::AtlasClusterMetrics;
        outLayout.certifiedShaping = false;
        outLayout.webCanvasClusterApiAvailable = false;
        outLayout.usedWebCanvasFallback = false;
        outLayout.fromCache = false;
        outLayout.hasUtf8Errors = false;
    }
#endif

    // Store bounded copy into internal cache (skip giant texts > 8 KiB to protect memory budget).
    if (utf8.Size() <= 8192u && m_allocator.IsValid()) {
        uint32_t victim = 0u;
        uint64_t oldestSeq = UINT64_MAX;
        for (uint32_t i = 0u; i < kMaxCachedParagraphLayouts; ++i) {
            if (!m_layoutCache[i].valid) {
                victim = i;
                break;
            }
            if (m_layoutCache[i].lastUseSeq < oldestSeq) {
                oldestSeq = m_layoutCache[i].lastUseSeq;
                victim = i;
            }
        }
        CachedParagraphLayout& slot = m_layoutCache[victim];
        slot.valid = false;
#if defined(_WIN32)
        ReleaseCachedDWriteLayout(slot);
#endif
        slot.text = String(m_allocator);
        slot.runs = Array<UiTextRunInfo>(m_allocator);
        slot.clusters = Array<UiTextClusterInfo>(m_allocator);
        bool stored = slot.text.TryAssign(utf8);
        if (stored && outLayout.runs.Size() > 0u) {
            stored = slot.runs.Reserve(outLayout.runs.Size());
            for (size_t i = 0u; stored && i < outLayout.runs.Size(); ++i) {
                stored = slot.runs.TryPushBack(outLayout.runs.Data()[i]);
            }
        }
        if (stored && outLayout.clusters.Size() > 0u) {
            stored = slot.clusters.Reserve(outLayout.clusters.Size());
            for (size_t i = 0u; stored && i < outLayout.clusters.Size(); ++i) {
                stored = slot.clusters.TryPushBack(outLayout.clusters.Data()[i]);
            }
        }
        if (stored) {
            slot.valid = true;
            slot.lastUseSeq = ++m_layoutCacheSeq;
            slot.textHash = textHash;
            slot.layoutEpoch = outLayout.layoutEpoch;
            slot.familyHash = familyHash;
            slot.fontVersion = outLayout.fontVersion;
            slot.pixelSize = clampedSize;
            slot.scaleMilli = scaleMilli;
            slot.maxWidthMilli = maxWidthMilli;
            slot.requestedDirection = request.direction;
            slot.resolvedDirection = outLayout.resolvedDirection;
            slot.source = outLayout.source;
            slot.lineCount = outLayout.lineCount;
            slot.totalWidthPx = outLayout.totalWidthPx;
            slot.totalHeightPx = outLayout.totalHeightPx;
            slot.lineHeightPx = outLayout.lineHeightPx;
            slot.ascentPx = outLayout.ascentPx;
            slot.descentPx = outLayout.descentPx;
            slot.certifiedShaping = false;
            slot.webCanvasClusterApiAvailable = outLayout.webCanvasClusterApiAvailable;
            slot.usedWebCanvasFallback = outLayout.usedWebCanvasFallback;
            slot.hasMissingGlyphs = outLayout.hasMissingGlyphs;
            slot.hasUtf8Errors = outLayout.hasUtf8Errors;
#if defined(_WIN32)
            if (builtViaDirectWrite && builtDWriteLayout != nullptr) {
                slot.dwriteLayout = builtDWriteLayout;
                slot.dwriteUtf16Length = builtDWriteUtf16Length;
                slot.dwriteUnits = std::move(builtDWriteUnits);
                slot.dwriteLines = std::move(builtDWriteLines);
                builtDWriteLayout = nullptr;
            }
#endif
        }
    }
#if defined(_WIN32)
    if (builtDWriteLayout != nullptr) {
        static_cast<IDWriteTextLayout*>(builtDWriteLayout)->Release();
        builtDWriteLayout = nullptr;
    }
#endif

    return Result<void>::Success();
}

#if defined(_WIN32)
namespace {

template <typename T>
struct ScopedDWriteCom {
    T* value = nullptr;
    ScopedDWriteCom() noexcept = default;
    ScopedDWriteCom(const ScopedDWriteCom&) = delete;
    ScopedDWriteCom& operator=(const ScopedDWriteCom&) = delete;
    ~ScopedDWriteCom() {
        if (value != nullptr) {
            value->Release();
        }
    }
};

struct DWriteCapturedRun {
    uint32_t utf16Start = 0u;
    uint32_t utf16Length = 0u;
    uint32_t lineIndex = 0u;
    uint32_t visualOrder = 0u;
    uint8_t bidiLevel = 0u;
};

[[nodiscard]] uint32_t FindDWriteLineForUtf16(Span<const NovaRmlFontEngine::DWriteLineEntry> lines,
                                              uint32_t utf16Pos) noexcept {
    for (uint32_t i = 0u; i < static_cast<uint32_t>(lines.Size()); ++i) {
        const auto& line = lines[i];
        if (utf16Pos >= line.utf16Start && utf16Pos < line.utf16Start + line.utf16Length) {
            return i;
        }
    }
    return lines.IsEmpty() ? 0u : static_cast<uint32_t>(lines.Size() - 1u);
}

class BridgeDWriteCaptureRenderer final : public IDWriteTextRenderer {
public:
    BridgeDWriteCaptureRenderer(Span<const NovaRmlFontEngine::DWriteLineEntry> lineEntries,
                                Span<uint8_t> unitBidiLevels, Span<uint8_t> unitHasRun,
                                Array<DWriteCapturedRun>& outRuns) noexcept
        : m_lines(lineEntries), m_unitBidi(unitBidiLevels), m_unitHasRun(unitHasRun), m_runs(outRuns) {}

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** out) override {
        if (!out) return E_POINTER;
        *out = nullptr;
        if (iid != __uuidof(IUnknown) && iid != __uuidof(IDWriteTextRenderer) &&
            iid != __uuidof(IDWritePixelSnapping)) {
            return E_NOINTERFACE;
        }
        *out = static_cast<IDWriteTextRenderer*>(this);
        AddRef();
        return S_OK;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++m_refs; }
    ULONG STDMETHODCALLTYPE Release() override { return --m_refs; }
    HRESULT STDMETHODCALLTYPE IsPixelSnappingDisabled(void*, BOOL* disabled) override {
        *disabled = TRUE;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetCurrentTransform(void*, DWRITE_MATRIX* matrix) override {
        *matrix = {1.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f};
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetPixelsPerDip(void*, FLOAT* value) override {
        *value = 1.0f;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE DrawUnderline(void*, FLOAT, FLOAT, const DWRITE_UNDERLINE*, IUnknown*) override {
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE DrawStrikethrough(void*, FLOAT, FLOAT, const DWRITE_STRIKETHROUGH*, IUnknown*) override {
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE DrawInlineObject(void*, FLOAT, FLOAT, IDWriteInlineObject*, BOOL, BOOL,
                                               IUnknown*) override {
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE DrawGlyphRun(void*, FLOAT, FLOAT, DWRITE_MEASURING_MODE, const DWRITE_GLYPH_RUN* run,
                                           const DWRITE_GLYPH_RUN_DESCRIPTION* desc, IUnknown*) override {
        if (!run || !desc || !desc->clusterMap || !run->glyphIndices || !run->glyphCount || !desc->stringLength ||
            desc->textPosition >= m_unitBidi.Size() || desc->stringLength > m_unitBidi.Size() - desc->textPosition) {
            return E_UNEXPECTED;
        }
        for (UINT32 i = 0u; i < run->glyphCount; ++i) {
            if (run->glyphIndices[i] == 0u) {
                hasMissingGlyph = true;
            }
        }
        const uint32_t lineIdx = FindDWriteLineForUtf16(m_lines, desc->textPosition);
        uint32_t lineVisualOrder = 0u;
        for (size_t i = 0u; i < m_runs.Size(); ++i) {
            if (m_runs.Data()[i].lineIndex == lineIdx) {
                ++lineVisualOrder;
            }
        }
        DWriteCapturedRun rec{};
        rec.utf16Start = desc->textPosition;
        rec.utf16Length = desc->stringLength;
        rec.lineIndex = lineIdx;
        rec.visualOrder = lineVisualOrder;
        rec.bidiLevel = static_cast<uint8_t>(run->bidiLevel);
        if (m_runs.Size() == m_runs.Capacity()) {
            const size_t nextCap = m_runs.Capacity() == 0u ? 16u : (m_runs.Capacity() * 2u);
            if (!m_runs.Reserve(nextCap)) {
                failed = true;
                return E_OUTOFMEMORY;
            }
        }
        if (!m_runs.TryPushBack(rec)) {
            failed = true;
            return E_OUTOFMEMORY;
        }
        for (UINT32 i = 0u; i < desc->stringLength; ++i) {
            m_unitBidi[desc->textPosition + i] = static_cast<uint8_t>(run->bidiLevel);
            m_unitHasRun[desc->textPosition + i] = 1u;
        }
        return S_OK;
    }

    bool hasMissingGlyph = false;
    bool failed = false;

private:
    Span<const NovaRmlFontEngine::DWriteLineEntry> m_lines;
    Span<uint8_t> m_unitBidi;
    Span<uint8_t> m_unitHasRun;
    Array<DWriteCapturedRun>& m_runs;
    ULONG m_refs = 1u;
};

} // namespace

bool NovaRmlFontEngine::EnsureDirectWriteInitialized() noexcept {
    if (m_dwriteFactory != nullptr && m_dwriteCollection != nullptr) {
        return true;
    }
    using DWriteCreateFactoryFn = HRESULT(WINAPI*)(DWRITE_FACTORY_TYPE, REFIID, IUnknown**);
    HMODULE mod = GetModuleHandleW(L"dwrite.dll");
    bool loadedHere = false;
    if (mod == nullptr) {
        mod = LoadLibraryW(L"dwrite.dll");
        loadedHere = (mod != nullptr);
    }
    if (mod == nullptr) {
        return false;
    }
    auto createFn = reinterpret_cast<DWriteCreateFactoryFn>(GetProcAddress(mod, "DWriteCreateFactory"));
    if (createFn == nullptr) {
        if (loadedHere) {
            FreeLibrary(mod);
        }
        return false;
    }
    IDWriteFactory* factory = nullptr;
    if (FAILED(createFn(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                        reinterpret_cast<IUnknown**>(&factory))) ||
        factory == nullptr) {
        if (loadedHere) {
            FreeLibrary(mod);
        }
        return false;
    }
    IDWriteFontCollection* collection = nullptr;
    if (FAILED(factory->GetSystemFontCollection(&collection)) || collection == nullptr) {
        factory->Release();
        if (loadedHere) {
            FreeLibrary(mod);
        }
        return false;
    }
    m_dwriteFactory = factory;
    m_dwriteCollection = collection;
    if (loadedHere) {
        m_dwriteLoadedModule = mod;
    }
    return true;
}

void NovaRmlFontEngine::ReleaseDirectWrite() noexcept {
    if (m_dwriteCollection != nullptr) {
        static_cast<IDWriteFontCollection*>(m_dwriteCollection)->Release();
        m_dwriteCollection = nullptr;
    }
    if (m_dwriteFactory != nullptr) {
        static_cast<IDWriteFactory*>(m_dwriteFactory)->Release();
        m_dwriteFactory = nullptr;
    }
    if (m_dwriteLoadedModule != nullptr) {
        FreeLibrary(static_cast<HMODULE>(m_dwriteLoadedModule));
        m_dwriteLoadedModule = nullptr;
    }
}

void NovaRmlFontEngine::ReleaseCachedDWriteLayout(CachedParagraphLayout& slot) noexcept {
    if (slot.dwriteLayout != nullptr) {
        static_cast<IDWriteTextLayout*>(slot.dwriteLayout)->Release();
        slot.dwriteLayout = nullptr;
    }
    slot.dwriteUtf16Length = 0u;
    slot.dwriteUnits.Reset();
    slot.dwriteLines.Reset();
}

const NovaRmlFontEngine::CachedParagraphLayout* NovaRmlFontEngine::FindMatchingCachedDWriteLayout(
    const UiTextParagraphLayout& layout) const noexcept {
    if (layout.layoutEpoch == 0u || layout.layoutEpoch != m_layoutEpoch) {
        return nullptr;
    }
    for (uint32_t i = 0u; i < kMaxCachedParagraphLayouts; ++i) {
        const CachedParagraphLayout& entry = m_layoutCache[i];
        if (!entry.valid || entry.dwriteLayout == nullptr || entry.layoutEpoch != layout.layoutEpoch ||
            entry.fontVersion != layout.fontVersion || entry.text.Size() != layout.textLengthBytes ||
            entry.lineCount != layout.lineCount || entry.resolvedDirection != layout.resolvedDirection ||
            entry.clusters.Size() != layout.clusters.Size() || entry.runs.Size() != layout.runs.Size() ||
            entry.totalWidthPx != layout.totalWidthPx || entry.totalHeightPx != layout.totalHeightPx) {
            continue;
        }
        bool exact = true;
        for (size_t c = 0u; c < layout.clusters.Size(); ++c) {
            const UiTextClusterInfo& a = entry.clusters.Data()[c];
            const UiTextClusterInfo& b = layout.clusters.Data()[c];
            if (a.logicalStartByte != b.logicalStartByte || a.logicalEndByte != b.logicalEndByte ||
                a.lineIndex != b.lineIndex || a.leadingX != b.leadingX || a.trailingX != b.trailingX) {
                exact = false;
                break;
            }
        }
        if (exact) {
            return &entry;
        }
    }
    return nullptr;
}

bool NovaRmlFontEngine::TryBuildDirectWriteParagraphLayout(
    StringView utf8, StringView family, int32_t clampedSize, float effectiveScale, float maxWidth, bool baseRtl,
    AllocatorContext allocator, UiTextParagraphLayout& outLayout, void*& outDWriteLayout, uint32_t& outUtf16Length,
    Array<DWriteUnitEntry>& outUnits, Array<DWriteLineEntry>& outLines) noexcept {
    outDWriteLayout = nullptr;
    outUtf16Length = 0u;
    if (!EnsureDirectWriteInitialized() || !m_allocator.IsValid() || !allocator.IsValid() || utf8.IsEmpty()) {
        return false;
    }
    if (family.Size() > 512u || (family.Size() > 0u && (!family.Data() || memchr(family.Data(), 0, family.Size())))) {
        return false;
    }

    // 1. Decode UTF-8 to UTF-16 and build exact unit-to-byte map.
    Array<wchar_t> utf16(allocator);
    Array<DWriteUnitEntry> units(m_allocator);
    if (!utf16.Reserve(utf8.Size()) || !units.Reserve(utf8.Size())) {
        return false;
    }
    const uint8_t* bytes = reinterpret_cast<const uint8_t*>(utf8.Data());
    const size_t utf8Len = utf8.Size();
    for (size_t pos = 0u; pos < utf8Len;) {
        const Utf8Decoded dec = DecodeUtf8(bytes, utf8Len, pos);
        if (dec.error != Utf8Error::Ok || dec.byteLength == 0u || dec.codePoint > 0x10FFFFu ||
            (dec.codePoint >= 0xD800u && dec.codePoint <= 0xDFFFu)) {
            return false;
        }
        const uint32_t bStart = static_cast<uint32_t>(pos);
        const uint32_t bLen = static_cast<uint32_t>(dec.byteLength);
        if (dec.codePoint <= 0xFFFFu) {
            DWriteUnitEntry u{};
            u.utf8ByteStart = bStart;
            u.utf8ByteLength = bLen;
            if (!utf16.TryPushBack(static_cast<wchar_t>(dec.codePoint)) || !units.TryPushBack(u)) {
                return false;
            }
        } else {
            const uint32_t shifted = dec.codePoint - 0x10000u;
            const wchar_t hi = static_cast<wchar_t>(0xD800u + (shifted >> 10u));
            const wchar_t lo = static_cast<wchar_t>(0xDC00u + (shifted & 0x3FFu));
            DWriteUnitEntry u{};
            u.utf8ByteStart = bStart;
            u.utf8ByteLength = bLen;
            if (!utf16.TryPushBack(hi) || !utf16.TryPushBack(lo) || !units.TryPushBack(u) || !units.TryPushBack(u)) {
                return false;
            }
        }
        pos += dec.byteLength;
    }
    const uint32_t utf16Len = static_cast<uint32_t>(utf16.Size());
    if (utf16Len == 0u) {
        return false;
    }

    auto* factory = static_cast<IDWriteFactory*>(m_dwriteFactory);
    auto* fonts = static_cast<IDWriteFontCollection*>(m_dwriteCollection);

    wchar_t requested[513]{};
    if (family.Size() > 0u && !MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, family.Data(),
                                                   static_cast<int>(family.Size()), requested, 512)) {
        return false;
    }
    BOOL exists = FALSE;
    UINT32 fontIndex = 0u;
    if (*requested && FAILED(fonts->FindFamilyName(requested, &fontIndex, &exists))) {
        return false;
    }

    ScopedDWriteCom<IDWriteTextFormat> format;
    const float fontSizeDip = static_cast<float>(clampedSize) * effectiveScale;
    const bool wordWrap = maxWidth > 0.0f;
    const float layoutMaxW = wordWrap ? maxWidth : 8192.0f;
    const float layoutMaxH = 65536.0f;
    if (FAILED(factory->CreateTextFormat(exists ? requested : L"Segoe UI", fonts, DWRITE_FONT_WEIGHT_NORMAL,
                                         DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, fontSizeDip, L"",
                                         &format.value)) ||
        FAILED(format.value->SetWordWrapping(wordWrap ? DWRITE_WORD_WRAPPING_WRAP : DWRITE_WORD_WRAPPING_NO_WRAP)) ||
        FAILED(format.value->SetReadingDirection(baseRtl ? DWRITE_READING_DIRECTION_RIGHT_TO_LEFT
                                                         : DWRITE_READING_DIRECTION_LEFT_TO_RIGHT)) ||
        FAILED(format.value->SetTextAlignment(baseRtl ? DWRITE_TEXT_ALIGNMENT_TRAILING
                                                      : DWRITE_TEXT_ALIGNMENT_LEADING))) {
        return false;
    }

    ScopedDWriteCom<IDWriteTextLayout> dwLayout;
    if (FAILED(factory->CreateTextLayout(utf16.Data(), utf16Len, format.value, layoutMaxW, layoutMaxH,
                                         &dwLayout.value)) ||
        !dwLayout.value) {
        return false;
    }

    DWRITE_TEXT_METRICS dwMetrics{};
    if (FAILED(dwLayout.value->GetMetrics(&dwMetrics)) || dwMetrics.lineCount == 0u) {
        return false;
    }

    // 2. Line metrics with genuine ERROR_INSUFFICIENT_BUFFER retry.
    Array<DWRITE_LINE_METRICS> rawLines(allocator);
    UINT32 actualLines = 0u;
    {
        uint32_t cap = 8u;
        if (!rawLines.Reserve(cap)) return false;
        for (uint32_t i = 0u; i < cap; ++i) (void)rawLines.TryPushBack(DWRITE_LINE_METRICS{});
        HRESULT hr = dwLayout.value->GetLineMetrics(rawLines.Data(), cap, &actualLines);
        if (hr == HRESULT_FROM_WIN32(ERROR_INSUFFICIENT_BUFFER)) {
            if (actualLines == 0u || !rawLines.Reserve(actualLines)) return false;
            while (rawLines.Size() < actualLines) (void)rawLines.TryPushBack(DWRITE_LINE_METRICS{});
            hr = dwLayout.value->GetLineMetrics(rawLines.Data(), actualLines, &actualLines);
        }
        if (FAILED(hr) || actualLines == 0u || actualLines > rawLines.Size()) return false;
    }

    Array<DWriteLineEntry> lineEntries(m_allocator);
    if (!lineEntries.Reserve(actualLines)) {
        return false;
    }
    uint32_t linePos = 0u;
    float lineTop = dwMetrics.top;
    for (UINT32 i = 0u; i < actualLines; ++i) {
        const DWRITE_LINE_METRICS& lm = rawLines.Data()[i];
        if (lm.length > utf16Len - linePos) {
            return false;
        }
        DWriteLineEntry le{};
        le.utf16Start = linePos;
        le.utf16Length = lm.length;
        le.newlineLength = lm.newlineLength;
        le.top = lineTop;
        le.height = lm.height;
        if (!lineEntries.TryPushBack(le)) {
            return false;
        }
        linePos += lm.length;
        lineTop += lm.height;
    }

    // 3. Cluster metrics with genuine ERROR_INSUFFICIENT_BUFFER retry.
    Array<DWRITE_CLUSTER_METRICS> rawClusters(allocator);
    UINT32 actualClusters = 0u;
    {
        uint32_t cap = 16u;
        if (!rawClusters.Reserve(cap)) return false;
        for (uint32_t i = 0u; i < cap; ++i) (void)rawClusters.TryPushBack(DWRITE_CLUSTER_METRICS{});
        HRESULT hr = dwLayout.value->GetClusterMetrics(rawClusters.Data(), cap, &actualClusters);
        if (hr == HRESULT_FROM_WIN32(ERROR_INSUFFICIENT_BUFFER)) {
            if (actualClusters == 0u || !rawClusters.Reserve(actualClusters)) return false;
            while (rawClusters.Size() < actualClusters) (void)rawClusters.TryPushBack(DWRITE_CLUSTER_METRICS{});
            hr = dwLayout.value->GetClusterMetrics(rawClusters.Data(), actualClusters, &actualClusters);
        }
        if (FAILED(hr) || actualClusters == 0u || actualClusters > rawClusters.Size()) return false;
    }

    // 4. Synchronous Draw pass to capture real DirectWrite visual runs, BiDi levels, and missing glyphs.
    Array<uint8_t> unitBidi(allocator);
    Array<uint8_t> unitHasRun(allocator);
    Array<DWriteCapturedRun> capturedRuns(allocator);
    if (!ResizeBytes(unitBidi, utf16Len) || !ResizeBytes(unitHasRun, utf16Len) || !capturedRuns.Reserve(16u)) {
        return false;
    }
    BridgeDWriteCaptureRenderer capture(lineEntries.AsSpan(), unitBidi.AsSpan(), unitHasRun.AsSpan(), capturedRuns);
    if (FAILED(dwLayout.value->Draw(nullptr, &capture, 0.0f, 0.0f)) || capture.failed) {
        return false;
    }

    // 5. Build logical UiTextClusterInfo array with real DirectWrite HitTestTextPosition coordinates.
    Array<UiTextClusterInfo> clusters(allocator);
    if (!clusters.Reserve(actualClusters)) {
        return false;
    }
    uint32_t clusterStart = 0u;
    for (UINT32 i = 0u; i < actualClusters; ++i) {
        const DWRITE_CLUSTER_METRICS& cm = rawClusters.Data()[i];
        if (cm.length == 0u || cm.length > utf16Len - clusterStart) {
            return false;
        }
        FLOAT leadX = 0.0f;
        FLOAT leadY = 0.0f;
        FLOAT trailX = 0.0f;
        FLOAT trailY = 0.0f;
        DWRITE_HIT_TEST_METRICS leadHit{};
        DWRITE_HIT_TEST_METRICS trailHit{};
        if (FAILED(dwLayout.value->HitTestTextPosition(clusterStart, FALSE, &leadX, &leadY, &leadHit)) ||
            FAILED(dwLayout.value->HitTestTextPosition(clusterStart, TRUE, &trailX, &trailY, &trailHit))) {
            return false;
        }
        const uint32_t utf8Start = units.Data()[clusterStart].utf8ByteStart;
        const DWriteUnitEntry& lastUnit = units.Data()[clusterStart + cm.length - 1u];
        const uint32_t utf8End = lastUnit.utf8ByteStart + lastUnit.utf8ByteLength;
        const uint32_t lineIdx = FindDWriteLineForUtf16(lineEntries.AsSpan(), clusterStart);

        UiTextClusterInfo ci{};
        ci.logicalStartByte = utf8Start;
        ci.logicalEndByte = utf8End;
        ci.lineIndex = lineIdx;
        ci.bidiLevel = unitHasRun.Data()[clusterStart] != 0u ? unitBidi.Data()[clusterStart]
                                                             : static_cast<uint8_t>(leadHit.bidiLevel);
        ci.isRtl = (cm.isRightToLeft != 0);
        ci.isLineBreak = (cm.isNewline != 0);
        ci.leadingX = leadX;
        ci.trailingX = trailX;
        ci.minX = leadX < trailX ? leadX : trailX;
        ci.maxX = leadX > trailX ? leadX : trailX;
        ci.y = leadHit.top;
        ci.height = leadHit.height > 0.0f ? leadHit.height : lineEntries.Data()[lineIdx].height;
        if (!clusters.TryPushBack(ci)) {
            return false;
        }
        for (uint32_t u = 0u; u < cm.length; ++u) {
            units.Data()[clusterStart + u].clusterIndex = i;
        }
        clusterStart += cm.length;
    }
    if (clusterStart != utf16Len) {
        return false;
    }

    // Assign per-line left-to-right visualOrder (zero-STL insertion sort on each line).
    Array<uint32_t> lineOrder(allocator);
    if (!lineOrder.Reserve(actualClusters)) {
        return false;
    }
    for (uint32_t line = 0u; line < actualLines; ++line) {
        lineOrder.Clear();
        for (uint32_t c = 0u; c < actualClusters; ++c) {
            if (clusters.Data()[c].lineIndex == line) {
                (void)lineOrder.TryPushBack(c);
            }
        }
        for (size_t i = 1u; i < lineOrder.Size(); ++i) {
            const uint32_t keyIdx = lineOrder.Data()[i];
            const UiTextClusterInfo& kc = clusters.Data()[keyIdx];
            size_t j = i;
            while (j > 0u) {
                const uint32_t prevIdx = lineOrder.Data()[j - 1u];
                const UiTextClusterInfo& pc = clusters.Data()[prevIdx];
                bool keyBeforePrev = false;
                if (kc.isLineBreak != pc.isLineBreak) {
                    keyBeforePrev = !kc.isLineBreak;
                } else if (fabsf(kc.minX - pc.minX) > 1e-4f) {
                    keyBeforePrev = kc.minX < pc.minX;
                } else {
                    keyBeforePrev = keyIdx < prevIdx;
                }
                if (!keyBeforePrev) {
                    break;
                }
                lineOrder.Data()[j] = prevIdx;
                --j;
            }
            lineOrder.Data()[j] = keyIdx;
        }
        for (size_t v = 0u; v < lineOrder.Size(); ++v) {
            clusters.Data()[lineOrder.Data()[v]].visualOrder = static_cast<uint32_t>(v);
        }
    }

    // 6. Build logical-order UiTextRunInfo array from captured DirectWrite visual runs.
    Array<UiTextRunInfo> runs(allocator);
    if (capturedRuns.Size() > 0u && !runs.Reserve(capturedRuns.Size())) {
        return false;
    }
    for (size_t r = 0u; r < capturedRuns.Size(); ++r) {
        const DWriteCapturedRun& cr = capturedRuns.Data()[r];
        const uint32_t firstCluster = units.Data()[cr.utf16Start].clusterIndex;
        const uint32_t lastCluster = units.Data()[cr.utf16Start + cr.utf16Length - 1u].clusterIndex;
        if (lastCluster < firstCluster || lastCluster >= actualClusters) {
            continue;
        }
        float minX = clusters.Data()[firstCluster].minX;
        float maxX = clusters.Data()[firstCluster].maxX;
        float minY = clusters.Data()[firstCluster].y;
        float maxY = clusters.Data()[firstCluster].y + clusters.Data()[firstCluster].height;
        for (uint32_t c = firstCluster + 1u; c <= lastCluster; ++c) {
            const UiTextClusterInfo& ci = clusters.Data()[c];
            if (ci.minX < minX) minX = ci.minX;
            if (ci.maxX > maxX) maxX = ci.maxX;
            if (ci.y < minY) minY = ci.y;
            if (ci.y + ci.height > maxY) maxY = ci.y + ci.height;
        }
        UiTextRunInfo ri{};
        ri.logicalStartByte = clusters.Data()[firstCluster].logicalStartByte;
        ri.logicalEndByte = clusters.Data()[lastCluster].logicalEndByte;
        ri.lineIndex = cr.lineIndex;
        ri.visualOrder = cr.visualOrder;
        ri.clusterStart = firstCluster;
        ri.clusterCount = (lastCluster - firstCluster) + 1u;
        ri.bidiLevel = cr.bidiLevel;
        ri.isRtl = (cr.bidiLevel & 1u) != 0u;
        ri.x = minX;
        ri.y = minY;
        ri.width = maxX > minX ? (maxX - minX) : 0.0f;
        ri.height = maxY > minY ? (maxY - minY) : lineEntries.Data()[cr.lineIndex].height;
        if (!runs.TryPushBack(ri)) {
            return false;
        }
    }
    // Sort runs into logical (lineIndex, logicalStartByte) order while preserving DirectWrite visualOrder.
    for (size_t i = 1u; i < runs.Size(); ++i) {
        const UiTextRunInfo keyRun = runs.Data()[i];
        size_t j = i;
        while (j > 0u) {
            const UiTextRunInfo& pr = runs.Data()[j - 1u];
            const bool before = (keyRun.lineIndex < pr.lineIndex) ||
                                (keyRun.lineIndex == pr.lineIndex && keyRun.logicalStartByte < pr.logicalStartByte);
            if (!before) break;
            runs.Data()[j] = pr;
            --j;
        }
        runs.Data()[j] = keyRun;
    }

    const DWRITE_LINE_METRICS& firstLine = rawLines.Data()[0];
    const float lineHeightPx = firstLine.height > 0.0f ? firstLine.height : (fontSizeDip * 1.2f);
    const float ascentPx = firstLine.baseline > 0.0f ? firstLine.baseline : (fontSizeDip * 0.8f);
    const float descentPx = lineHeightPx > ascentPx ? (lineHeightPx - ascentPx) : (fontSizeDip * 0.2f);
    const DWRITE_READING_DIRECTION observedDir = dwLayout.value->GetReadingDirection();

    outLayout.lineCount = actualLines;
    outLayout.totalWidthPx = dwMetrics.widthIncludingTrailingWhitespace;
    outLayout.totalHeightPx = dwMetrics.height;
    outLayout.lineHeightPx = lineHeightPx;
    outLayout.ascentPx = ascentPx;
    outLayout.descentPx = descentPx;
    outLayout.resolvedDirection =
        (observedDir == DWRITE_READING_DIRECTION_RIGHT_TO_LEFT) ? UiTextDirection::Rtl : UiTextDirection::Ltr;
    outLayout.hasMissingGlyphs = capture.hasMissingGlyph;
    outLayout.runs = std::move(runs);
    outLayout.clusters = std::move(clusters);

    outDWriteLayout = dwLayout.value;
    dwLayout.value = nullptr;
    outUtf16Length = utf16Len;
    outUnits = std::move(units);
    outLines = std::move(lineEntries);
    return true;
}

bool NovaRmlFontEngine::TryQueryDirectWriteCaret(const UiTextParagraphLayout& layout, uint32_t byteOffset,
                                                 UiCaretGeometry& outCaret) const noexcept {
    const CachedParagraphLayout* entry = FindMatchingCachedDWriteLayout(layout);
    if (entry == nullptr || entry->dwriteLayout == nullptr || entry->dwriteUnits.IsEmpty()) {
        return false;
    }
    auto* dwLayout = static_cast<IDWriteTextLayout*>(entry->dwriteLayout);
    const uint32_t clamped = byteOffset > layout.textLengthBytes ? layout.textLengthBytes : byteOffset;

    uint32_t targetUtf16 = 0u;
    bool trailing = false;
    uint32_t resolvedByte = clamped;
    uint32_t targetLine = 0u;

    if (clamped >= layout.textLengthBytes) {
        const UiTextClusterInfo& last = entry->clusters.Data()[entry->clusters.Size() - 1u];
        resolvedByte = last.logicalEndByte;
        if (last.isLineBreak) {
            targetUtf16 = entry->dwriteUtf16Length;
            trailing = false;
            targetLine = entry->lineCount > 0u ? (entry->lineCount - 1u) : 0u;
        } else {
            const uint32_t lastClusterIdx = static_cast<uint32_t>(entry->clusters.Size() - 1u);
            uint32_t firstU = 0u;
            while (firstU < entry->dwriteUtf16Length &&
                   entry->dwriteUnits.Data()[firstU].clusterIndex != lastClusterIdx) {
                ++firstU;
            }
            targetUtf16 = firstU;
            trailing = true;
            targetLine = last.lineIndex;
        }
    } else {
        uint32_t matchedCluster = UINT32_MAX;
        for (uint32_t c = 0u; c < static_cast<uint32_t>(entry->clusters.Size()); ++c) {
            const UiTextClusterInfo& ci = entry->clusters.Data()[c];
            if (clamped >= ci.logicalStartByte && clamped < ci.logicalEndByte) {
                matchedCluster = c;
                resolvedByte = ci.logicalStartByte;
                targetLine = ci.lineIndex;
                break;
            }
        }
        if (matchedCluster == UINT32_MAX) {
            return false;
        }
        uint32_t firstU = 0u;
        while (firstU < entry->dwriteUtf16Length &&
               entry->dwriteUnits.Data()[firstU].clusterIndex != matchedCluster) {
            ++firstU;
        }
        if (firstU >= entry->dwriteUtf16Length) {
            return false;
        }
        targetUtf16 = firstU;
        trailing = false;
    }

    FLOAT x = 0.0f;
    FLOAT y = 0.0f;
    DWRITE_HIT_TEST_METRICS hit{};
    if (FAILED(dwLayout->HitTestTextPosition(targetUtf16, trailing ? TRUE : FALSE, &x, &y, &hit))) {
        return false;
    }
    outCaret.byteOffset = resolvedByte;
    outCaret.lineIndex = targetLine;
    outCaret.x = x;
    outCaret.y = hit.top;
    outCaret.height = hit.height > 0.0f ? hit.height : layout.lineHeightPx;
    outCaret.isRtl = (hit.bidiLevel & 1u) != 0u;
    return true;
}

bool NovaRmlFontEngine::TryHitTestDirectWritePoint(const UiTextParagraphLayout& layout, float x, float y,
                                                   uint32_t& outByteOffset) const noexcept {
    const CachedParagraphLayout* entry = FindMatchingCachedDWriteLayout(layout);
    if (entry == nullptr || entry->dwriteLayout == nullptr || entry->dwriteUnits.IsEmpty()) {
        return false;
    }
    auto* dwLayout = static_cast<IDWriteTextLayout*>(entry->dwriteLayout);
    BOOL isTrailing = FALSE;
    BOOL isInside = FALSE;
    DWRITE_HIT_TEST_METRICS hit{};
    if (FAILED(dwLayout->HitTestPoint(x, y, &isTrailing, &isInside, &hit))) {
        return false;
    }
    if (hit.textPosition >= entry->dwriteUnits.Size()) {
        outByteOffset = layout.textLengthBytes;
        return true;
    }
    const uint32_t clusterIdx = entry->dwriteUnits.Data()[hit.textPosition].clusterIndex;
    if (clusterIdx >= entry->clusters.Size()) {
        return false;
    }
    const UiTextClusterInfo& ci = entry->clusters.Data()[clusterIdx];
    if (ci.isLineBreak) {
        outByteOffset = ci.logicalStartByte;
    } else {
        outByteOffset = (isTrailing != FALSE) ? ci.logicalEndByte : ci.logicalStartByte;
    }
    return true;
}

bool NovaRmlFontEngine::TryQueryDirectWriteSelectionRects(const UiTextParagraphLayout& layout, uint32_t loByte,
                                                          uint32_t hiByte, Span<UiRectF> outRects,
                                                          uint32_t& outCount) const noexcept {
    outCount = 0u;
    const CachedParagraphLayout* entry = FindMatchingCachedDWriteLayout(layout);
    if (entry == nullptr || entry->dwriteLayout == nullptr || entry->dwriteUnits.IsEmpty()) {
        return false;
    }
    if (loByte >= hiByte) {
        return true;
    }

    // Map UTF-8 byte range [loByte, hiByte) to DirectWrite UTF-16 unit range [utf16Start, utf16End).
    uint32_t utf16Start = entry->dwriteUtf16Length;
    uint32_t utf16End = 0u;
    for (uint32_t u = 0u; u < entry->dwriteUtf16Length; ++u) {
        const uint32_t cIdx = entry->dwriteUnits.Data()[u].clusterIndex;
        if (cIdx >= entry->clusters.Size()) {
            continue;
        }
        const UiTextClusterInfo& ci = entry->clusters.Data()[cIdx];
        if (ci.logicalEndByte > loByte && ci.logicalStartByte < hiByte) {
            if (u < utf16Start) {
                utf16Start = u;
            }
            if (u + 1u > utf16End) {
                utf16End = u + 1u;
            }
        }
    }
    if (utf16Start >= utf16End) {
        return true;
    }

    auto* dwLayout = static_cast<IDWriteTextLayout*>(entry->dwriteLayout);
    DWRITE_HIT_TEST_METRICS stackBuf[64]{};
    Array<DWRITE_HIT_TEST_METRICS> heapBuf(m_allocator);
    DWRITE_HIT_TEST_METRICS* metricsPtr = stackBuf;
    UINT32 cap = 64u;
    UINT32 actual = 0u;
    HRESULT hr = dwLayout->HitTestTextRange(utf16Start, utf16End - utf16Start, 0.0f, 0.0f, metricsPtr, cap, &actual);
    if (hr == HRESULT_FROM_WIN32(ERROR_INSUFFICIENT_BUFFER)) {
        if (actual == 0u || !heapBuf.Reserve(actual)) {
            return false;
        }
        for (UINT32 i = 0u; i < actual; ++i) {
            (void)heapBuf.TryPushBack(DWRITE_HIT_TEST_METRICS{});
        }
        metricsPtr = heapBuf.Data();
        cap = actual;
        hr = dwLayout->HitTestTextRange(utf16Start, utf16End - utf16Start, 0.0f, 0.0f, metricsPtr, cap, &actual);
    }
    if (FAILED(hr) || actual > cap) {
        return false;
    }
    uint32_t emitted = 0u;
    for (UINT32 i = 0u; i < actual; ++i) {
        const DWRITE_HIT_TEST_METRICS& m = metricsPtr[i];
        if (!(m.width > 0.0f) || !(m.height > 0.0f)) {
            continue;
        }
        if (emitted < outRects.Size()) {
            outRects.Data()[emitted] = UiRectF{m.left, m.top, m.width, m.height};
        }
        ++emitted;
    }
    outCount = emitted;
    return true;
}
#else
bool NovaRmlFontEngine::TryQueryDirectWriteCaret(const UiTextParagraphLayout&, uint32_t,
                                                 UiCaretGeometry&) const noexcept {
    return false;
}

bool NovaRmlFontEngine::TryHitTestDirectWritePoint(const UiTextParagraphLayout&, float, float,
                                                   uint32_t&) const noexcept {
    return false;
}

bool NovaRmlFontEngine::TryQueryDirectWriteSelectionRects(const UiTextParagraphLayout&, uint32_t, uint32_t,
                                                          Span<UiRectF>, uint32_t&) const noexcept {
    return false;
}
#endif

int32_t NovaRmlFontEngine::PrimaryFontVersion(int32_t pixelSize) const noexcept {
    for (uint32_t i = 0; i < kMaxFontFaces; ++i) {
        if (m_faces[i].used && m_faces[i].pixelSize == static_cast<uint16_t>(pixelSize)) {
            return m_faces[i].version;
        }
    }
    return m_faces[0].used ? m_faces[0].version : 0;
}

void NovaRmlFontEngine::HandleWebFontRegistered() noexcept {
    m_lastWebFontGen = GetWebFontLoadGeneration();
    m_webFontChanged = true;
    SetRasterizer(m_rasterizer);
}

void NovaRmlFontEngine::RefreshFaceMetrics(FaceEntry& face) noexcept {
    if (m_rasterizer == nullptr) {
        face.cachedMetrics = FontFaceMetrics{};
        face.cachedMetrics.pixelSize = face.pixelSize;
        face.cachedMetrics.scale = m_activeScale;
        return;
    }
    const FontFaceMetrics fm =
        m_rasterizer->QueryFaceMetrics(face.family.View(), face.pixelSize, face.weight, m_activeScale);
    face.cachedMetrics = fm;
    face.rmlMetrics.size = fm.pixelSize;
    face.rmlMetrics.ascent = fm.ascent;
    face.rmlMetrics.descent = fm.descent;
    face.rmlMetrics.line_spacing = fm.lineSpacing;
    face.rmlMetrics.x_height = fm.xHeight;
    face.rmlMetrics.underline_position = fm.underlinePosition;
    face.rmlMetrics.underline_thickness = fm.underlineThickness;
}

GlyphKey NovaRmlFontEngine::MakeGlyphKey(const FaceEntry* face, uint32_t familyHash, uint32_t cp,
                                         uint16_t pixelSize) const noexcept {
    // Strictly read cached FaceMetrics scale — ZERO per-glyph QueryFaceMetrics / EM_JS calls!
    const float effectiveScale =
        (face != nullptr && face->cachedMetrics.scale > 0.25f) ? face->cachedMetrics.scale : m_activeScale;
    GlyphKey key;
    key.fontFamilyHash = familyHash;
    key.codepoint = cp;
    key.pixelSize = pixelSize;
    key.weight = face != nullptr ? face->weight : 400u;
    key.scaleMilli = static_cast<uint16_t>(RoundToInt32(effectiveScale * 1000.0f));
    key.style = face != nullptr ? face->style : 0u;
    key.fontVersion = m_fontKeyVersion;
    return key;
}

int32_t NovaRmlFontEngine::FindOrCreateFaceIndex(StringView family, int32_t sizePx, uint16_t weight,
                                                 uint8_t style) noexcept {
    const uint16_t clamped = static_cast<uint16_t>(
        sizePx < 8 ? 8 : (sizePx > static_cast<int32_t>(kMaxGlyphPixelSize) ? static_cast<int32_t>(kMaxGlyphPixelSize) : sizePx));
    const uint32_t fHash = HashStringView32(family.IsEmpty() ? StringView("NovaCJK") : family);
    for (uint32_t i = 0; i < kMaxFontFaces; ++i) {
        if (m_faces[i].used && m_faces[i].familyHash == fHash && m_faces[i].pixelSize == clamped &&
            m_faces[i].weight == weight && m_faces[i].style == style) {
            return static_cast<int32_t>(i);
        }
    }
    for (uint32_t i = 0; i < kMaxFontFaces; ++i) {
        if (!m_faces[i].used) {
            FaceEntry& f = m_faces[i];
            f.used = true;
            f.family.Assign(family.IsEmpty() ? StringView("NovaCJK") : family);
            f.familyHash = fHash;
            f.pixelSize = clamped;
            f.weight = weight;
            f.style = style;
            f.version = 1;
            RefreshFaceMetrics(f);
            return static_cast<int32_t>(i);
        }
    }
    return 0;
}

NovaRmlFontEngine::FaceEntry* NovaRmlFontEngine::ResolveFace(Rml::FontFaceHandle handle) noexcept {
    if (handle == 0u || handle > kMaxFontFaces) {
        return nullptr;
    }
    FaceEntry& f = m_faces[handle - 1u];
    return f.used ? &f : nullptr;
}

const NovaRmlFontEngine::FaceEntry* NovaRmlFontEngine::ResolveFaceConst(Rml::FontFaceHandle handle) const noexcept {
    if (handle == 0u || handle > kMaxFontFaces) {
        return nullptr;
    }
    const FaceEntry& f = m_faces[handle - 1u];
    return f.used ? &f : nullptr;
}

bool NovaRmlFontEngine::SyncSinglePageDirtyRects(uint32_t pageIndex) noexcept {
    if (m_atlas == nullptr || m_render == nullptr || pageIndex >= kMaxAtlasPagesHardLimit ||
        !m_pageUploaded[pageIndex] || m_pageBridgeHandles[pageIndex] == 0u) {
        return false;
    }
    const GlyphAtlasStats& st = m_atlas->Stats();
    const Span<const uint8_t> pageR8 = m_atlas->PagePixelsR8(pageIndex);
    if (m_atlas->IsRgbaFullPageDirty(pageIndex)) {
        const AtlasDirtyRect fullRect{pageIndex, 0u, 0u, st.pageWidth, st.pageHeight};
        if (m_render->UpdateGlyphPageDirtyRects(m_pageBridgeHandles[pageIndex], st.pageWidth, st.pageHeight, pageR8,
                                                Span<const AtlasDirtyRect>(&fullRect, 1u))) {
            m_atlas->ClearRgbaDirtyRects(pageIndex);
            return true;
        }
        return false;
    }
    const Span<const AtlasDirtyRect> rects = m_atlas->RgbaDirtyRects(pageIndex);
    if (rects.IsEmpty()) {
        return true;
    }
    if (m_render->UpdateGlyphPageDirtyRects(m_pageBridgeHandles[pageIndex], st.pageWidth, st.pageHeight, pageR8,
                                            rects)) {
        m_atlas->ClearRgbaDirtyRects(pageIndex);
        return true;
    }
    return false;
}

Rml::Texture NovaRmlFontEngine::EnsurePageTexture(Rml::RenderManager& renderManager, uint32_t pageIndex) {
    if (m_atlas == nullptr || pageIndex >= kMaxAtlasPagesHardLimit) {
        return Rml::Texture{};
    }
    const uint32_t curGen = m_atlas->PageGeneration(pageIndex);
    // Keep the page texture STABLE across new glyphs on the same page generation (G11 / WP-08).
    // Only recreate the Rml::CallbackTexture on initial creation, eviction (pageGeneration change), or explicit release!
    if (!m_pageTextures[pageIndex] || m_pageTextureDirty[pageIndex] || m_pageUploadedGen[pageIndex] != curGen) {
        m_pageTextures[pageIndex].Release();
        m_pageBridgeHandles[pageIndex] = 0u;
        m_pageTextureDirty[pageIndex] = false;
        m_pageUploadedGen[pageIndex] = curGen;
        m_pageUploaded[pageIndex] = false;
        m_pageTextures[pageIndex] = renderManager.MakeCallbackTexture(
            [this, pageIndex, curGen](const Rml::CallbackTextureInterface& texInterface) -> bool {
                if (m_atlas->PageGeneration(pageIndex) != curGen) {
                    m_render->RejectDraw();
                    return false;
                }
                if (UploadPageTextureToRml(pageIndex, texInterface)) {
                    return true;
                }
                m_render->RejectDraw();
                return false;
            });
    } else if (m_pageUploaded[pageIndex] && m_atlas->HasRgbaDirtyRects(pageIndex)) {
        // Same page generation + new glyphs packed: convert & upload ONLY dirty glyph rects in-place!
        (void)SyncSinglePageDirtyRects(pageIndex);
    }
    return Rml::Texture(m_pageTextures[pageIndex]);
}

bool NovaRmlFontEngine::UploadPageTextureToRml(uint32_t pageIndex, const Rml::CallbackTextureInterface& texInterface) {
    if (m_atlas == nullptr || m_render == nullptr) {
        return false;
    }
    const Span<const uint8_t> r8 = m_atlas->PagePixelsR8(pageIndex);
    const GlyphAtlasStats& st = m_atlas->Stats();
    const size_t pixelCount = static_cast<size_t>(st.pageWidth) * static_cast<size_t>(st.pageHeight);
    if (r8.Size() < pixelCount || pixelCount == 0u) {
        return false;
    }
    Array<uint8_t> rgba(m_allocator);
    if (!ResizeBytes(rgba, pixelCount * 4u)) {
        return false;
    }
    for (size_t i = 0; i < pixelCount; ++i) {
        const uint8_t a = r8[i];
        rgba.Data()[i * 4u + 0u] = a;
        rgba.Data()[i * 4u + 1u] = a;
        rgba.Data()[i * 4u + 2u] = a;
        rgba.Data()[i * 4u + 3u] = a;
    }
    m_render->SetGlyphSource(m_atlas, pageIndex, m_atlas->PageGeneration(pageIndex));
    const bool ok = texInterface.GenerateTexture(
        Rml::Span<const Rml::byte>(rgba.Data(), rgba.Size()),
        Rml::Vector2i(static_cast<int>(st.pageWidth), static_cast<int>(st.pageHeight)));
    m_render->SetGlyphSource(nullptr, 0, 0);
    if (ok && pageIndex < kMaxAtlasPagesHardLimit) {
        m_pageUploaded[pageIndex] = true;
        m_pageBridgeHandles[pageIndex] = m_render->LastGeneratedGlyphTextureHandle();
        m_atlas->ClearRgbaDirtyRects(pageIndex);
    }
    return ok;
}

Rml::Texture NovaRmlFontEngine::EnsureColorPageTexture(Rml::RenderManager& renderManager, uint32_t pageIndex) {
    if (m_atlas == nullptr || pageIndex >= kMaxColorAtlasPagesHardLimit) {
        return Rml::Texture{};
    }
    const uint32_t curGen = m_atlas->ColorPageGeneration(pageIndex);
    const uint32_t curGlyphCount = m_atlas->GetColorPageInfo(pageIndex).glyphCount;
    if (!m_colorPageTextures[pageIndex] || m_colorPageTextureDirty[pageIndex] ||
        m_colorPageUploadedGen[pageIndex] != curGen || m_colorPageUploadedGlyphCount[pageIndex] != curGlyphCount) {
        m_colorPageTextures[pageIndex].Release();
        m_colorPageTextureDirty[pageIndex] = false;
        m_colorPageUploadedGen[pageIndex] = curGen;
        m_colorPageUploadedGlyphCount[pageIndex] = curGlyphCount;
        m_colorPageUploaded[pageIndex] = false;
        m_colorPageTextures[pageIndex] = renderManager.MakeCallbackTexture(
            [this, pageIndex, curGen](const Rml::CallbackTextureInterface& texInterface) -> bool {
                if (m_atlas->ColorPageGeneration(pageIndex) != curGen) {
                    m_render->RejectDraw();
                    return false;
                }
                if (UploadColorPageTextureToRml(pageIndex, texInterface)) {
                    return true;
                }
                m_render->RejectDraw();
                return false;
            });
    }
    if (m_colorPagePinnedGen[pageIndex] == 0u && curGen != 0u && m_atlas->PinColorPage(pageIndex, curGen)) {
        m_colorPagePinnedGen[pageIndex] = curGen;
    }
    return Rml::Texture(m_colorPageTextures[pageIndex]);
}

bool NovaRmlFontEngine::UploadColorPageTextureToRml(uint32_t pageIndex,
                                                    const Rml::CallbackTextureInterface& texInterface) {
    if (m_atlas == nullptr || m_render == nullptr || pageIndex >= kMaxColorAtlasPagesHardLimit) {
        return false;
    }
    const Span<const uint8_t> rgba = m_atlas->PagePixelsRgba8(pageIndex);
    const GlyphAtlasStats& st = m_atlas->Stats();
    const size_t expectedBytes =
        static_cast<size_t>(st.colorPageWidth) * static_cast<size_t>(st.colorPageHeight) * 4u;
    if (rgba.Size() < expectedBytes || expectedBytes == 0u) {
        return false;
    }
    // Keep m_glyphSource cleared so RenderInterface binds this RGBA8 color page without calling R8 PageGeneration/PinPage.
    m_render->SetGlyphSource(nullptr, 0u, 0u);
    const bool ok = texInterface.GenerateTexture(
        Rml::Span<const Rml::byte>(rgba.Data(), expectedBytes),
        Rml::Vector2i(static_cast<int>(st.colorPageWidth), static_cast<int>(st.colorPageHeight)));
    if (ok) {
        const uint32_t gen = m_atlas->ColorPageGeneration(pageIndex);
        m_colorPageUploaded[pageIndex] = true;
        m_colorPageUploadedGen[pageIndex] = gen;
        m_colorPageUploadedGlyphCount[pageIndex] = m_atlas->GetColorPageInfo(pageIndex).glyphCount;
        if (m_colorPagePinnedGen[pageIndex] == 0u && gen != 0u && m_atlas->PinColorPage(pageIndex, gen)) {
            m_colorPagePinnedGen[pageIndex] = gen;
        }
    }
    return ok;
}

} // namespace nova::ui::detail

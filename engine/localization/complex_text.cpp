#include "complex_text.hpp"

#include <limits.h>
#include <math.h>
#include <utility>

namespace nova::i18n {
namespace {

constexpr uint32_t kMaxBidiDepth = 125u;
constexpr uint32_t kMaxParagraphBytes = 1048576u; // 1 MiB safety bound

Error ComplexError(ErrorCode code, const char* message, uint32_t position = 0) noexcept {
    return Error{code, StringView("ComplexText"), StringView(message), position};
}

template <typename T>
constexpr T MinVal(T a, T b) noexcept {
    return a < b ? a : b;
}

template <typename T>
constexpr T MaxVal(T a, T b) noexcept {
    return a > b ? a : b;
}

[[nodiscard]] bool IsFiniteNonNegative(float v) noexcept {
    return isfinite(v) && v >= 0.0f;
}

[[nodiscard]] bool IsFinitePositive(float v) noexcept {
    return isfinite(v) && v > 0.0f;
}

[[nodiscard]] constexpr uint32_t Utf16UnitsForCodePoint(uint32_t cp) noexcept {
    return cp >= 0x10000u ? 2u : 1u;
}

[[nodiscard]] constexpr bool IsControlOrLineBreak(uint32_t cp) noexcept {
    return cp == 0x000Au || cp == 0x000Du || cp == 0x0085u || cp == 0x2028u || cp == 0x2029u;
}

[[nodiscard]] constexpr bool IsGraphemeControl(uint32_t cp) noexcept {
    if (cp == 0x200Cu || cp == 0x200Du) {
        return false; // ZWNJ (Extend) and ZWJ (ZWJ) are not Control
    }
    if (cp <= 0x001Fu || (cp >= 0x007Fu && cp <= 0x009Fu)) {
        return true;
    }
    if (cp == 0x00ADu || cp == 0x061Cu || cp == 0x180Eu || cp == 0x200Bu ||
        cp == 0x200Eu || cp == 0x200Fu || (cp >= 0x2028u && cp <= 0x202Eu) ||
        (cp >= 0x2060u && cp <= 0x206Fu) || cp == 0xFEFFu) {
        return true;
    }
    return false;
}

[[nodiscard]] constexpr bool IsVariationSelector(uint32_t cp) noexcept {
    return (cp >= 0xFE00u && cp <= 0xFE0Fu) || (cp >= 0xE0100u && cp <= 0xE01EFu);
}

[[nodiscard]] constexpr bool IsRegionalIndicator(uint32_t cp) noexcept {
    return cp >= 0x1F1E6u && cp <= 0x1F1FFu;
}

[[nodiscard]] constexpr bool IsEmojiModifier(uint32_t cp) noexcept {
    return cp >= 0x1F3FBu && cp <= 0x1F3FFu;
}

[[nodiscard]] constexpr bool IsBidiControlCodePoint(uint32_t cp) noexcept {
    return cp == 0x061Cu || cp == 0x200Eu || cp == 0x200Fu ||
           (cp >= 0x202Au && cp <= 0x202Eu) || (cp >= 0x2066u && cp <= 0x2069u);
}

[[nodiscard]] constexpr bool IsCombiningMark(uint32_t cp) noexcept {
    if (cp >= 0x0300u && cp <= 0x036Fu) return true;   // Combining Diacritical Marks
    if (cp >= 0x0483u && cp <= 0x0489u) return true;   // Cyrillic combining marks
    if (cp >= 0x0591u && cp <= 0x05BDu) return true;   // Hebrew cantillation / Niqqud
    if (cp == 0x05BFu || cp == 0x05C1u || cp == 0x05C2u || cp == 0x05C4u || cp == 0x05C5u || cp == 0x05C7u) {
        return true;
    }
    if (cp >= 0x0610u && cp <= 0x061Au) return true;   // Arabic honorifics
    if (cp >= 0x064Bu && cp <= 0x065Fu) return true;   // Arabic Tashkeel / Harakat
    if (cp == 0x0670u) return true;                    // Arabic superscript alef
    if (cp >= 0x06D6u && cp <= 0x06EDu && cp != 0x06DDu && cp != 0x06DEu && cp != 0x06E5u && cp != 0x06E6u &&
        cp != 0x06E9u) {
        return true;
    }
    if (cp >= 0x0900u && cp <= 0x0903u) return true;   // Devanagari signs
    if (cp >= 0x093Au && cp <= 0x094Fu) return true;   // Devanagari dependent vowels & Virama
    if (cp >= 0x0951u && cp <= 0x0957u) return true;   // Devanagari stress/accent signs
    if (cp == 0x0962u || cp == 0x0963u) return true;   // Devanagari vowel signs
    if (cp == 0x09CDu || cp == 0x0ACDu || cp == 0x0B4Du || cp == 0x0C4Du || cp == 0x0D4Du) {
        return true;                                   // Bengali/Gujarati/Oriya/Telugu/Malayalam Virama
    }
    if (cp == 0x0E31u || (cp >= 0x0E34u && cp <= 0x0E3Au) || (cp >= 0x0E47u && cp <= 0x0E4Eu)) {
        return true;                                   // Thai combining vowels & tone marks
    }
    if (cp >= 0x1AB0u && cp <= 0x1AFFu) return true;   // Combining Diacritical Marks Extended
    if (cp >= 0x1DC0u && cp <= 0x1DFFu) return true;   // Combining Diacritical Marks Supplement
    if (cp >= 0x20D0u && cp <= 0x20FFu) return true;   // Combining Diacritical Marks for Symbols (incl. U+20E3)
    if (cp == 0x3099u || cp == 0x309Au) return true;   // Kana voiced/semi-voiced combining marks
    if (cp >= 0xFE20u && cp <= 0xFE2Fu) return true;   // Combining Half Marks
    return false;
}

[[nodiscard]] constexpr bool IsGraphemeExtend(uint32_t cp) noexcept {
    if (cp == 0x200Cu) return true;                    // ZWNJ
    if (IsCombiningMark(cp)) return true;
    if (IsVariationSelector(cp)) return true;
    if (IsEmojiModifier(cp)) return true;
    if (cp >= 0xE0020u && cp <= 0xE007Fu) return true; // Emoji tag characters (subdivision flags)
    return false;
}

[[nodiscard]] constexpr bool IsGraphemePrepend(uint32_t cp) noexcept {
    return (cp >= 0x0600u && cp <= 0x0605u) || cp == 0x06DDu || cp == 0x070Fu ||
           cp == 0x0890u || cp == 0x0891u || cp == 0x08E2u || cp == 0x110BDu || cp == 0x110CDu;
}

[[nodiscard]] constexpr bool IsIndicConjunctConsonant(uint32_t cp) noexcept {
    if ((cp >= 0x0915u && cp <= 0x0939u) || (cp >= 0x0958u && cp <= 0x095Fu)) return true; // Devanagari
    if ((cp >= 0x0995u && cp <= 0x09B9u) || cp == 0x09DCu || cp == 0x09DDu || cp == 0x09DFu ||
        cp == 0x09F0u || cp == 0x09F1u) {
        return true; // Bengali
    }
    if (cp >= 0x0A95u && cp <= 0x0AB9u) return true; // Gujarati
    if ((cp >= 0x0B15u && cp <= 0x0B39u) || cp == 0x0B5Cu || cp == 0x0B5Du || cp == 0x0B5Fu || cp == 0x0B71u) {
        return true; // Oriya
    }
    if (cp >= 0x0C15u && cp <= 0x0C39u) return true; // Telugu
    if (cp >= 0x0D15u && cp <= 0x0D3Au) return true; // Malayalam
    return false;
}

[[nodiscard]] constexpr bool IsIndicConjunctLinker(uint32_t cp) noexcept {
    return cp == 0x094Du || cp == 0x09CDu || cp == 0x0ACDu || cp == 0x0B4Du || cp == 0x0C4Du || cp == 0x0D4Du;
}

[[nodiscard]] constexpr bool IsIndicConjunctExtend(uint32_t cp) noexcept {
    return IsCombiningMark(cp) || cp == 0x200Cu || cp == 0x200Du;
}

[[nodiscard]] constexpr bool IsHangulL(uint32_t cp) noexcept {
    return (cp >= 0x1100u && cp <= 0x115Fu) || (cp >= 0xA960u && cp <= 0xA97Cu);
}

[[nodiscard]] constexpr bool IsHangulV(uint32_t cp) noexcept {
    return (cp >= 0x1160u && cp <= 0x11A7u) || (cp >= 0xD7B0u && cp <= 0xD7C6u);
}

[[nodiscard]] constexpr bool IsHangulT(uint32_t cp) noexcept {
    return (cp >= 0x11A8u && cp <= 0x11FFu) || (cp >= 0xD7CBu && cp <= 0xD7FBu);
}

[[nodiscard]] constexpr bool IsHangulSyllable(uint32_t cp) noexcept {
    return cp >= 0xAC00u && cp <= 0xD7A3u;
}

[[nodiscard]] constexpr bool IsHangulLV(uint32_t cp) noexcept {
    return IsHangulSyllable(cp) && ((cp - 0xAC00u) % 28u == 0u);
}

[[nodiscard]] constexpr bool IsHangulLVT(uint32_t cp) noexcept {
    return IsHangulSyllable(cp) && ((cp - 0xAC00u) % 28u != 0u);
}

[[nodiscard]] constexpr bool IsExtendedPictographic(uint32_t cp) noexcept {
    if (IsRegionalIndicator(cp) || IsEmojiModifier(cp)) {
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
    if (cp >= 0x2600u && cp <= 0x27BFu) return true;   // Misc Symbols & Dingbats (incl. ❤️ U+2764)
    if (cp == 0x2934u || cp == 0x2935u || (cp >= 0x2B05u && cp <= 0x2B07u) || cp == 0x2B1Bu || cp == 0x2B1Cu ||
        cp == 0x2B50u || cp == 0x2B55u || cp == 0x3030u || cp == 0x303Du || cp == 0x3297u || cp == 0x3299u) {
        return true;
    }
    if (cp >= 0x1F000u && cp <= 0x1FAFFu) return true; // Mahjong, Playing Cards, Emoticons, Pictographs, Ext-A
    return false;
}

[[nodiscard]] constexpr bool IsDefaultEmojiPresentation(uint32_t cp) noexcept {
    if (cp == 0x231Au || cp == 0x231Bu || (cp >= 0x23E9u && cp <= 0x23ECu) || cp == 0x23F0u || cp == 0x23F3u) {
        return true;
    }
    if (cp == 0x2614u || cp == 0x2615u || (cp >= 0x2648u && cp <= 0x2653u) || cp == 0x267Fu || cp == 0x2693u ||
        cp == 0x26A1u || cp == 0x26AAu || cp == 0x26ABu || cp == 0x26BDu || cp == 0x26BEu || cp == 0x26C4u ||
        cp == 0x26C5u || cp == 0x26CEu || cp == 0x26D4u || cp == 0x26EAu || cp == 0x26F2u || cp == 0x26F3u ||
        cp == 0x26F5u || cp == 0x26FAu || cp == 0x26FDu || cp == 0x2705u || cp == 0x270Au || cp == 0x270Bu ||
        cp == 0x2728u || cp == 0x274Cu || cp == 0x274Eu || (cp >= 0x2753u && cp <= 0x2755u) || cp == 0x2757u ||
        (cp >= 0x2795u && cp <= 0x2797u) || cp == 0x27B0u || cp == 0x27BFu || cp == 0x2B1Bu || cp == 0x2B1Cu ||
        cp == 0x2B50u || cp == 0x2B55u) {
        return true;
    }
    if (cp >= 0x1F300u && cp <= 0x1FAFFu) {
        return true;
    }
    return false;
}

[[nodiscard]] constexpr bool IsNoBreakGlueCodePoint(uint32_t cp) noexcept {
    return cp == 0x00A0u || cp == 0x2007u || cp == 0x2011u || cp == 0x202Fu;
}

[[nodiscard]] constexpr bool IsWordJoinerCodePoint(uint32_t cp) noexcept {
    return cp == 0x2060u || cp == 0xFEFFu;
}

[[nodiscard]] constexpr bool IsWhitespaceCodePoint(uint32_t cp) noexcept {
    return cp == 0x0020u || cp == 0x0009u || cp == 0x000Bu || cp == 0x000Cu ||
           cp == 0x00A0u || cp == 0x1680u || (cp >= 0x2000u && cp <= 0x200Au) ||
           cp == 0x202Fu || cp == 0x205Fu || cp == 0x3000u;
}

[[nodiscard]] constexpr bool IsBreakableWhitespaceCodePoint(uint32_t cp) noexcept {
    return IsWhitespaceCodePoint(cp) && !IsNoBreakGlueCodePoint(cp);
}

[[nodiscard]] constexpr bool IsCjkCodePoint(uint32_t cp) noexcept {
    if (cp >= 0x3000u && cp <= 0x30FFu) return true;   // CJK Punctuation, Hiragana, Katakana
    if (cp >= 0x3100u && cp <= 0x31FFu) return true;   // Bopomofo, Hangul Compat, Katakana Phonetic
    if (cp >= 0x3400u && cp <= 0x4DBFu) return true;   // CJK Extension A
    if (cp >= 0x4E00u && cp <= 0x9FFFu) return true;   // CJK Unified Ideographs
    if (cp >= 0xAC00u && cp <= 0xD7AFu) return true;   // Hangul Syllables
    if (cp >= 0xF900u && cp <= 0xFAFFu) return true;   // CJK Compatibility Ideographs
    if (cp >= 0xFF00u && cp <= 0xFFEFu) return true;   // Halfwidth and Fullwidth Forms
    if (cp >= 0x20000u && cp <= 0x2FA1Fu) return true; // CJK Extensions B..F
    return false;
}

[[nodiscard]] constexpr bool IsArabicCodePoint(uint32_t cp) noexcept {
    return (cp >= 0x0600u && cp <= 0x06FFu) || (cp >= 0x0750u && cp <= 0x077Fu) ||
           (cp >= 0x08A0u && cp <= 0x08FFu) || (cp >= 0xFB50u && cp <= 0xFDFFu) ||
           (cp >= 0xFE70u && cp <= 0xFEFFu && cp != 0xFEFFu);
}

[[nodiscard]] constexpr bool IsHebrewCodePoint(uint32_t cp) noexcept {
    return (cp >= 0x0590u && cp <= 0x05FFu) || (cp >= 0xFB1Du && cp <= 0xFB4Fu);
}

[[nodiscard]] constexpr bool IsDevanagariCodePoint(uint32_t cp) noexcept {
    return (cp >= 0x0900u && cp <= 0x097Fu) || (cp >= 0xA8E0u && cp <= 0xA8FFu);
}

[[nodiscard]] constexpr bool IsThaiCodePoint(uint32_t cp) noexcept {
    return cp >= 0x0E00u && cp <= 0x0E7Fu;
}

[[nodiscard]] constexpr bool IsLatinCodePoint(uint32_t cp) noexcept {
    return (cp >= 'A' && cp <= 'Z') || (cp >= 'a' && cp <= 'z') ||
           (cp >= 0x00C0u && cp <= 0x024Fu) || (cp >= 0x1E00u && cp <= 0x1EFFu);
}

[[nodiscard]] constexpr ScriptRunKind ClassifyScript(uint32_t cp, uint16_t flags) noexcept {
    if (HasClusterFlag(flags, ClusterFlags::ColorEmoji) || HasClusterFlag(flags, ClusterFlags::RegionalIndicator)) {
        return ScriptRunKind::Emoji;
    }
    if (IsBidiControlCodePoint(cp)) return ScriptRunKind::BidiControl;
    if (IsArabicCodePoint(cp)) return ScriptRunKind::Arabic;
    if (IsHebrewCodePoint(cp)) return ScriptRunKind::Hebrew;
    if (IsCjkCodePoint(cp)) return ScriptRunKind::Cjk;
    if (IsDevanagariCodePoint(cp)) return ScriptRunKind::Devanagari;
    if (IsThaiCodePoint(cp)) return ScriptRunKind::Thai;
    if (IsLatinCodePoint(cp)) return ScriptRunKind::Latin;
    if (cp <= 0x007Fu || IsWhitespaceCodePoint(cp) || IsControlOrLineBreak(cp)) {
        return ScriptRunKind::Common;
    }
    if (IsExtendedPictographic(cp)) return ScriptRunKind::Emoji;
    return ScriptRunKind::Other;
}

[[nodiscard]] constexpr bool IsCjkNoBreakBefore(uint32_t cp) noexcept {
    return cp == 0x3001u || cp == 0x3002u || cp == 0x3009u || cp == 0x300Bu || cp == 0x300Du ||
           cp == 0x300Fu || cp == 0x3011u || cp == 0x3015u || cp == 0xFF01u || cp == 0xFF09u ||
           cp == 0xFF0Cu || cp == 0xFF0Eu || cp == 0xFF1Au || cp == 0xFF1Bu || cp == 0xFF1Fu ||
           cp == 0xFF3Du || cp == 0xFF5Du || cp == ',' || cp == '.' || cp == '!' || cp == '?' ||
           cp == ':' || cp == ';' || cp == ')' || cp == ']' || cp == '}';
}

[[nodiscard]] constexpr bool IsCjkNoBreakAfter(uint32_t cp) noexcept {
    return cp == 0x3008u || cp == 0x300Au || cp == 0x300Cu || cp == 0x300Eu || cp == 0x3010u ||
           cp == 0x3014u || cp == 0xFF08u || cp == 0xFF3Bu || cp == 0xFF5Bu;
}

[[nodiscard]] constexpr bool IsHyphenBreakChar(uint32_t cp) noexcept {
    return cp == '-' || cp == 0x00ADu || cp == 0x2010u || cp == 0x2013u || cp == 0x2014u;
}

// Simplified UAX #9 bidirectional character classes.
enum class BidiClass : uint8_t {
    L = 0, // Strong Left-to-Right
    R,     // Strong Right-to-Left (Hebrew, etc.)
    AL,    // Arabic Letter
    EN,    // European Number
    AN,    // Arabic-Indic Number
    ES,    // European Separator (+, -)
    ET,    // European Terminator ($, %, #)
    CS,    // Common Separator (., ,, :, /)
    WS,    // Whitespace
    ON,    // Other Neutral
    LRI,   // U+2066
    RLI,   // U+2067
    FSI,   // U+2068
    PDI,   // U+2069
    LRE,   // U+202A
    RLE,   // U+202B
    LRO,   // U+202D
    RLO,   // U+202E
    PDF,   // U+202C
    B,     // Paragraph separator / line break
};

[[nodiscard]] constexpr BidiClass ClassifyBidi(uint32_t cp) noexcept {
    if (cp == 0x2066u) return BidiClass::LRI;
    if (cp == 0x2067u) return BidiClass::RLI;
    if (cp == 0x2068u) return BidiClass::FSI;
    if (cp == 0x2069u) return BidiClass::PDI;
    if (cp == 0x202Au) return BidiClass::LRE;
    if (cp == 0x202Bu) return BidiClass::RLE;
    if (cp == 0x202Du) return BidiClass::LRO;
    if (cp == 0x202Eu) return BidiClass::RLO;
    if (cp == 0x202Cu) return BidiClass::PDF;
    if (cp == 0x200Eu) return BidiClass::L;
    if (cp == 0x200Fu || cp == 0x061Cu) return BidiClass::R;
    if (IsControlOrLineBreak(cp)) return BidiClass::B;
    if (cp == 0x00A0u || cp == 0x202Fu || cp == 0x060Cu || cp == 0x066Cu) return BidiClass::CS;
    if (IsWhitespaceCodePoint(cp)) return BidiClass::WS;
    if ((cp >= '0' && cp <= '9') || (cp >= 0x06F0u && cp <= 0x06F9u)) return BidiClass::EN;
    if ((cp >= 0x0660u && cp <= 0x0669u) || cp == 0x066Bu || (cp >= 0x0600u && cp <= 0x0605u)) return BidiClass::AN;
    if (cp == '+' || cp == '-') return BidiClass::ES;
    if (cp == '%' || cp == '$' || cp == '#' || cp == 0x066Au || cp == 0x20ACu || cp == 0x00A3u || cp == 0x00A5u) {
        return BidiClass::ET;
    }
    if (cp == '.' || cp == ',' || cp == ':' || cp == '/') return BidiClass::CS;
    if (IsCombiningMark(cp)) return BidiClass::ON;
    if (IsArabicCodePoint(cp)) return BidiClass::AL;
    if (IsHebrewCodePoint(cp) || (cp >= 0x0700u && cp <= 0x074Fu) || (cp >= 0x0780u && cp <= 0x07BFu)) {
        return BidiClass::R;
    }
    if (IsLatinCodePoint(cp) || IsDevanagariCodePoint(cp) || IsThaiCodePoint(cp)) {
        return BidiClass::L;
    }
    if (IsCjkCodePoint(cp)) {
        if ((cp >= 0x3000u && cp <= 0x303Fu) || (cp >= 0xFF00u && cp <= 0xFF0Fu) ||
            (cp >= 0xFF1Au && cp <= 0xFF20u) || (cp >= 0xFF3Bu && cp <= 0xFF40u) ||
            (cp >= 0xFF5Bu && cp <= 0xFF65u)) {
            return BidiClass::ON;
        }
        return BidiClass::L;
    }
    if ((cp >= 0x0370u && cp <= 0x058Fu) || (cp >= 0x0980u && cp <= 0x1DFFu)) {
        return BidiClass::L;
    }
    return BidiClass::ON;
}

[[nodiscard]] constexpr bool IsStrongRtlClass(BidiClass cls) noexcept {
    return cls == BidiClass::R || cls == BidiClass::AL;
}

[[nodiscard]] constexpr bool IsExplicitIsolateOpen(BidiClass cls) noexcept {
    return cls == BidiClass::LRI || cls == BidiClass::RLI || cls == BidiClass::FSI;
}

[[nodiscard]] constexpr bool IsExplicitBidiFormat(BidiClass cls) noexcept {
    return IsExplicitIsolateOpen(cls) || cls == BidiClass::PDI ||
           cls == BidiClass::LRE || cls == BidiClass::RLE ||
           cls == BidiClass::LRO || cls == BidiClass::RLO || cls == BidiClass::PDF;
}

[[nodiscard]] TextDirection DetectFirstStrongDirectionInRange(Span<const GraphemeClusterSpan> clusters,
                                                              uint32_t startIndex, uint32_t endIndex) noexcept {
    uint32_t isolateDepth = 0;
    for (uint32_t i = startIndex; i < endIndex; ++i) {
        const BidiClass cls = ClassifyBidi(clusters[i].baseCodePoint);
        if (IsExplicitIsolateOpen(cls)) {
            ++isolateDepth;
            continue;
        }
        if (cls == BidiClass::PDI) {
            if (isolateDepth == 0) {
                break;
            }
            --isolateDepth;
            continue;
        }
        if (isolateDepth != 0) {
            continue;
        }
        if (cls == BidiClass::L) {
            return TextDirection::Ltr;
        }
        if (IsStrongRtlClass(cls)) {
            return TextDirection::Rtl;
        }
    }
    return TextDirection::Ltr;
}

[[nodiscard]] constexpr uint8_t LeastGreaterEven(uint8_t level) noexcept {
    return static_cast<uint8_t>((level + 2u) & ~1u);
}

[[nodiscard]] constexpr uint8_t LeastGreaterOdd(uint8_t level) noexcept {
    return static_cast<uint8_t>((level + 1u) | 1u);
}

void ReverseU32Range(uint32_t* data, size_t start, size_t endExclusive) noexcept {
    if (data == nullptr || endExclusive <= start + 1u) {
        return;
    }
    size_t left = start;
    size_t right = endExclusive - 1u;
    while (left < right) {
        const uint32_t tmp = data[left];
        data[left] = data[right];
        data[right] = tmp;
        ++left;
        --right;
    }
}

[[nodiscard]] float DefaultAdvanceForCluster(const GraphemeClusterSpan& cluster,
                                             const ParagraphLayoutOptions& options) noexcept {
    if (cluster.IsLineBreak() || cluster.HasFlag(ClusterFlags::BidiControl)) {
        return 0.0f;
    }
    if (cluster.IsWhitespace()) {
        if (cluster.baseCodePoint == 0x3000u) {
            return options.wideClusterAdvance;
        }
        return options.spaceAdvance;
    }
    if (cluster.IsColorEmoji() || cluster.script == ScriptRunKind::Cjk) {
        return options.wideClusterAdvance;
    }
    return options.defaultClusterAdvance;
}

[[nodiscard]] Result<void> ScanLineBreaksFromClusters(Span<const GraphemeClusterSpan> clusters,
                                                      Array<LineBreakOpportunity>& outOpportunities) noexcept {
    outOpportunities.Clear();
    const size_t count = clusters.Size();
    if (count == 0) {
        return Result<void>::Success();
    }
    if (!outOpportunities.Reserve(count)) {
        return ComplexError(ErrorCode::OutOfMemory, "line-break opportunity allocation");
    }
    for (size_t i = 0; i < count; ++i) {
        const GraphemeClusterSpan& cur = clusters[i];
        const uint32_t nextIdx = static_cast<uint32_t>(i + 1u);
        const uint32_t nextByte = cur.ByteEnd();

        if (cur.IsLineBreak()) {
            if (!outOpportunities.TryPushBack(LineBreakOpportunity{nextByte, nextIdx, LineBreakKind::Mandatory})) {
                return ComplexError(ErrorCode::OutOfMemory, "line-break push");
            }
            continue;
        }
        if (i + 1u >= count) {
            continue;
        }
        const GraphemeClusterSpan& next = clusters[i + 1u];
        if (next.IsLineBreak()) {
            continue;
        }
        // UAX #14 LB11: Never break before or after Word Joiner (WJ).
        if (IsWordJoinerCodePoint(cur.baseCodePoint) || IsWordJoinerCodePoint(next.baseCodePoint)) {
            continue;
        }
        // UAX #14 LB12: Never break after non-breaking glue (NBSP U+00A0, NNBSP U+202F, Figure Space, NB Hyphen).
        if (IsNoBreakGlueCodePoint(cur.baseCodePoint)) {
            continue;
        }
        // Word break after a breakable whitespace run (only at the last breakable whitespace before non-breakable).
        if (IsBreakableWhitespaceCodePoint(cur.baseCodePoint) && !IsBreakableWhitespaceCodePoint(next.baseCodePoint)) {
            if (!outOpportunities.TryPushBack(LineBreakOpportunity{nextByte, nextIdx, LineBreakKind::WordSpace})) {
                return ComplexError(ErrorCode::OutOfMemory, "line-break push");
            }
            continue;
        }
        // UAX #14 LB12a: Do not break before non-breaking glue unless preceded by breakable whitespace.
        if (IsNoBreakGlueCodePoint(next.baseCodePoint)) {
            continue;
        }
        // Hyphen break after hyphen/dash when followed by non-space, non-closing punctuation.
        if (IsHyphenBreakChar(cur.baseCodePoint) && !next.IsWhitespace() &&
            !IsCjkNoBreakBefore(next.baseCodePoint)) {
            if (!outOpportunities.TryPushBack(LineBreakOpportunity{nextByte, nextIdx, LineBreakKind::Hyphen})) {
                return ComplexError(ErrorCode::OutOfMemory, "line-break push");
            }
            continue;
        }
        // CJK break opportunities between/around CJK ideographs and kana/hangul
        // respecting basic opening/closing punctuation constraints.
        const bool curCjk = cur.script == ScriptRunKind::Cjk && !cur.IsWhitespace();
        const bool nextCjk = next.script == ScriptRunKind::Cjk && !next.IsWhitespace();
        const bool curEmoji = cur.IsColorEmoji();
        const bool nextEmoji = next.IsColorEmoji();
        if ((curCjk || nextCjk || curEmoji || nextEmoji) && !cur.IsWhitespace() && !next.IsWhitespace() &&
            !IsCjkNoBreakAfter(cur.baseCodePoint) && !IsCjkNoBreakBefore(next.baseCodePoint)) {
            if (!outOpportunities.TryPushBack(
                    LineBreakOpportunity{nextByte, nextIdx, LineBreakKind::CjkOpportunity})) {
                return ComplexError(ErrorCode::OutOfMemory, "line-break push");
            }
        }
    }
    return Result<void>::Success();
}

} // namespace

// ---------------------------------------------------------------------------
// UTF-8 <-> UTF-16 offset conversion helpers
// ---------------------------------------------------------------------------
Result<uint32_t> MeasureUtf16Length(StringView utf8) noexcept {
    if (utf8.Size() > kMaxParagraphBytes) {
        return ComplexError(ErrorCode::SizeOverflow, "input exceeds paragraph byte limit");
    }
    const Utf8Validation valid = ValidateUtf8(utf8.Data(), utf8.Size());
    if (!valid.IsValid()) {
        return ComplexError(ErrorCode::InvalidEncoding, "invalid UTF-8 sequence",
                            static_cast<uint32_t>(valid.errorOffset));
    }
    const uint8_t* bytes = reinterpret_cast<const uint8_t*>(utf8.Data());
    size_t offset = 0;
    uint32_t utf16Units = 0;
    while (offset < utf8.Size()) {
        const Utf8Decoded decoded = DecodeUtf8(bytes, utf8.Size(), offset);
        if (decoded.error != Utf8Error::Ok) {
            return ComplexError(ErrorCode::InvalidEncoding, "invalid UTF-8 sequence", static_cast<uint32_t>(offset));
        }
        utf16Units += Utf16UnitsForCodePoint(decoded.codePoint);
        offset += decoded.byteLength;
    }
    return Result<uint32_t>::Success(utf16Units);
}

Result<uint32_t> Utf8ByteOffsetToUtf16Offset(StringView utf8, size_t utf8ByteOffset) noexcept {
    if (utf8.Size() > kMaxParagraphBytes) {
        return ComplexError(ErrorCode::SizeOverflow, "input exceeds paragraph byte limit");
    }
    const Utf8Validation valid = ValidateUtf8(utf8.Data(), utf8.Size());
    if (!valid.IsValid()) {
        return ComplexError(ErrorCode::InvalidEncoding, "invalid UTF-8 sequence",
                            static_cast<uint32_t>(valid.errorOffset));
    }
    if (utf8ByteOffset > utf8.Size()) {
        return ComplexError(ErrorCode::InvalidArgument, "UTF-8 byte offset out of range",
                            static_cast<uint32_t>(utf8.Size()));
    }
    const uint8_t* bytes = reinterpret_cast<const uint8_t*>(utf8.Data());
    size_t offset = 0;
    uint32_t utf16Units = 0;
    while (offset < utf8ByteOffset) {
        const Utf8Decoded decoded = DecodeUtf8(bytes, utf8.Size(), offset);
        if (decoded.error != Utf8Error::Ok) {
            return ComplexError(ErrorCode::InvalidEncoding, "invalid UTF-8 sequence", static_cast<uint32_t>(offset));
        }
        if (offset + decoded.byteLength > utf8ByteOffset) {
            return ComplexError(ErrorCode::InvalidArgument, "UTF-8 offset splits multi-byte code point",
                                static_cast<uint32_t>(utf8ByteOffset));
        }
        utf16Units += Utf16UnitsForCodePoint(decoded.codePoint);
        offset += decoded.byteLength;
    }
    return Result<uint32_t>::Success(utf16Units);
}

Result<uint32_t> Utf16OffsetToUtf8ByteOffset(StringView utf8, size_t utf16UnitOffset) noexcept {
    if (utf8.Size() > kMaxParagraphBytes) {
        return ComplexError(ErrorCode::SizeOverflow, "input exceeds paragraph byte limit");
    }
    const Utf8Validation valid = ValidateUtf8(utf8.Data(), utf8.Size());
    if (!valid.IsValid()) {
        return ComplexError(ErrorCode::InvalidEncoding, "invalid UTF-8 sequence",
                            static_cast<uint32_t>(valid.errorOffset));
    }
    const uint8_t* bytes = reinterpret_cast<const uint8_t*>(utf8.Data());
    size_t byteOffset = 0;
    size_t utf16Units = 0;
    while (byteOffset < utf8.Size() && utf16Units < utf16UnitOffset) {
        const Utf8Decoded decoded = DecodeUtf8(bytes, utf8.Size(), byteOffset);
        if (decoded.error != Utf8Error::Ok) {
            return ComplexError(ErrorCode::InvalidEncoding, "invalid UTF-8 sequence",
                                static_cast<uint32_t>(byteOffset));
        }
        const uint32_t units = Utf16UnitsForCodePoint(decoded.codePoint);
        if (utf16Units + units > utf16UnitOffset) {
            return ComplexError(ErrorCode::InvalidArgument, "UTF-16 offset splits surrogate pair",
                                static_cast<uint32_t>(utf16UnitOffset));
        }
        utf16Units += units;
        byteOffset += decoded.byteLength;
    }
    if (utf16Units != utf16UnitOffset) {
        return ComplexError(ErrorCode::InvalidArgument, "UTF-16 offset out of range",
                            static_cast<uint32_t>(utf16Units));
    }
    return Result<uint32_t>::Success(static_cast<uint32_t>(byteOffset));
}

Result<void> BuildUtf8ToUtf16Map(StringView utf8, Array<uint32_t>& outUtf8ToUtf16) noexcept {
    outUtf8ToUtf16.Clear();
    if (utf8.Size() > kMaxParagraphBytes) {
        return ComplexError(ErrorCode::SizeOverflow, "input exceeds paragraph byte limit");
    }
    const Utf8Validation valid = ValidateUtf8(utf8.Data(), utf8.Size());
    if (!valid.IsValid()) {
        return ComplexError(ErrorCode::InvalidEncoding, "invalid UTF-8 sequence",
                            static_cast<uint32_t>(valid.errorOffset));
    }
    if (!outUtf8ToUtf16.Reserve(utf8.Size() + 1u)) {
        return ComplexError(ErrorCode::OutOfMemory, "UTF-8 to UTF-16 map allocation");
    }
    const uint8_t* bytes = reinterpret_cast<const uint8_t*>(utf8.Data());
    size_t offset = 0;
    uint32_t utf16Units = 0;
    while (offset < utf8.Size()) {
        const Utf8Decoded decoded = DecodeUtf8(bytes, utf8.Size(), offset);
        if (decoded.error != Utf8Error::Ok) {
            outUtf8ToUtf16.Clear();
            return ComplexError(ErrorCode::InvalidEncoding, "invalid UTF-8 sequence", static_cast<uint32_t>(offset));
        }
        for (uint32_t b = 0; b < decoded.byteLength; ++b) {
            if (!outUtf8ToUtf16.TryPushBack(utf16Units)) {
                outUtf8ToUtf16.Clear();
                return ComplexError(ErrorCode::OutOfMemory, "UTF-8 to UTF-16 map write");
            }
        }
        utf16Units += Utf16UnitsForCodePoint(decoded.codePoint);
        offset += decoded.byteLength;
    }
    if (!outUtf8ToUtf16.TryPushBack(utf16Units)) {
        outUtf8ToUtf16.Clear();
        return ComplexError(ErrorCode::OutOfMemory, "UTF-8 to UTF-16 map sentinel");
    }
    return Result<void>::Success();
}

// ---------------------------------------------------------------------------
// Extended Grapheme Cluster Iterator (UAX #29 practical subset)
// ---------------------------------------------------------------------------
GraphemeClusterIterator::GraphemeClusterIterator(StringView utf8) noexcept : m_utf8(utf8) {
    if (utf8.Size() > kMaxParagraphBytes) {
        m_hasError = true;
        m_error = ComplexError(ErrorCode::SizeOverflow, "input exceeds paragraph byte limit");
    } else if (utf8.Size() > 0 && utf8.Data() == nullptr) {
        m_hasError = true;
        m_error = ComplexError(ErrorCode::InvalidEncoding, "null UTF-8 data pointer");
    }
}

bool GraphemeClusterIterator::Next(GraphemeClusterSpan& outCluster) noexcept {
    if (m_hasError || m_byteOffset >= m_utf8.Size()) {
        return false;
    }
    const uint8_t* bytes = reinterpret_cast<const uint8_t*>(m_utf8.Data());
    const size_t totalBytes = m_utf8.Size();
    const Utf8Decoded first = DecodeUtf8(bytes, totalBytes, m_byteOffset);
    if (first.error != Utf8Error::Ok) {
        m_hasError = true;
        m_error = ComplexError(ErrorCode::InvalidEncoding, "invalid UTF-8 sequence", m_byteOffset);
        return false;
    }

    GraphemeClusterSpan span{};
    span.clusterIndex = m_clusterIndex;
    span.byteOffset = m_byteOffset;
    span.byteLength = first.byteLength;
    span.utf16Offset = m_utf16Offset;
    span.utf16Length = Utf16UnitsForCodePoint(first.codePoint);
    span.baseCodePoint = first.codePoint;
    span.codePointCount = 1;

    uint32_t cursor = m_byteOffset + first.byteLength;
    uint32_t utf16Cursor = m_utf16Offset + span.utf16Length;
    uint32_t prevCp = first.codePoint;

    uint16_t flags = 0;
    if (first.codePoint >= 0x10000u) {
        flags |= ClusterFlagBits(ClusterFlags::SurrogatePair);
    }
    if (IsControlOrLineBreak(first.codePoint)) {
        flags |= ClusterFlagBits(ClusterFlags::LineBreak);
    }
    if (IsWhitespaceCodePoint(first.codePoint)) {
        flags |= ClusterFlagBits(ClusterFlags::Whitespace);
    }
    if (IsBidiControlCodePoint(first.codePoint)) {
        flags |= ClusterFlagBits(ClusterFlags::BidiControl);
    }
    if (IsRegionalIndicator(first.codePoint)) {
        flags |= ClusterFlagBits(ClusterFlags::RegionalIndicator);
    }

    enum class Gb11State : uint8_t { None = 0, ExtPict, ExtPictZwj };
    enum class Gb9cState : uint8_t { None = 0, Consonant, ConsonantLinker };

    Gb11State gb11State = IsExtendedPictographic(first.codePoint) ? Gb11State::ExtPict : Gb11State::None;
    Gb9cState gb9cState = IsIndicConjunctConsonant(first.codePoint) ? Gb9cState::Consonant : Gb9cState::None;
    bool colorEmoji = IsDefaultEmojiPresentation(first.codePoint);
    bool sawTextVs15 = false;
    bool sawEmojiVs16 = false;
    bool sawKeycap = false;
    uint32_t riCount = IsRegionalIndicator(first.codePoint) ? 1u : 0u;

    // GB3: CR x LF stays one cluster, then immediately breaks (GB4).
    if (first.codePoint == 0x000Du) {
        if (cursor < totalBytes) {
            const Utf8Decoded peek = DecodeUtf8(bytes, totalBytes, cursor);
            if (peek.error != Utf8Error::Ok) {
                m_hasError = true;
                m_error = ComplexError(ErrorCode::InvalidEncoding, "invalid UTF-8 sequence", cursor);
                return false;
            }
            if (peek.codePoint == 0x000Au) {
                cursor += peek.byteLength;
                utf16Cursor += Utf16UnitsForCodePoint(peek.codePoint);
                span.byteLength += peek.byteLength;
                span.utf16Length += Utf16UnitsForCodePoint(peek.codePoint);
                ++span.codePointCount;
            }
        }
        span.flags = flags;
        span.script = ScriptRunKind::Common;
        m_byteOffset = cursor;
        m_utf16Offset = utf16Cursor;
        ++m_clusterIndex;
        outCluster = span;
        return true;
    }

    // GB4: Break immediately after Control / LF / CR.
    if (IsGraphemeControl(first.codePoint) || IsControlOrLineBreak(first.codePoint)) {
        span.flags = flags;
        span.script = ClassifyScript(span.baseCodePoint, span.flags);
        m_byteOffset = cursor;
        m_utf16Offset = utf16Cursor;
        ++m_clusterIndex;
        outCluster = span;
        return true;
    }

    while (cursor < totalBytes) {
        const Utf8Decoded next = DecodeUtf8(bytes, totalBytes, cursor);
        if (next.error != Utf8Error::Ok) {
            m_hasError = true;
            m_error = ComplexError(ErrorCode::InvalidEncoding, "invalid UTF-8 sequence", cursor);
            return false;
        }
        const uint32_t cp = next.codePoint;

        // GB5: Break before Control / CR / LF.
        if (IsGraphemeControl(cp) || IsControlOrLineBreak(cp)) {
            break;
        }

        bool join = false;
        // GB9b: Prepend x non-control.
        if (IsGraphemePrepend(prevCp)) {
            join = true;
        }
        // GB6..GB8: Hangul syllable sequences.
        else if (IsHangulL(prevCp) && (IsHangulL(cp) || IsHangulV(cp) || IsHangulLV(cp) || IsHangulLVT(cp))) {
            join = true;
        } else if ((IsHangulLV(prevCp) || IsHangulV(prevCp)) && (IsHangulV(cp) || IsHangulT(cp))) {
            join = true;
        } else if ((IsHangulLVT(prevCp) || IsHangulT(prevCp)) && IsHangulT(cp)) {
            join = true;
        }
        // GB9: x (Extend | ZWJ).
        else if (IsGraphemeExtend(cp) || cp == 0x200Du) {
            join = true;
        }
        // GB9c: Indic conjunct break (Consonant [Extend Linker]* Linker [Extend Linker]* x Consonant).
        else if (gb9cState == Gb9cState::ConsonantLinker && IsIndicConjunctConsonant(cp)) {
            join = true;
        }
        // GB11: ExtPict Extend* ZWJ x ExtPict.
        else if (gb11State == Gb11State::ExtPictZwj && IsExtendedPictographic(cp)) {
            join = true;
            colorEmoji = true;
        }
        // GB12/GB13: Regional Indicator pair (exactly 2 adjacent RIs per flag cluster).
        else if (riCount == 1u && IsRegionalIndicator(prevCp) && IsRegionalIndicator(cp)) {
            join = true;
            colorEmoji = true;
        }

        if (!join) {
            break;
        }

        cursor += next.byteLength;
        utf16Cursor += Utf16UnitsForCodePoint(cp);
        span.byteLength += next.byteLength;
        span.utf16Length += Utf16UnitsForCodePoint(cp);
        if (span.codePointCount < UINT16_MAX) {
            ++span.codePointCount;
        }
        if (cp >= 0x10000u) {
            flags |= ClusterFlagBits(ClusterFlags::SurrogatePair);
        }
        if (IsCombiningMark(cp)) {
            flags |= ClusterFlagBits(ClusterFlags::HasCombiningMarks);
            if (span.combiningMarkCount < UINT16_MAX) {
                ++span.combiningMarkCount;
            }
            if (cp == 0x20E3u) {
                sawKeycap = true;
            }
        }
        if (IsVariationSelector(cp)) {
            flags |= ClusterFlagBits(ClusterFlags::HasVariationSelector);
            if (cp == 0xFE0Fu) {
                sawEmojiVs16 = true;
                sawTextVs15 = false;
            } else if (cp == 0xFE0Eu) {
                sawTextVs15 = true;
                sawEmojiVs16 = false;
            }
        }
        if (IsEmojiModifier(cp)) {
            colorEmoji = true;
        }
        if (cp == 0x200Du) {
            flags |= ClusterFlagBits(ClusterFlags::HasZwj);
        }
        // Advance UAX #29 GB11 state machine.
        if (IsExtendedPictographic(cp)) {
            gb11State = Gb11State::ExtPict;
        } else if (cp == 0x200Du) {
            gb11State = (gb11State == Gb11State::ExtPict) ? Gb11State::ExtPictZwj : Gb11State::None;
        } else if (IsGraphemeExtend(cp)) {
            gb11State = (gb11State == Gb11State::ExtPict) ? Gb11State::ExtPict : Gb11State::None;
        } else {
            gb11State = Gb11State::None;
        }
        // Advance UAX #29 GB9c state machine.
        if (IsIndicConjunctConsonant(cp)) {
            gb9cState = Gb9cState::Consonant;
        } else if (IsIndicConjunctLinker(cp)) {
            gb9cState = (gb9cState != Gb9cState::None) ? Gb9cState::ConsonantLinker : Gb9cState::None;
        } else if (IsIndicConjunctExtend(cp)) {
            // Preserve Consonant / ConsonantLinker across InCB=Extend (combining marks, ZWNJ, ZWJ).
        } else {
            gb9cState = Gb9cState::None;
        }
        // Advance UAX #29 GB12/GB13 regional indicator pairing counter.
        if (IsRegionalIndicator(cp)) {
            riCount = (riCount == 1u && IsRegionalIndicator(prevCp)) ? 2u : 1u;
        } else {
            riCount = 0u;
        }
        prevCp = cp;
    }

    if (sawKeycap || sawEmojiVs16 || (colorEmoji && !sawTextVs15)) {
        flags |= ClusterFlagBits(ClusterFlags::ColorEmoji);
    }
    span.flags = flags;
    span.script = ClassifyScript(span.baseCodePoint, span.flags);

    m_byteOffset = cursor;
    m_utf16Offset = utf16Cursor;
    ++m_clusterIndex;
    outCluster = span;
    return true;
}

Result<void> SegmentGraphemeClusters(StringView utf8, Array<GraphemeClusterSpan>& outClusters) noexcept {
    outClusters.Clear();
    if (utf8.Size() > kMaxParagraphBytes) {
        return ComplexError(ErrorCode::SizeOverflow, "input exceeds paragraph byte limit");
    }
    const Utf8Validation valid = ValidateUtf8(utf8.Data(), utf8.Size());
    if (!valid.IsValid()) {
        return ComplexError(ErrorCode::InvalidEncoding, "invalid UTF-8 sequence",
                            static_cast<uint32_t>(valid.errorOffset));
    }
    if (utf8.IsEmpty()) {
        return Result<void>::Success();
    }
    // Count clusters first so we perform exactly one Reserve with minimal memory footprint.
    uint32_t clusterCount = 0;
    {
        GraphemeClusterIterator counter(utf8);
        GraphemeClusterSpan dummy{};
        while (counter.Next(dummy)) {
            ++clusterCount;
        }
        if (counter.HasError()) {
            return counter.LastError();
        }
    }
    if (!outClusters.Reserve(clusterCount)) {
        return ComplexError(ErrorCode::OutOfMemory, "grapheme cluster array allocation");
    }
    GraphemeClusterIterator iter(utf8);
    GraphemeClusterSpan span{};
    while (iter.Next(span)) {
        if (!outClusters.TryPushBack(span)) {
            outClusters.Clear();
            return ComplexError(ErrorCode::OutOfMemory, "grapheme cluster push");
        }
    }
    if (iter.HasError()) {
        outClusters.Clear();
        return iter.LastError();
    }
    return Result<void>::Success();
}

// ---------------------------------------------------------------------------
// Line-break opportunity scanner
// ---------------------------------------------------------------------------
Result<void> ScanLineBreakOpportunities(StringView utf8, Array<LineBreakOpportunity>& outOpportunities) noexcept {
    outOpportunities.Clear();
    if (utf8.Size() > kMaxParagraphBytes) {
        return ComplexError(ErrorCode::SizeOverflow, "input exceeds paragraph byte limit");
    }
    const Utf8Validation valid = ValidateUtf8(utf8.Data(), utf8.Size());
    if (!valid.IsValid()) {
        return ComplexError(ErrorCode::InvalidEncoding, "invalid UTF-8 sequence",
                            static_cast<uint32_t>(valid.errorOffset));
    }
    if (utf8.IsEmpty()) {
        return Result<void>::Success();
    }
    Array<GraphemeClusterSpan> clusters(outOpportunities.GetAllocator());
    auto seg = SegmentGraphemeClusters(utf8, clusters);
    if (!seg) {
        return seg.GetError();
    }
    return ScanLineBreaksFromClusters(clusters.AsSpan(), outOpportunities);
}

// ---------------------------------------------------------------------------
// BiDi direction, levels & visual-run ordering helpers
// ---------------------------------------------------------------------------
TextDirection ResolveParagraphDirection(StringView utf8, TextDirection requested) noexcept {
    if (requested == TextDirection::Ltr || requested == TextDirection::Rtl) {
        return requested;
    }
    if (utf8.IsEmpty() || utf8.Data() == nullptr) {
        return TextDirection::Ltr;
    }
    const uint8_t* bytes = reinterpret_cast<const uint8_t*>(utf8.Data());
    size_t offset = 0;
    uint32_t isolateDepth = 0;
    while (offset < utf8.Size()) {
        const Utf8Decoded decoded = DecodeUtf8(bytes, utf8.Size(), offset);
        if (decoded.error != Utf8Error::Ok) {
            return TextDirection::Ltr;
        }
        offset += decoded.byteLength;
        const BidiClass cls = ClassifyBidi(decoded.codePoint);
        if (IsExplicitIsolateOpen(cls)) {
            ++isolateDepth;
            continue;
        }
        if (cls == BidiClass::PDI) {
            if (isolateDepth > 0) {
                --isolateDepth;
            }
            continue;
        }
        if (isolateDepth != 0) {
            continue;
        }
        if (cls == BidiClass::L) {
            return TextDirection::Ltr;
        }
        if (IsStrongRtlClass(cls)) {
            return TextDirection::Rtl;
        }
    }
    return TextDirection::Ltr;
}

Result<void> ResolveBidiLevels(Span<const GraphemeClusterSpan> clusters, TextDirection baseDirection,
                               Array<uint8_t>& outLevels) noexcept {
    outLevels.Clear();
    const size_t count = clusters.Size();
    if (count == 0) {
        return Result<void>::Success();
    }
    if (!outLevels.Reserve(count)) {
        return ComplexError(ErrorCode::OutOfMemory, "BiDi levels array allocation");
    }
    const AllocatorContext allocator = outLevels.GetAllocator();
    Array<BidiClass> types(allocator);
    if (!types.Reserve(count)) {
        return ComplexError(ErrorCode::OutOfMemory, "BiDi class scratch allocation");
    }

    TextDirection resolvedBase = baseDirection;
    if (resolvedBase == TextDirection::Auto) {
        resolvedBase = DetectFirstStrongDirectionInRange(clusters, 0, static_cast<uint32_t>(count));
    }
    const uint8_t paragraphLevel = resolvedBase == TextDirection::Rtl ? 1u : 0u;

    struct StatusEntry {
        uint8_t level = 0;
        uint8_t overrideDir = 0; // 0 = neutral, 1 = L, 2 = R
        bool isolate = false;
    };
    FixedArray<StatusEntry, kMaxBidiDepth + 2> stack{};
    uint32_t stackTop = 0;
    stack[0] = StatusEntry{paragraphLevel, 0, false};
    uint32_t overflowIsolateCount = 0;
    uint32_t overflowEmbeddingCount = 0;
    uint32_t validIsolateCount = 0;

    // Pass 1: Explicit embeddings, overrides, and isolates (UAX #9 X1..X8).
    for (size_t i = 0; i < count; ++i) {
        const BidiClass raw = ClassifyBidi(clusters[i].baseCodePoint);
        uint8_t level = stack[stackTop].level;
        BidiClass effective = raw;

        if (raw == BidiClass::B) {
            stackTop = 0;
            stack[0] = StatusEntry{paragraphLevel, 0, false};
            overflowIsolateCount = 0;
            overflowEmbeddingCount = 0;
            validIsolateCount = 0;
            level = paragraphLevel;
            effective = BidiClass::B;
        } else if (raw == BidiClass::LRE || raw == BidiClass::RLE || raw == BidiClass::LRO || raw == BidiClass::RLO) {
            const bool rtl = (raw == BidiClass::RLE || raw == BidiClass::RLO);
            const uint8_t nextLevel = rtl ? LeastGreaterOdd(level) : LeastGreaterEven(level);
            if (nextLevel <= kMaxBidiDepth && overflowIsolateCount == 0 && overflowEmbeddingCount == 0) {
                ++stackTop;
                const uint8_t overrideDir = (raw == BidiClass::LRO) ? 1u : (raw == BidiClass::RLO ? 2u : 0u);
                stack[stackTop] = StatusEntry{nextLevel, overrideDir, false};
                level = nextLevel;
            } else if (overflowIsolateCount == 0) {
                ++overflowEmbeddingCount;
            }
            effective = BidiClass::ON;
        } else if (IsExplicitIsolateOpen(raw)) {
            // The isolate initiator itself stays at the outer level before pushing the inner level.
            if (stack[stackTop].overrideDir == 1u) {
                effective = BidiClass::L;
            } else if (stack[stackTop].overrideDir == 2u) {
                effective = BidiClass::R;
            } else {
                effective = BidiClass::ON;
            }
            bool rtl = (raw == BidiClass::RLI);
            if (raw == BidiClass::FSI) {
                rtl = DetectFirstStrongDirectionInRange(clusters, static_cast<uint32_t>(i + 1u),
                                                        static_cast<uint32_t>(count)) == TextDirection::Rtl;
            }
            const uint8_t nextLevel = rtl ? LeastGreaterOdd(level) : LeastGreaterEven(level);
            if (nextLevel <= kMaxBidiDepth && overflowIsolateCount == 0 && overflowEmbeddingCount == 0) {
                ++validIsolateCount;
                ++stackTop;
                stack[stackTop] = StatusEntry{nextLevel, 0, true};
            } else {
                ++overflowIsolateCount;
            }
        } else if (raw == BidiClass::PDI) {
            if (overflowIsolateCount > 0) {
                --overflowIsolateCount;
            } else if (validIsolateCount > 0) {
                overflowEmbeddingCount = 0;
                while (stackTop > 0 && !stack[stackTop].isolate) {
                    --stackTop;
                }
                if (stackTop > 0) {
                    --stackTop;
                }
                --validIsolateCount;
            }
            level = stack[stackTop].level;
            effective = stack[stackTop].overrideDir == 1u
                            ? BidiClass::L
                            : (stack[stackTop].overrideDir == 2u ? BidiClass::R : BidiClass::ON);
        } else if (raw == BidiClass::PDF) {
            if (overflowIsolateCount == 0) {
                if (overflowEmbeddingCount > 0) {
                    --overflowEmbeddingCount;
                } else if (stackTop > 0 && !stack[stackTop].isolate) {
                    --stackTop;
                }
            }
            level = stack[stackTop].level;
            effective = BidiClass::ON;
        } else {
            if (stack[stackTop].overrideDir == 1u) {
                effective = BidiClass::L;
            } else if (stack[stackTop].overrideDir == 2u) {
                effective = BidiClass::R;
            }
        }

        if (!outLevels.TryPushBack(level) || !types.TryPushBack(effective)) {
            outLevels.Clear();
            return ComplexError(ErrorCode::OutOfMemory, "BiDi level push");
        }
    }

    // Pass 2: Weak & Neutral resolution per contiguous embedding-level run (W2..W7, N1..N2, I1..I2).
    size_t runStart = 0;
    while (runStart < count) {
        if (types[runStart] == BidiClass::B) {
            // Paragraph / hard line separators stay at paragraphLevel and never bleed into the next line's run.
            ++runStart;
            continue;
        }
        const uint8_t runLevel = outLevels[runStart];
        const BidiClass embedDir = (runLevel & 1u) != 0 ? BidiClass::R : BidiClass::L;
        size_t runEnd = runStart + 1u;
        while (runEnd < count && outLevels[runEnd] == runLevel && types[runEnd] != BidiClass::B) {
            ++runEnd;
        }

        // W2/W3: Convert EN to AN after AL; convert AL to R.
        BidiClass prevStrong = embedDir;
        for (size_t i = runStart; i < runEnd; ++i) {
            if (types[i] == BidiClass::L || types[i] == BidiClass::R || types[i] == BidiClass::AL) {
                prevStrong = types[i];
            } else if (types[i] == BidiClass::EN && prevStrong == BidiClass::AL) {
                types[i] = BidiClass::AN;
            }
        }
        for (size_t i = runStart; i < runEnd; ++i) {
            if (types[i] == BidiClass::AL) {
                types[i] = BidiClass::R;
            }
        }

        // W4: Single ES between EN and EN becomes EN; single CS between same numeric types adopts that type.
        for (size_t i = runStart + 1u; i + 1u < runEnd; ++i) {
            if (types[i] == BidiClass::ES && types[i - 1u] == BidiClass::EN && types[i + 1u] == BidiClass::EN) {
                types[i] = BidiClass::EN;
            } else if (types[i] == BidiClass::CS &&
                       ((types[i - 1u] == BidiClass::EN && types[i + 1u] == BidiClass::EN) ||
                        (types[i - 1u] == BidiClass::AN && types[i + 1u] == BidiClass::AN))) {
                types[i] = types[i - 1u];
            }
        }

        // W5: ET adjacent to EN becomes EN.
        for (size_t i = runStart; i < runEnd; ++i) {
            if (types[i] != BidiClass::ET) {
                continue;
            }
            size_t etEnd = i + 1u;
            while (etEnd < runEnd && types[etEnd] == BidiClass::ET) {
                ++etEnd;
            }
            const bool prevEn = i > runStart && types[i - 1u] == BidiClass::EN;
            const bool nextEn = etEnd < runEnd && types[etEnd] == BidiClass::EN;
            if (prevEn || nextEn) {
                for (size_t j = i; j < etEnd; ++j) {
                    types[j] = BidiClass::EN;
                }
            }
            i = etEnd - 1u;
        }

        // W6: Remaining ES/ET/CS become ON.
        for (size_t i = runStart; i < runEnd; ++i) {
            if (types[i] == BidiClass::ES || types[i] == BidiClass::ET || types[i] == BidiClass::CS) {
                types[i] = BidiClass::ON;
            }
        }

        // W7: EN after strong L becomes L.
        prevStrong = embedDir;
        for (size_t i = runStart; i < runEnd; ++i) {
            if (types[i] == BidiClass::L || types[i] == BidiClass::R) {
                prevStrong = types[i];
            } else if (types[i] == BidiClass::EN && prevStrong == BidiClass::L) {
                types[i] = BidiClass::L;
            }
        }

        // N1/N2: Resolve neutrals (WS / ON) using neighboring strong directions (EN/AN count as R for N1).
        for (size_t i = runStart; i < runEnd; ++i) {
            if (types[i] != BidiClass::WS && types[i] != BidiClass::ON) {
                continue;
            }
            size_t nEnd = i + 1u;
            while (nEnd < runEnd && (types[nEnd] == BidiClass::WS || types[nEnd] == BidiClass::ON)) {
                ++nEnd;
            }
            BidiClass leftDir = embedDir;
            if (i > runStart) {
                const BidiClass p = types[i - 1u];
                leftDir = (p == BidiClass::L) ? BidiClass::L : BidiClass::R;
            }
            BidiClass rightDir = embedDir;
            if (nEnd < runEnd) {
                const BidiClass n = types[nEnd];
                rightDir = (n == BidiClass::L) ? BidiClass::L : BidiClass::R;
            }
            const BidiClass resolved = (leftDir == rightDir) ? leftDir : embedDir;
            for (size_t j = i; j < nEnd; ++j) {
                types[j] = resolved;
            }
            i = nEnd - 1u;
        }

        // I1/I2: Resolve implicit levels.
        for (size_t i = runStart; i < runEnd; ++i) {
            if ((runLevel & 1u) == 0u) {
                if (types[i] == BidiClass::R) {
                    outLevels[i] = static_cast<uint8_t>(runLevel + 1u);
                } else if (types[i] == BidiClass::AN || types[i] == BidiClass::EN) {
                    outLevels[i] = static_cast<uint8_t>(runLevel + 2u);
                }
            } else {
                if (types[i] == BidiClass::L || types[i] == BidiClass::EN || types[i] == BidiClass::AN) {
                    outLevels[i] = static_cast<uint8_t>(runLevel + 1u);
                }
            }
        }

        runStart = runEnd;
    }

    return Result<void>::Success();
}

Result<void> OrderVisualClusters(Span<const uint8_t> levels, Span<const GraphemeClusterSpan> clusters,
                                 uint32_t startCluster, uint32_t clusterCount, TextDirection baseDirection,
                                 Array<uint32_t>& outVisualToLogical) noexcept {
    outVisualToLogical.Clear();
    if (startCluster > levels.Size() || clusterCount > levels.Size() - startCluster ||
        startCluster > clusters.Size() || clusterCount > clusters.Size() - startCluster) {
        return ComplexError(ErrorCode::InvalidArgument, "visual ordering range out of bounds");
    }
    if (clusterCount == 0) {
        return Result<void>::Success();
    }
    if (!outVisualToLogical.Reserve(clusterCount)) {
        return ComplexError(ErrorCode::OutOfMemory, "visual cluster order array allocation");
    }
    Array<uint8_t> lineLevels(outVisualToLogical.GetAllocator());
    if (!lineLevels.Reserve(clusterCount)) {
        return ComplexError(ErrorCode::OutOfMemory, "line BiDi levels scratch allocation");
    }
    const uint8_t paragraphLevel = baseDirection == TextDirection::Rtl ? 1u : 0u;
    for (uint32_t i = 0; i < clusterCount; ++i) {
        if (!outVisualToLogical.TryPushBack(startCluster + i) || !lineLevels.TryPushBack(levels[startCluster + i])) {
            outVisualToLogical.Clear();
            return ComplexError(ErrorCode::OutOfMemory, "visual cluster order init");
        }
    }

    // UAX #9 L1: Reset trailing whitespace (WS), line breaks (B), and explicit isolate/format controls
    // at the end of the line back to the paragraph embedding level (CS like NBSP/NNBSP is preserved).
    for (uint32_t i = clusterCount; i > 0; --i) {
        const GraphemeClusterSpan& cl = clusters[startCluster + i - 1u];
        const BidiClass cls = ClassifyBidi(cl.baseCodePoint);
        if (cl.IsLineBreak() || cls == BidiClass::WS || IsExplicitBidiFormat(cls)) {
            lineLevels[i - 1u] = paragraphLevel;
        } else {
            break;
        }
    }

    // UAX #9 L2: From the highest level down to the lowest odd level, reverse
    // every contiguous sequence of characters at that level or higher.
    uint8_t maxLevel = 0;
    uint8_t minOddLevel = 255;
    for (uint32_t i = 0; i < clusterCount; ++i) {
        const uint8_t lv = lineLevels[i];
        if (lv > maxLevel) {
            maxLevel = lv;
        }
        if ((lv & 1u) != 0u && lv < minOddLevel) {
            minOddLevel = lv;
        }
    }
    if (minOddLevel <= maxLevel) {
        for (uint32_t lv = maxLevel; lv >= minOddLevel; --lv) {
            uint32_t i = 0;
            while (i < clusterCount) {
                if (lineLevels[i] < lv) {
                    ++i;
                    continue;
                }
                uint32_t end = i + 1u;
                while (end < clusterCount && lineLevels[end] >= lv) {
                    ++end;
                }
                ReverseU32Range(outVisualToLogical.Data(), i, end);
                // Keep lineLevels aligned with outVisualToLogical for subsequent lower-level passes.
                size_t left = i;
                size_t right = end - 1u;
                while (left < right) {
                    const uint8_t tmp = lineLevels[left];
                    lineLevels[left] = lineLevels[right];
                    lineLevels[right] = tmp;
                    ++left;
                    --right;
                }
                i = end;
            }
            if (lv == 0) {
                break;
            }
        }
    }
    return Result<void>::Success();
}

// ---------------------------------------------------------------------------
// ParagraphLayoutResult navigation, hit-test & selection geometry
// ---------------------------------------------------------------------------
uint32_t ParagraphLayoutResult::ClampToClusterBoundary(size_t byteOffset, bool roundUp) const noexcept {
    if (byteOffset == 0 || clusters.IsEmpty()) {
        return 0;
    }
    if (byteOffset >= textByteLength) {
        return textByteLength;
    }
    size_t low = 0;
    size_t high = clusters.Size();
    while (low < high) {
        const size_t mid = low + (high - low) / 2u;
        const GraphemeClusterSpan& cl = clusters[mid];
        if (byteOffset < cl.byteOffset) {
            high = mid;
        } else if (byteOffset >= cl.ByteEnd()) {
            low = mid + 1u;
        } else {
            if (byteOffset == cl.byteOffset) {
                return cl.byteOffset;
            }
            return roundUp ? cl.ByteEnd() : cl.byteOffset;
        }
    }
    return textByteLength;
}

uint32_t ParagraphLayoutResult::LogicalClusterFromByteOffset(size_t byteOffset) const noexcept {
    if (clusters.IsEmpty()) {
        return 0;
    }
    if (byteOffset >= textByteLength) {
        return static_cast<uint32_t>(clusters.Size());
    }
    size_t low = 0;
    size_t high = clusters.Size();
    while (low < high) {
        const size_t mid = low + (high - low) / 2u;
        const GraphemeClusterSpan& cl = clusters[mid];
        if (byteOffset < cl.byteOffset) {
            high = mid;
        } else if (byteOffset >= cl.ByteEnd()) {
            low = mid + 1u;
        } else {
            return static_cast<uint32_t>(mid);
        }
    }
    return static_cast<uint32_t>(clusters.Size());
}

uint32_t ParagraphLayoutResult::LogicalToVisualCluster(uint32_t logicalClusterIndex) const noexcept {
    if (logicalClusterIndex >= logicalToVisualClusters.Size()) {
        return kInvalidIndex;
    }
    return logicalToVisualClusters[logicalClusterIndex];
}

uint32_t ParagraphLayoutResult::VisualToLogicalCluster(uint32_t visualSlotIndex) const noexcept {
    if (visualSlotIndex >= visualToLogicalClusters.Size()) {
        return kInvalidIndex;
    }
    return visualToLogicalClusters[visualSlotIndex];
}

CaretPosition ParagraphLayoutResult::ResolveCaret(size_t byteOffset, CaretAffinity affinity) const noexcept {
    CaretPosition caret{};
    caret.affinity = affinity;
    caret.height = lineHeight;
    caret.bidiLevel = resolvedDirection == TextDirection::Rtl ? 1u : 0u;
    caret.isRtl = resolvedDirection == TextDirection::Rtl;

    if (lines.IsEmpty()) {
        return caret;
    }
    if (clusters.IsEmpty()) {
        const ParagraphLine& line0 = lines[0];
        caret.lineIndex = 0;
        caret.y = line0.y;
        caret.height = line0.height;
        caret.x = 0.0f;
        return caret;
    }

    const uint32_t clamped = ClampToClusterBoundary(byteOffset, false);
    caret.byteOffset = clamped;

    if (clamped >= textByteLength) {
        caret.utf16Offset = textUtf16Length;
        caret.clusterIndex = static_cast<uint32_t>(clusters.Size());
        const ParagraphLine& lastLine = lines[lines.Size() - 1u];
        caret.lineIndex = lastLine.lineIndex;
        caret.y = lastLine.y;
        caret.height = lastLine.height;
        if (lastLine.logicalClusterCount == 0) {
            caret.x = 0.0f;
        } else {
            const GraphemeClusterSpan& lastCl = clusters[clusters.Size() - 1u];
            caret.x = lastCl.trailingX;
            caret.bidiLevel = lastCl.bidiLevel;
            caret.isRtl = lastCl.IsRtl();
        }
        return caret;
    }

    const uint32_t clusterIdx = LogicalClusterFromByteOffset(clamped);
    // If affinity is Trailing and there is a previous cluster on the same or prior line,
    // place the visual caret on the trailing edge of the preceding cluster (unless it was a hard break).
    if (affinity == CaretAffinity::Trailing && clusterIdx > 0) {
        const GraphemeClusterSpan& prev = clusters[clusterIdx - 1u];
        if (!prev.IsLineBreak()) {
            const ParagraphLine& prevLine = lines[prev.lineIndex];
            caret.clusterIndex = clusterIdx;
            caret.utf16Offset = clusters[clusterIdx].utf16Offset;
            caret.lineIndex = prev.lineIndex;
            caret.x = prev.trailingX;
            caret.y = prevLine.y;
            caret.height = prevLine.height;
            caret.bidiLevel = prev.bidiLevel;
            caret.isRtl = prev.IsRtl();
            return caret;
        }
    }

    const GraphemeClusterSpan& cl = clusters[clusterIdx];
    const ParagraphLine& line = lines[cl.lineIndex];
    caret.clusterIndex = clusterIdx;
    caret.utf16Offset = cl.utf16Offset;
    caret.lineIndex = cl.lineIndex;
    caret.x = cl.leadingX;
    caret.y = line.y;
    caret.height = line.height;
    caret.bidiLevel = cl.bidiLevel;
    caret.isRtl = cl.IsRtl();
    return caret;
}

CaretPosition ParagraphLayoutResult::MoveCaretLogical(const CaretPosition& current,
                                                      int32_t clusterDelta) const noexcept {
    const uint32_t count = ClusterCount();
    const uint32_t curIdx = current.clusterIndex <= count ? current.clusterIndex : count;
    int64_t nextIdx = static_cast<int64_t>(curIdx) + static_cast<int64_t>(clusterDelta);
    if (nextIdx < 0) {
        nextIdx = 0;
    } else if (nextIdx > static_cast<int64_t>(count)) {
        nextIdx = static_cast<int64_t>(count);
    }
    const uint32_t targetByte =
        nextIdx >= static_cast<int64_t>(count) ? textByteLength : clusters[static_cast<size_t>(nextIdx)].byteOffset;
    return ResolveCaret(targetByte, CaretAffinity::Leading);
}

CaretPosition ParagraphLayoutResult::MoveCaretVisual(const CaretPosition& current, int32_t visualDelta) const noexcept {
    if (clusters.IsEmpty() || lines.IsEmpty() || visualDelta == 0) {
        return ResolveCaret(current.byteOffset, current.affinity);
    }
    const uint32_t lineCount = static_cast<uint32_t>(lines.Size());
    uint32_t lineIdx = current.lineIndex < lineCount ? current.lineIndex : lineCount - 1u;

    auto isVisibleCluster = [](const GraphemeClusterSpan& cl) noexcept -> bool {
        return !cl.IsLineBreak() && !(cl.HasFlag(ClusterFlags::BidiControl) && cl.advance <= 0.0f);
    };

    auto visibleCountForLine = [&](uint32_t li) noexcept -> uint32_t {
        const ParagraphLine& ln = lines[li];
        uint32_t visCount = 0;
        for (uint32_t v = 0; v < ln.visualClusterCount; ++v) {
            if (isVisibleCluster(clusters[visualToLogicalClusters[ln.visualClusterStart + v]])) {
                ++visCount;
            }
        }
        return visCount;
    };

    auto nthVisibleCluster = [&](uint32_t li, uint32_t targetIdx) noexcept -> const GraphemeClusterSpan* {
        const ParagraphLine& ln = lines[li];
        uint32_t seen = 0;
        for (uint32_t v = 0; v < ln.visualClusterCount; ++v) {
            const GraphemeClusterSpan& cl = clusters[visualToLogicalClusters[ln.visualClusterStart + v]];
            if (!isVisibleCluster(cl)) {
                continue;
            }
            if (seen == targetIdx) {
                return &cl;
            }
            ++seen;
        }
        return nullptr;
    };

    auto caretForLineStop = [&](uint32_t li, uint32_t stopIdx) noexcept -> CaretPosition {
        const ParagraphLine& ln = lines[li];
        const uint32_t visCount = visibleCountForLine(li);
        if (visCount == 0) {
            return ResolveCaret(ln.byteOffset, CaretAffinity::Leading);
        }
        if (stopIdx < visCount) {
            const GraphemeClusterSpan* cl = nthVisibleCluster(li, stopIdx);
            if (cl == nullptr) {
                return ResolveCaret(ln.byteOffset, CaretAffinity::Leading);
            }
            if (cl->IsRtl()) {
                return ResolveCaret(cl->ByteEnd(), CaretAffinity::Trailing);
            }
            return ResolveCaret(cl->byteOffset, CaretAffinity::Leading);
        }
        const GraphemeClusterSpan* rightMost = nthVisibleCluster(li, visCount - 1u);
        if (rightMost == nullptr) {
            return ResolveCaret(ln.byteOffset, CaretAffinity::Leading);
        }
        if (rightMost->IsRtl()) {
            return ResolveCaret(rightMost->byteOffset, CaretAffinity::Leading);
        }
        return ResolveCaret(rightMost->ByteEnd(), CaretAffinity::Trailing);
    };

    // Locate the closest visual stop [0..visCount] on current line to current.x,
    // breaking equal-X ties by exact (byteOffset, affinity) so zero-advance clusters never stall.
    uint32_t curVisCount = visibleCountForLine(lineIdx);
    uint32_t stopIdx = 0;
    if (curVisCount > 0) {
        float bestDist = 1.0e30f;
        for (uint32_t s = 0; s <= curVisCount; ++s) {
            const CaretPosition cand = caretForLineStop(lineIdx, s);
            const float dist = fabsf(cand.x - current.x);
            if (cand.byteOffset == current.byteOffset && cand.affinity == current.affinity && dist <= 1.0e-3f) {
                stopIdx = s;
                break;
            }
            const bool better = (dist + 1.0e-4f < bestDist) ||
                                (fabsf(dist - bestDist) <= 1.0e-4f && cand.byteOffset == current.byteOffset);
            if (better) {
                bestDist = dist;
                stopIdx = s;
            }
        }
    }

    int32_t remaining = visualDelta;
    while (remaining > 0) {
        if (stopIdx < curVisCount) {
            ++stopIdx;
            --remaining;
        } else if (lineIdx + 1u < lineCount) {
            ++lineIdx;
            curVisCount = visibleCountForLine(lineIdx);
            stopIdx = 0;
            --remaining;
        } else {
            break;
        }
    }
    while (remaining < 0) {
        if (stopIdx > 0) {
            --stopIdx;
            ++remaining;
        } else if (lineIdx > 0) {
            --lineIdx;
            curVisCount = visibleCountForLine(lineIdx);
            stopIdx = curVisCount;
            ++remaining;
        } else {
            break;
        }
    }
    return caretForLineStop(lineIdx, stopIdx);
}

CaretPosition ParagraphLayoutResult::HitTestPoint(float x, float y) const noexcept {
    if (lines.IsEmpty() || clusters.IsEmpty()) {
        return ResolveCaret(0, CaretAffinity::Leading);
    }
    if (!isfinite(x)) {
        x = 0.0f;
    }
    if (!isfinite(y)) {
        y = 0.0f;
    }

    // Select line by Y coordinate (clamping above first line and below last line).
    uint32_t lineIdx = 0;
    if (y <= lines[0].y) {
        lineIdx = 0;
    } else if (y >= lines[lines.Size() - 1u].y + lines[lines.Size() - 1u].height) {
        lineIdx = static_cast<uint32_t>(lines.Size() - 1u);
    } else {
        for (uint32_t i = 0; i < lines.Size(); ++i) {
            if (y >= lines[i].y && y < lines[i].y + lines[i].height) {
                lineIdx = i;
                break;
            }
            lineIdx = i;
        }
    }

    const ParagraphLine& line = lines[lineIdx];
    if (line.visualClusterCount == 0) {
        return ResolveCaret(line.byteOffset, CaretAffinity::Leading);
    }

    // Identify visible (non-hard-break, non-zero-width BidiControl) clusters in visual order on this line.
    // Strip from BOTH ends because RTL lines place hard line breaks at visual slot 0 (leftmost).
    auto isNonVisual = [](const GraphemeClusterSpan& cl) noexcept -> bool {
        return cl.IsLineBreak() || (cl.HasFlag(ClusterFlags::BidiControl) && cl.advance <= 0.0f);
    };
    uint32_t firstVis = line.visualClusterStart;
    uint32_t lastVis = line.visualClusterStart + line.visualClusterCount;
    while (firstVis < lastVis && isNonVisual(clusters[visualToLogicalClusters[firstVis]])) {
        ++firstVis;
    }
    while (lastVis > firstVis && isNonVisual(clusters[visualToLogicalClusters[lastVis - 1u]])) {
        --lastVis;
    }
    if (firstVis == lastVis) {
        return ResolveCaret(line.byteOffset, CaretAffinity::Leading);
    }

    // Clamp left of the first visual cluster or right of the last visual cluster.
    const GraphemeClusterSpan& leftMost = clusters[visualToLogicalClusters[firstVis]];
    if (x <= leftMost.VisualMinX()) {
        if (leftMost.IsRtl()) {
            return ResolveCaret(leftMost.ByteEnd(), CaretAffinity::Trailing);
        }
        return ResolveCaret(leftMost.byteOffset, CaretAffinity::Leading);
    }
    const GraphemeClusterSpan& rightMost = clusters[visualToLogicalClusters[lastVis - 1u]];
    if (x >= rightMost.VisualMaxX()) {
        if (rightMost.IsRtl()) {
            return ResolveCaret(rightMost.byteOffset, CaretAffinity::Leading);
        }
        return ResolveCaret(rightMost.ByteEnd(), CaretAffinity::Trailing);
    }

    for (uint32_t v = firstVis; v < lastVis; ++v) {
        const GraphemeClusterSpan& cl = clusters[visualToLogicalClusters[v]];
        if (isNonVisual(cl)) {
            continue;
        }
        const float minX = cl.VisualMinX();
        const float maxX = cl.VisualMaxX();
        if (x >= minX && x <= maxX) {
            const float midX = 0.5f * (minX + maxX);
            const bool rightHalf = x >= midX;
            if (cl.IsRtl()) {
                // RTL cluster: right half is leading edge (cluster start), left half is trailing edge (cluster end).
                return rightHalf ? ResolveCaret(cl.byteOffset, CaretAffinity::Leading)
                                 : ResolveCaret(cl.ByteEnd(), CaretAffinity::Trailing);
            }
            // LTR cluster: left half is leading edge (cluster start), right half is trailing edge (cluster end).
            return rightHalf ? ResolveCaret(cl.ByteEnd(), CaretAffinity::Trailing)
                             : ResolveCaret(cl.byteOffset, CaretAffinity::Leading);
        }
    }
    return ResolveCaret(line.byteOffset + line.byteLength, CaretAffinity::Trailing);
}

SelectionRange ParagraphLayoutResult::ClampSelection(SelectionRange range) const noexcept {
    SelectionRange clamped{};
    clamped.anchorByteOffset = ClampToClusterBoundary(range.anchorByteOffset, false);
    clamped.focusByteOffset = ClampToClusterBoundary(range.focusByteOffset, false);
    return clamped;
}

Result<void> ParagraphLayoutResult::ComputeSelectionRects(SelectionRange range,
                                                          Array<SelectionRect>& outRects) const noexcept {
    outRects.Clear();
    const SelectionRange clamped = ClampSelection(range);
    if (clamped.IsEmpty() || clusters.IsEmpty() || lines.IsEmpty()) {
        return Result<void>::Success();
    }
    const uint32_t selStart = clamped.StartByteOffset();
    const uint32_t selEnd = clamped.EndByteOffset();

    // Count required merged visual selection rects first to allocate exact capacity.
    auto isSelectableVisual = [&](const GraphemeClusterSpan& cl) noexcept -> bool {
        return cl.byteOffset >= selStart && cl.ByteEnd() <= selEnd && !cl.IsLineBreak() &&
               !(cl.HasFlag(ClusterFlags::BidiControl) && cl.advance <= 0.0f);
    };
    uint32_t rectCount = 0;
    for (uint32_t li = 0; li < lines.Size(); ++li) {
        const ParagraphLine& line = lines[li];
        bool open = false;
        uint8_t openLevel = 0;
        for (uint32_t v = 0; v < line.visualClusterCount; ++v) {
            const GraphemeClusterSpan& cl = clusters[visualToLogicalClusters[line.visualClusterStart + v]];
            const bool selected = isSelectableVisual(cl);
            if (!selected) {
                open = false;
                continue;
            }
            if (!open || cl.bidiLevel != openLevel) {
                ++rectCount;
                open = true;
                openLevel = cl.bidiLevel;
            }
        }
    }
    if (rectCount == 0) {
        return Result<void>::Success();
    }
    if (!outRects.Reserve(rectCount)) {
        return ComplexError(ErrorCode::OutOfMemory, "selection rect array allocation");
    }

    for (uint32_t li = 0; li < lines.Size(); ++li) {
        const ParagraphLine& line = lines[li];
        bool open = false;
        SelectionRect current{};
        for (uint32_t v = 0; v < line.visualClusterCount; ++v) {
            const GraphemeClusterSpan& cl = clusters[visualToLogicalClusters[line.visualClusterStart + v]];
            const bool selected = isSelectableVisual(cl);
            if (!selected) {
                if (open) {
                    if (!outRects.TryPushBack(current)) {
                        outRects.Clear();
                        return ComplexError(ErrorCode::OutOfMemory, "selection rect push");
                    }
                    open = false;
                }
                continue;
            }
            const float minX = cl.VisualMinX();
            const float maxX = cl.VisualMaxX();
            if (open && cl.bidiLevel == current.bidiLevel) {
                const float curRight = current.x + current.width;
                const float newLeft = MinVal(current.x, minX);
                const float newRight = MaxVal(curRight, maxX);
                current.x = newLeft;
                current.width = newRight - newLeft;
            } else {
                if (open) {
                    if (!outRects.TryPushBack(current)) {
                        outRects.Clear();
                        return ComplexError(ErrorCode::OutOfMemory, "selection rect push");
                    }
                }
                current = SelectionRect{};
                current.lineIndex = li;
                current.x = minX;
                current.y = line.y;
                current.width = maxX - minX;
                current.height = line.height;
                current.bidiLevel = cl.bidiLevel;
                current.isRtl = cl.IsRtl();
                open = true;
            }
        }
        if (open) {
            if (!outRects.TryPushBack(current)) {
                outRects.Clear();
                return ComplexError(ErrorCode::OutOfMemory, "selection rect push");
            }
        }
    }
    return Result<void>::Success();
}

// ---------------------------------------------------------------------------
// Canonical Paragraph Layout Builder
// ---------------------------------------------------------------------------
Result<ParagraphLayoutResult> LayoutParagraph(AllocatorContext allocator, StringView utf8,
                                              const ParagraphLayoutOptions& options,
                                              Span<const float> clusterAdvances) noexcept {
    if (!allocator.IsValid()) {
        return ComplexError(ErrorCode::InvalidState, "allocator unavailable");
    }
    if (utf8.Size() > kMaxParagraphBytes) {
        return ComplexError(ErrorCode::SizeOverflow, "input exceeds paragraph byte limit");
    }
    if (!IsFinitePositive(options.lineHeight) || !IsFiniteNonNegative(options.baselineOffset) ||
        !IsFiniteNonNegative(options.defaultClusterAdvance) || !IsFiniteNonNegative(options.wideClusterAdvance) ||
        !IsFiniteNonNegative(options.spaceAdvance) || !isfinite(options.maxWidth)) {
        return ComplexError(ErrorCode::InvalidArgument, "invalid paragraph layout options");
    }
    const Utf8Validation valid = ValidateUtf8(utf8.Data(), utf8.Size());
    if (!valid.IsValid()) {
        return ComplexError(ErrorCode::InvalidEncoding, "invalid UTF-8 sequence",
                            static_cast<uint32_t>(valid.errorOffset));
    }

    ParagraphLayoutResult layout(allocator);
    layout.textByteLength = static_cast<uint32_t>(utf8.Size());
    layout.resolvedDirection = ResolveParagraphDirection(utf8, options.baseDirection);
    layout.lineHeight = options.lineHeight;
    layout.certified = false;

    auto seg = SegmentGraphemeClusters(utf8, layout.clusters);
    if (!seg) {
        return seg.GetError();
    }
    const uint32_t clusterCount = static_cast<uint32_t>(layout.clusters.Size());
    if (clusterCount > 0) {
        layout.textUtf16Length = layout.clusters[clusterCount - 1u].Utf16End();
    }

    if (!clusterAdvances.IsEmpty()) {
        if (clusterAdvances.Size() != clusterCount) {
            return ComplexError(ErrorCode::InvalidArgument, "clusterAdvances count mismatch", clusterCount);
        }
        for (uint32_t i = 0; i < clusterCount; ++i) {
            if (!IsFiniteNonNegative(clusterAdvances[i])) {
                return ComplexError(ErrorCode::InvalidArgument, "invalid cluster advance", i);
            }
            layout.clusters[i].advance = clusterAdvances[i];
        }
    } else {
        for (uint32_t i = 0; i < clusterCount; ++i) {
            layout.clusters[i].advance = DefaultAdvanceForCluster(layout.clusters[i], options);
        }
    }

    // Empty paragraph: emit 1 empty line so caret/hit-test always have valid geometry.
    if (clusterCount == 0) {
        if (!layout.lines.Reserve(1)) {
            return ComplexError(ErrorCode::OutOfMemory, "empty paragraph line allocation");
        }
        ParagraphLine line{};
        line.lineIndex = 0;
        line.y = 0.0f;
        line.height = options.lineHeight;
        line.baseline = options.baselineOffset;
        if (!layout.lines.TryPushBack(line)) {
            return ComplexError(ErrorCode::OutOfMemory, "empty paragraph line push");
        }
        layout.totalWidth = 0.0f;
        layout.totalHeight = options.lineHeight;
        return Result<ParagraphLayoutResult>::Success(std::move(layout));
    }

    // Resolve BiDi levels for every cluster.
    Array<uint8_t> bidiLevels(allocator);
    auto bidi = ResolveBidiLevels(layout.clusters.AsSpan(), layout.resolvedDirection, bidiLevels);
    if (!bidi) {
        return bidi.GetError();
    }
    for (uint32_t i = 0; i < clusterCount; ++i) {
        layout.clusters[i].bidiLevel = bidiLevels[i];
        if ((bidiLevels[i] & 1u) != 0u) {
            layout.clusters[i].flags |= ClusterFlagBits(ClusterFlags::IsRtl);
        }
    }

    // Scan line-break opportunities.
    Array<LineBreakOpportunity> breakOps(allocator);
    auto breaksRes = ScanLineBreaksFromClusters(layout.clusters.AsSpan(), breakOps);
    if (!breaksRes) {
        return breaksRes.GetError();
    }

    // Build lookup array of break kind after each cluster index (index i -> break after cluster i).
    Array<LineBreakKind> breakAfterCluster(allocator);
    if (!breakAfterCluster.Reserve(clusterCount)) {
        return ComplexError(ErrorCode::OutOfMemory, "line-break lookup allocation");
    }
    for (uint32_t i = 0; i < clusterCount; ++i) {
        if (!breakAfterCluster.TryPushBack(LineBreakKind::None)) {
            return ComplexError(ErrorCode::OutOfMemory, "line-break lookup init");
        }
    }
    for (size_t i = 0; i < breakOps.Size(); ++i) {
        if (breakOps[i].clusterIndex > 0 && breakOps[i].clusterIndex <= clusterCount) {
            breakAfterCluster[breakOps[i].clusterIndex - 1u] = breakOps[i].kind;
        }
    }

    // Greedy line wrapping using break opportunities (falling back to cluster break if a single
    // unbreakable run exceeds maxWidth).
    struct LineRange {
        uint32_t start = 0;
        uint32_t count = 0;
        bool hardBreak = false;
    };
    Array<LineRange> lineRanges(allocator);
    if (!lineRanges.Reserve(clusterCount + 1u)) {
        return ComplexError(ErrorCode::OutOfMemory, "line range scratch allocation");
    }

    const bool wrapping = options.maxWidth > 0.0f;
    uint32_t lineStart = 0;
    while (lineStart < clusterCount) {
        float width = 0.0f;
        uint32_t lastOpportunityEnd = 0;
        bool foundHardBreak = false;
        uint32_t cursor = lineStart;

        while (cursor < clusterCount) {
            const GraphemeClusterSpan& cl = layout.clusters[cursor];
            if (cl.IsLineBreak()) {
                ++cursor;
                foundHardBreak = true;
                break;
            }
            const float nextWidth = width + cl.advance;
            if (wrapping && cursor > lineStart && !IsBreakableWhitespaceCodePoint(cl.baseCodePoint) &&
                nextWidth > options.maxWidth) {
                if (lastOpportunityEnd > lineStart) {
                    cursor = lastOpportunityEnd;
                }
                break;
            }
            width = nextWidth;
            if (breakAfterCluster[cursor] != LineBreakKind::None &&
                breakAfterCluster[cursor] != LineBreakKind::Mandatory) {
                lastOpportunityEnd = cursor + 1u;
            }
            ++cursor;
        }
        if (cursor == lineStart) {
            cursor = lineStart + 1u;
        }
        if (!lineRanges.TryPushBack(LineRange{lineStart, cursor - lineStart, foundHardBreak})) {
            return ComplexError(ErrorCode::OutOfMemory, "line range push");
        }
        lineStart = cursor;
    }

    // Trailing empty line when the paragraph ends with a mandatory hard line break.
    const bool trailingEmptyLine =
        !lineRanges.IsEmpty() && lineRanges[lineRanges.Size() - 1u].hardBreak;
    const uint32_t totalLines = static_cast<uint32_t>(lineRanges.Size()) + (trailingEmptyLine ? 1u : 0u);

    if (!layout.lines.Reserve(totalLines) || !layout.visualToLogicalClusters.Reserve(clusterCount) ||
        !layout.logicalToVisualClusters.Reserve(clusterCount) || !layout.visualRuns.Reserve(clusterCount)) {
        return ComplexError(ErrorCode::OutOfMemory, "paragraph layout buffers allocation");
    }
    for (uint32_t i = 0; i < clusterCount; ++i) {
        if (!layout.logicalToVisualClusters.TryPushBack(ParagraphLayoutResult::kInvalidIndex)) {
            return ComplexError(ErrorCode::OutOfMemory, "logical-to-visual map init");
        }
    }

    Array<uint32_t> lineVisualOrder(allocator);
    float maxLineWidth = 0.0f;

    for (uint32_t li = 0; li < lineRanges.Size(); ++li) {
        const LineRange& range = lineRanges[li];
        auto orderRes = OrderVisualClusters(bidiLevels.AsSpan(), layout.clusters.AsSpan(), range.start, range.count,
                                            layout.resolvedDirection, lineVisualOrder);
        if (!orderRes) {
            return orderRes.GetError();
        }

        // Sync UAX #9 L1 reset onto trailing B/WS/explicit-format clusters of this line so
        // cluster bidiLevel / IsRtl / leadingX / trailingX match the visual order emitted above.
        const uint8_t paragraphLevel = layout.resolvedDirection == TextDirection::Rtl ? 1u : 0u;
        for (uint32_t i = range.count; i > 0; --i) {
            GraphemeClusterSpan& trailCl = layout.clusters[range.start + i - 1u];
            const BidiClass trailCls = ClassifyBidi(trailCl.baseCodePoint);
            if (trailCl.IsLineBreak() || trailCls == BidiClass::WS || IsExplicitBidiFormat(trailCls)) {
                trailCl.bidiLevel = paragraphLevel;
                if ((paragraphLevel & 1u) != 0u) {
                    trailCl.flags |= ClusterFlagBits(ClusterFlags::IsRtl);
                } else {
                    trailCl.flags &= static_cast<uint16_t>(~ClusterFlagBits(ClusterFlags::IsRtl));
                }
            } else {
                break;
            }
        }

        ParagraphLine line{};
        line.lineIndex = li;
        line.logicalClusterStart = range.start;
        line.logicalClusterCount = range.count;
        line.visualClusterStart = static_cast<uint32_t>(layout.visualToLogicalClusters.Size());
        line.visualClusterCount = range.count;
        line.visualRunStart = static_cast<uint32_t>(layout.visualRuns.Size());
        line.byteOffset = layout.clusters[range.start].byteOffset;
        line.byteLength = layout.clusters[range.start + range.count - 1u].ByteEnd() - line.byteOffset;
        line.utf16Offset = layout.clusters[range.start].utf16Offset;
        line.utf16Length = layout.clusters[range.start + range.count - 1u].Utf16End() - line.utf16Offset;
        line.y = static_cast<float>(li) * options.lineHeight;
        line.height = options.lineHeight;
        line.baseline = line.y + options.baselineOffset;
        line.endedByHardBreak = range.hardBreak;

        float cursorX = 0.0f;
        uint32_t runIndexInLine = 0;
        bool hasOpenRun = false;
        VisualRun currentRun{};
        uint32_t runMinLogical = 0;
        uint32_t runMaxLogical = 0;

        auto flushRun = [&]() noexcept -> Result<void> {
            if (!hasOpenRun) {
                return Result<void>::Success();
            }
            currentRun.logicalClusterStart = runMinLogical;
            currentRun.logicalClusterCount = runMaxLogical - runMinLogical + 1u;
            currentRun.byteOffset = layout.clusters[runMinLogical].byteOffset;
            currentRun.byteLength = layout.clusters[runMaxLogical].ByteEnd() - currentRun.byteOffset;
            currentRun.utf16Offset = layout.clusters[runMinLogical].utf16Offset;
            currentRun.utf16Length = layout.clusters[runMaxLogical].Utf16End() - currentRun.utf16Offset;
            if (!layout.visualRuns.TryPushBack(currentRun)) {
                return ComplexError(ErrorCode::OutOfMemory, "visual run push");
            }
            ++runIndexInLine;
            hasOpenRun = false;
            return Result<void>::Success();
        };

        for (uint32_t v = 0; v < range.count; ++v) {
            const uint32_t logicalIdx = lineVisualOrder[v];
            const uint32_t globalVisSlot = line.visualClusterStart + v;
            if (!layout.visualToLogicalClusters.TryPushBack(logicalIdx)) {
                return ComplexError(ErrorCode::OutOfMemory, "visual-to-logical push");
            }
            layout.logicalToVisualClusters[logicalIdx] = globalVisSlot;

            GraphemeClusterSpan& cl = layout.clusters[logicalIdx];
            cl.lineIndex = li;
            cl.visualOrderIndex = globalVisSlot;

            const float startX = cursorX;
            const float endX = cursorX + cl.advance;
            if (cl.IsRtl()) {
                cl.leadingX = endX;
                cl.trailingX = startX;
            } else {
                cl.leadingX = startX;
                cl.trailingX = endX;
            }
            cursorX = endX;

            const bool canMerge =
                hasOpenRun && cl.bidiLevel == currentRun.bidiLevel && cl.script == currentRun.script &&
                ((!cl.IsRtl() && logicalIdx == runMaxLogical + 1u) ||
                 (cl.IsRtl() && runMinLogical > 0 && logicalIdx == runMinLogical - 1u));

            if (canMerge) {
                if (logicalIdx < runMinLogical) {
                    runMinLogical = logicalIdx;
                }
                if (logicalIdx > runMaxLogical) {
                    runMaxLogical = logicalIdx;
                }
                currentRun.width = endX - currentRun.x;
                currentRun.hasColorEmoji = currentRun.hasColorEmoji || cl.IsColorEmoji();
                cl.runIndex = static_cast<uint32_t>(layout.visualRuns.Size());
            } else {
                auto flushed = flushRun();
                if (!flushed) {
                    return flushed.GetError();
                }
                currentRun = VisualRun{};
                currentRun.lineIndex = li;
                currentRun.runIndexInLine = runIndexInLine;
                currentRun.x = startX;
                currentRun.width = cl.advance;
                currentRun.bidiLevel = cl.bidiLevel;
                currentRun.direction = cl.IsRtl() ? TextDirection::Rtl : TextDirection::Ltr;
                currentRun.script = cl.script;
                currentRun.hasColorEmoji = cl.IsColorEmoji();
                runMinLogical = logicalIdx;
                runMaxLogical = logicalIdx;
                hasOpenRun = true;
                cl.runIndex = static_cast<uint32_t>(layout.visualRuns.Size());
            }
        }

        auto flushed = flushRun();
        if (!flushed) {
            return flushed.GetError();
        }
        line.visualRunCount = static_cast<uint32_t>(layout.visualRuns.Size()) - line.visualRunStart;
        line.width = cursorX;
        if (line.width > maxLineWidth) {
            maxLineWidth = line.width;
        }
        if (!layout.lines.TryPushBack(line)) {
            return ComplexError(ErrorCode::OutOfMemory, "paragraph line push");
        }
    }

    if (trailingEmptyLine) {
        ParagraphLine tail{};
        tail.lineIndex = static_cast<uint32_t>(layout.lines.Size());
        tail.logicalClusterStart = clusterCount;
        tail.logicalClusterCount = 0;
        tail.visualClusterStart = static_cast<uint32_t>(layout.visualToLogicalClusters.Size());
        tail.visualClusterCount = 0;
        tail.visualRunStart = static_cast<uint32_t>(layout.visualRuns.Size());
        tail.visualRunCount = 0;
        tail.byteOffset = layout.textByteLength;
        tail.byteLength = 0;
        tail.utf16Offset = layout.textUtf16Length;
        tail.utf16Length = 0;
        tail.y = static_cast<float>(tail.lineIndex) * options.lineHeight;
        tail.height = options.lineHeight;
        tail.baseline = tail.y + options.baselineOffset;
        if (!layout.lines.TryPushBack(tail)) {
            return ComplexError(ErrorCode::OutOfMemory, "trailing empty line push");
        }
    }

    layout.totalWidth = maxLineWidth;
    layout.totalHeight = static_cast<float>(layout.lines.Size()) * options.lineHeight;
    return Result<ParagraphLayoutResult>::Success(std::move(layout));
}

} // namespace nova::i18n

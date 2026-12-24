#pragma once

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "memory/allocator.hpp"
#include "sequence/array.hpp"
#include "text/string.hpp"
#include "text/string_view.hpp"
#include "text/utf8.hpp"

namespace nova::stress_unicode {

// Deterministic FNV-1a 64-bit accumulator for bit-exact Native == WASM parity.
inline constexpr uint64_t kFnvOffset = UINT64_C(0xCBF29CE484222325);
inline constexpr uint64_t kFnvPrime = UINT64_C(0x100000001B3);

[[nodiscard]] inline uint64_t FoldBytes(uint64_t hash, const void* data, size_t size) noexcept {
    const uint8_t* p = static_cast<const uint8_t*>(data);
    for (size_t i = 0u; i < size; ++i) {
        hash ^= static_cast<uint64_t>(p[i]);
        hash *= kFnvPrime;
    }
    return hash;
}

[[nodiscard]] inline uint64_t FoldU64(uint64_t hash, uint64_t value) noexcept {
    uint8_t le[8]{};
    for (int i = 0; i < 8; ++i) {
        le[i] = static_cast<uint8_t>((value >> (i * 8)) & 0xFFu);
    }
    return FoldBytes(hash, le, sizeof(le));
}

[[nodiscard]] inline uint64_t FoldI64(uint64_t hash, int64_t value) noexcept {
    return FoldU64(hash, static_cast<uint64_t>(value));
}

[[nodiscard]] inline uint64_t FoldStr(uint64_t hash, StringView sv) noexcept {
    hash = FoldU64(hash, static_cast<uint64_t>(sv.Size()));
    if (sv.Data() != nullptr && sv.Size() > 0u) {
        hash = FoldBytes(hash, sv.Data(), sv.Size());
    }
    return hash;
}

// Curated multi-script UTF-8 test samples.
// All UTF-8 byte literals are written with explicit hex escapes so source encoding
// never depends on host codepages or compiler locale settings.
struct ScriptSample {
    const char* name;
    const char* localeTag;
    const char* utf8Bytes;
    size_t byteLength;
    size_t expectedCodePoints;
    bool isRtl;
    bool fitsUiModelField; // <= 127 bytes (UiFixedText<128>)
};

// "Nova ASCII 0123456789 !?"
inline constexpr char kSampleAscii[] = "Nova ASCII 0123456789 !?";

// "星辰冒险者：任务完成！" (10 CJK BMP codepoints, 30 bytes)
inline constexpr char kSampleZhHans[] =
    "\xE6\x98\x9F\xE8\xBE\xB0\xE5\x86\x92\xE9\x99\xA9\xE8\x80\x85"
    "\xEF\xBC\x9A\xE4\xBB\xBB\xE5\x8A\xA1\xE5\xAE\x8C\xE6\x88\x90\xEF\xBC\x81";

// "繁體龍騰𠮷𠀀擴展" (6 BMP CJK + U+20BB7 + U+20000 = 8 codepoints, 26 bytes)
inline constexpr char kSampleZhHantExtB[] =
    "\xE7\xB9\x81\xE9\xAB\x94\xE9\xBE\x8D\xE9\xA8\xB0"
    "\xF0\xA0\xAE\xB7\xF0\xA0\x80\x80"
    "\xE6\x93\xB4\xE5\xB1\x95";

// "か\u3099レベル達成" (Hiragana + combining dakuten U+3099 + Katakana + Kanji = 7 codepoints, 21 bytes)
inline constexpr char kSampleJaKana[] =
    "\xE3\x81\x8B\xE3\x82\x99\xE3\x83\xAC\xE3\x83\x99\xE3\x83\xAB\xE9\x81\x94\xE6\x88\x90";

// "용사님 점수 달성" (7 Hangul + 2 spaces = 9 codepoints, 23 bytes)
inline constexpr char kSampleKoHangul[] =
    "\xEC\x9A\xA9\xEC\x82\xAC\xEB\x8B\x98 \xEC\xA0\x90\xEC\x88\x98 \xEB\x8B\xAC\xEC\x84\xB1";

// "مَرْحَبًا \u2066Nova\u2069 ٤٢" (Arabic + Tashkeel + LRI U+2066 + ASCII + PDI U+2069 + Arabic-Indic digits)
// Codepoints: م(1)+َ(2)+ر(3)+ْ(4)+ح(5)+َ(6)+ب(7)+ً(8)+ا(9)+' '(10)+LRI(11)+N(12)+o(13)+v(14)+a(15)+PDI(16)+' '(17)+٤(18)+٢(19) = 19
inline constexpr char kSampleArBidi[] =
    "\xD9\x85\xD9\x8E\xD8\xB1\xD9\x92\xD8\xAD\xD9\x8E\xD8\xA8\xD9\x8B\xD8\xA7 "
    "\xE2\x81\xA6" "Nova" "\xE2\x81\xA9 "
    "\xD9\xA4\xD9\xA2";

// "שָׁלוֹם עוֹלָם" (Hebrew with Niqqud combining marks: 15 codepoints)
// ש(1)ָ(2)ׁ(3)ל(4)ו(5)ֹ(6)ם(7) (8)ע(9)ו(10)ֹ(11)ל(12)ָ(13)ם(14) = 14
inline constexpr char kSampleHeNiqqud[] =
    "\xD7\xA9\xD6\xB8\xD7\x81\xD7\x9C\xD7\x95\xD6\xB9\xD7\x9D "
    "\xD7\xA2\xD7\x95\xD6\xB9\xD7\x9C\xD6\xB8\xD7\x9D";

// "a\u0302\u0323 Vi\u00EA\u0323t" (Vietnamese stacked NFD combining diacritics: 9 codepoints)
// a(1)+̂(2)+̣(3)+' '(4)+V(5)+i(6)+ê(7)+̣(8)+t(9) = 9
inline constexpr char kSampleViNfd[] =
    "a\xCC\x82\xCC\xA3 Vi\xC3\xAA\xCC\xA3t";

// "Привет мир 42" (Cyrillic + ASCII: 13 codepoints)
inline constexpr char kSampleRuCyrillic[] =
    "\xD0\x9F\xD1\x80\xD0\xB8\xD0\xB2\xD0\xB5\xD1\x82 \xD0\xBC\xD0\xB8\xD1\x80 42";

// "😀🚀❤️👨‍💻👍🏽🇯🇵" (Emoji: SMP + VS16 + ZWJ + Fitzpatrick + Regional Indicator Flag)
// Codepoints: U+1F600(1), U+1F680(2), U+2764(3), U+FE0F(4), U+1F468(5), U+200D(6), U+1F4BB(7),
//             U+1F44D(8), U+1F3FD(9), U+1F1EF(10), U+1F1F5(11) = 11 codepoints
inline constexpr char kSampleEmojiComplex[] =
    "\xF0\x9F\x98\x80"
    "\xF0\x9F\x9A\x80"
    "\xE2\x9D\xA4\xEF\xB8\x8F"
    "\xF0\x9F\x91\xA8\xE2\x80\x8D\xF0\x9F\x92\xBB"
    "\xF0\x9F\x91\x8D\xF0\x9F\x8F\xBD"
    "\xF0\x9F\x87\xAF\xF0\x9F\x87\xB5";

// Mixed cross-script sentence (ASCII + CJK + Ext-B + RTL + Emoji ZWJ, <= 127 bytes)
// "Mix:中𠮷|مَرْ|😀👨‍💻" = 16 codepoints
// M(1)i(2)x(3):(4)中(5)𠮷(6)|(7)م(8)َ(9)ر(10)ْ(11)|(12)😀(13)👨(14)ZWJ(15)💻(16) = 16
inline constexpr char kSampleMixedPolyglot[] =
    "Mix:\xE4\xB8\xAD\xF0\xA0\xAE\xB7|\xD9\x85\xD9\x8E\xD8\xB1\xD9\x92|\xF0\x9F\x98\x80\xF0\x9F\x91\xA8\xE2\x80\x8D\xF0\x9F\x92\xBB";

// Multi-ZWJ Emoji sequences: Family (4-person 3xZWJ) + Fitzpatrick Astronaut ZWJ + Rainbow Flag VS16+ZWJ
// Codepoints: 👨(1)ZWJ(2)👩(3)ZWJ(4)👧(5)ZWJ(6)👦(7) ' '(8) 👩(9)🏽(10)ZWJ(11)🚀(12) ' '(13) 🏳(14)️(15)ZWJ(16)🌈(17) = 17
inline constexpr char kSampleEmojiZwjFamily[] =
    "\xF0\x9F\x91\xA8\xE2\x80\x8D\xF0\x9F\x91\xA9\xE2\x80\x8D\xF0\x9F\x91\xA7\xE2\x80\x8D\xF0\x9F\x91\xA6 "
    "\xF0\x9F\x91\xA9\xF0\x9F\x8F\xBD\xE2\x80\x8D\xF0\x9F\x9A\x80 "
    "\xF0\x9F\x8F\xB3\xEF\xB8\x8F\xE2\x80\x8D\xF0\x9F\x8C\x88";

// Nested RTL BiDi isolates (RLI U+2067, FSI U+2068, PDI U+2069) + directional marks (RLM U+200F, LRM U+200E)
// Codepoints: RLI(1)س(2)َ(3)ل(4)ا(5)م(6) ' '(7) FSI(8)R(9)T(10)L(11)-(12)1(13)2(14)3(15) PDI(16)RLM(17)LRM(18)PDI(19) = 19
inline constexpr char kSampleRtlBidiNested[] =
    "\xE2\x81\xA7\xD8\xB3\xD9\x8E\xD9\x84\xD8\xA7\xD9\x85 "
    "\xE2\x81\xA8" "RTL-123" "\xE2\x81\xA9\xE2\x80\x8F\xE2\x80\x8E\xE2\x81\xA9";

// Deep stacked combining diacritics (Latin 5-mark stack + 3-mark stack + Cyrillic NFD + 3-mark stack)
// Codepoints: e(1)+5(2..6)+' '(7)+o(8)+3(9..11)+' '(12)+и(13)+̆(14)+' '(15)+Z(16)+3(17..19) = 19
inline constexpr char kSampleCombiningDeepStack[] =
    "e\xCC\x81\xCC\x82\xCC\x88\xCC\xA3\xCC\xB2 "
    "o\xCC\x80\xCC\x84\xCC\x8C "
    "\xD0\xB8\xCC\x86 "
    "Z\xCC\x83\xCC\x87\xCC\xA7";

inline constexpr ScriptSample kScriptCorpus[] = {
    {"ascii", "en-US", kSampleAscii, sizeof(kSampleAscii) - 1u, 24u, false, true},
    {"zh_hans", "zh-Hans-CN", kSampleZhHans, sizeof(kSampleZhHans) - 1u, 11u, false, true},
    {"zh_hant_extb", "zh-Hant-HK", kSampleZhHantExtB, sizeof(kSampleZhHantExtB) - 1u, 8u, false, true},
    {"ja_kana", "ja-JP", kSampleJaKana, sizeof(kSampleJaKana) - 1u, 7u, false, true},
    {"ko_hangul", "ko-KR", kSampleKoHangul, sizeof(kSampleKoHangul) - 1u, 9u, false, true},
    {"ar_bidi", "ar-SA", kSampleArBidi, sizeof(kSampleArBidi) - 1u, 19u, true, true},
    {"he_niqqud", "he-IL", kSampleHeNiqqud, sizeof(kSampleHeNiqqud) - 1u, 14u, true, true},
    {"vi_nfd", "en-US", kSampleViNfd, sizeof(kSampleViNfd) - 1u, 9u, false, true},
    {"ru_cyrillic", "ru-RU", kSampleRuCyrillic, sizeof(kSampleRuCyrillic) - 1u, 13u, false, true},
    {"emoji_complex", "en-US", kSampleEmojiComplex, sizeof(kSampleEmojiComplex) - 1u, 11u, false, true},
    {"mixed_polyglot", "zh-Hans-CN", kSampleMixedPolyglot, sizeof(kSampleMixedPolyglot) - 1u, 16u, false, true},
    {"emoji_zwj_family", "en-US", kSampleEmojiZwjFamily, sizeof(kSampleEmojiZwjFamily) - 1u, 17u, false, true},
    {"rtl_bidi_nested", "ar-SA", kSampleRtlBidiNested, sizeof(kSampleRtlBidiNested) - 1u, 19u, true, true},
    {"combining_deep_stack", "en-US", kSampleCombiningDeepStack, sizeof(kSampleCombiningDeepStack) - 1u, 19u, false, true},
};

inline constexpr size_t kScriptCorpusCount = sizeof(kScriptCorpus) / sizeof(kScriptCorpus[0]);

// Malformed UTF-8 adversarial corpus with expected Utf8Error and exact error offset.
struct MalformedUtf8Sample {
    const char* name;
    const uint8_t bytes[12];
    size_t length;
    Utf8Error expectedError;
    size_t expectedOffset;
    size_t expectedPrecedingCodePoints;
};

inline constexpr MalformedUtf8Sample kMalformedUtf8Corpus[] = {
    {"lone_continuation", {0x80u}, 1u, Utf8Error::InvalidLeadByte, 0u, 0u},
    {"truncated_2byte", {0xC2u}, 1u, Utf8Error::TruncatedSequence, 0u, 0u},
    {"truncated_3byte_1of3", {0xE4u}, 1u, Utf8Error::TruncatedSequence, 0u, 0u},
    {"truncated_3byte_cjk", {0xE4u, 0xB8u}, 2u, Utf8Error::TruncatedSequence, 0u, 0u},
    {"truncated_4byte_1of4", {0xF0u}, 1u, Utf8Error::TruncatedSequence, 0u, 0u},
    {"truncated_4byte_2of4", {0xF0u, 0x9Fu}, 2u, Utf8Error::TruncatedSequence, 0u, 0u},
    {"truncated_4byte_emoji", {0xF0u, 0x9Fu, 0x98u}, 3u, Utf8Error::TruncatedSequence, 0u, 0u},
    {"truncated_after_zwj", {0xF0u, 0x9Fu, 0x91u, 0xA8u, 0xE2u, 0x80u, 0x8Du, 0xF0u, 0x9Fu}, 9u, Utf8Error::TruncatedSequence, 7u, 2u},
    {"truncated_after_rtl", {0xD9u, 0x85u, 0xD9u, 0x8Eu, 0xE2u, 0x81u}, 6u, Utf8Error::TruncatedSequence, 4u, 2u},
    {"bad_continuation_after_cjk", {0xE4u, 0xB8u, 0xADu, 0xE6u, 0x96u, 0x20u}, 6u, Utf8Error::InvalidContinuation, 3u, 1u},
    {"bad_cont_3byte_pos1", {0xE4u, 0x41u, 0xADu}, 3u, Utf8Error::InvalidContinuation, 0u, 0u},
    {"bad_cont_4byte_pos1", {0xF0u, 0x20u, 0x98u, 0x80u}, 4u, Utf8Error::InvalidContinuation, 0u, 0u},
    {"bad_cont_4byte_pos2", {0xF0u, 0x9Fu, 0x20u, 0x80u}, 4u, Utf8Error::InvalidContinuation, 0u, 0u},
    {"bad_cont_4byte_pos3", {0xF0u, 0x9Fu, 0x98u, 0x20u}, 4u, Utf8Error::InvalidContinuation, 0u, 0u},
    {"overlong_2byte_nul", {0xC0u, 0x80u}, 2u, Utf8Error::OverlongEncoding, 0u, 0u},
    {"overlong_2byte_slash", {0xC0u, 0xAFu}, 2u, Utf8Error::OverlongEncoding, 0u, 0u},
    {"overlong_2byte_max_ascii", {0xC1u, 0xBFu}, 2u, Utf8Error::OverlongEncoding, 0u, 0u},
    {"overlong_3byte_nul", {0xE0u, 0x80u, 0x80u}, 3u, Utf8Error::OverlongEncoding, 0u, 0u},
    {"overlong_3byte_slash", {0xE0u, 0x80u, 0xAFu}, 3u, Utf8Error::OverlongEncoding, 0u, 0u},
    {"overlong_3byte_max_2byte", {0xE0u, 0x9Fu, 0xBFu}, 3u, Utf8Error::OverlongEncoding, 0u, 0u},
    {"overlong_4byte_nul", {0xF0u, 0x80u, 0x80u, 0x80u}, 4u, Utf8Error::OverlongEncoding, 0u, 0u},
    {"overlong_4byte_slash", {0xF0u, 0x80u, 0x80u, 0xAFu}, 4u, Utf8Error::OverlongEncoding, 0u, 0u},
    {"overlong_4byte_max_3byte", {0xF0u, 0x8Fu, 0xBFu, 0xBFu}, 4u, Utf8Error::OverlongEncoding, 0u, 0u},
    {"overlong_after_combining", {0x61u, 0xCCu, 0x82u, 0xC0u, 0xAFu}, 5u, Utf8Error::OverlongEncoding, 3u, 2u},
    {"utf16_high_surrogate", {0xEDu, 0xA0u, 0x80u}, 3u, Utf8Error::SurrogateCodePoint, 0u, 0u},
    {"utf16_low_surrogate", {0xEDu, 0xBFu, 0xBFu}, 3u, Utf8Error::SurrogateCodePoint, 0u, 0u},
    {"cesu8_surrogate_pair", {0xEDu, 0xA0u, 0xBDu, 0xEDu, 0xB8u, 0x80u}, 6u, Utf8Error::SurrogateCodePoint, 0u, 0u},
    {"above_unicode_max", {0xF4u, 0x90u, 0x80u, 0x80u}, 4u, Utf8Error::CodePointOutOfRange, 0u, 0u},
    {"invalid_lead_f5", {0xF5u, 0x80u, 0x80u, 0x80u}, 4u, Utf8Error::InvalidLeadByte, 0u, 0u},
    {"invalid_lead_fe_after_ascii", {0x41u, 0x42u, 0xFEu, 0x43u}, 4u, Utf8Error::InvalidLeadByte, 2u, 2u},
    {"invalid_lead_ff_after_emoji", {0xF0u, 0x9Fu, 0x98u, 0x80u, 0xFFu}, 5u, Utf8Error::InvalidLeadByte, 4u, 1u},
};

inline constexpr size_t kMalformedUtf8CorpusCount = sizeof(kMalformedUtf8Corpus) / sizeof(kMalformedUtf8Corpus[0]);

// Decode all codepoints of a valid UTF-8 string into an Array<uint32_t>,
// then re-encode every codepoint back into a String and verify exact byte identity.
[[nodiscard]] inline bool VerifyUtf8RoundTripAndExtractCodepoints(AllocatorContext allocator, StringView input,
                                                                  Array<uint32_t>& outCodepoints) noexcept {
    outCodepoints.Clear();
    const Utf8Validation val = input.CheckUtf8();
    if (!val.IsValid()) {
        return false;
    }
    if (val.codePointCount > 0u && !outCodepoints.Reserve(val.codePointCount)) {
        return false;
    }
    String rebuilt(allocator);
    const uint8_t* raw = reinterpret_cast<const uint8_t*>(input.Data());
    size_t offset = 0u;
    while (offset < input.Size()) {
        const Utf8Decoded dec = DecodeUtf8(raw, input.Size(), offset);
        if (dec.error != Utf8Error::Ok || dec.byteLength == 0u) {
            return false;
        }
        if (!outCodepoints.TryPushBack(dec.codePoint)) {
            return false;
        }
        uint8_t enc[4]{};
        const uint32_t encLen = EncodeUtf8(dec.codePoint, enc);
        if (encLen != dec.byteLength) {
            return false;
        }
        if (!rebuilt.TryAppend(StringView(reinterpret_cast<const char*>(enc), encLen))) {
            return false;
        }
        offset += dec.byteLength;
    }
    return outCodepoints.Size() == val.codePointCount && rebuilt.View() == input;
}

// Controllable OOM-injecting allocator wrapper over a real HeapAllocator (zero STL).
class FailingAllocator final : public IAllocator {
public:
    explicit FailingAllocator(HeapAllocator* backing) noexcept : m_backing(backing) {}

    void SetFailAfter(uint64_t remainingSuccesses) noexcept {
        m_armed = true;
        m_remaining = remainingSuccesses;
    }

    void Disarm() noexcept {
        m_armed = false;
        m_remaining = 0u;
    }

    [[nodiscard]] uint64_t InjectedFailures() const noexcept { return m_injectedFailures; }

    [[nodiscard]] void* Allocate(size_t bytes, size_t alignment) noexcept override {
        if (m_armed) {
            if (m_remaining == 0u) {
                ++m_injectedFailures;
                return nullptr;
            }
            --m_remaining;
        }
        return m_backing != nullptr ? m_backing->Allocate(bytes, alignment) : nullptr;
    }

    [[nodiscard]] bool Deallocate(void* pointer, size_t bytes, size_t alignment) noexcept override {
        return m_backing != nullptr ? m_backing->Deallocate(pointer, bytes, alignment) : false;
    }

    [[nodiscard]] uint64_t InstanceId() const noexcept override {
        return m_backing != nullptr ? m_backing->InstanceId() : 0u;
    }

private:
    HeapAllocator* m_backing = nullptr;
    bool m_armed = false;
    uint64_t m_remaining = 0u;
    uint64_t m_injectedFailures = 0u;
};

} // namespace nova::stress_unicode

#pragma once

// Zero-STL support utilities for M4 Localization Bidi/Plural/Hot-Switch stress suite.
// Includes only nova localization/foundation headers and standard C / language-support headers.

#include <localization.hpp>

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <utility>

namespace nova::loc_bidi {

// ---------------------------------------------------------------------------
// Deterministic zero-STL FIPS 180-4 SHA-256
// ---------------------------------------------------------------------------
class Sha256 {
public:
    void Reset() noexcept {
        m_state[0] = 0x6a09e667u;
        m_state[1] = 0xbb67ae85u;
        m_state[2] = 0x3c6ef372u;
        m_state[3] = 0xa54ff53au;
        m_state[4] = 0x510e527fu;
        m_state[5] = 0x9b05688cu;
        m_state[6] = 0x1f83d9abu;
        m_state[7] = 0x5be0cd19u;
        m_totalBytes = 0;
        m_bufferLen = 0;
    }

    Sha256() noexcept { Reset(); }

    void Update(const void* data, size_t size) noexcept {
        if (data == nullptr || size == 0) {
            return;
        }
        const uint8_t* bytes = static_cast<const uint8_t*>(data);
        m_totalBytes += static_cast<uint64_t>(size);
        size_t offset = 0;
        if (m_bufferLen > 0) {
            const size_t space = 64u - m_bufferLen;
            const size_t take = size < space ? size : space;
            memcpy(m_buffer + m_bufferLen, bytes, take);
            m_bufferLen += take;
            offset += take;
            if (m_bufferLen == 64u) {
                Compress(m_buffer);
                m_bufferLen = 0;
            }
        }
        while (offset + 64u <= size) {
            Compress(bytes + offset);
            offset += 64u;
        }
        if (offset < size) {
            m_bufferLen = size - offset;
            memcpy(m_buffer, bytes + offset, m_bufferLen);
        }
    }

    void UpdateText(StringView view) noexcept {
        const uint32_t len = static_cast<uint32_t>(view.Size());
        uint8_t header[4] = {
            static_cast<uint8_t>((len >> 24) & 0xFFu),
            static_cast<uint8_t>((len >> 16) & 0xFFu),
            static_cast<uint8_t>((len >> 8) & 0xFFu),
            static_cast<uint8_t>(len & 0xFFu),
        };
        Update(header, 4);
        if (view.Size() > 0 && view.Data() != nullptr) {
            Update(view.Data(), view.Size());
        }
    }

    void UpdateU64(uint64_t value) noexcept {
        uint8_t buf[8]{};
        for (int i = 7; i >= 0; --i) {
            buf[i] = static_cast<uint8_t>(value & 0xFFu);
            value >>= 8;
        }
        Update(buf, 8);
    }

    void FinalizeHex(char outHex[65]) noexcept {
        uint8_t pad[64]{};
        pad[0] = 0x80u;
        const uint64_t totalBits = m_totalBytes * 8u;
        const size_t padLen = (m_bufferLen < 56u) ? (56u - m_bufferLen) : (120u - m_bufferLen);
        UpdateRaw(pad, padLen);
        uint8_t lenBytes[8]{};
        for (int i = 0; i < 8; ++i) {
            lenBytes[i] = static_cast<uint8_t>((totalBits >> (56 - i * 8)) & 0xFFu);
        }
        UpdateRaw(lenBytes, 8);
        static const char kHex[] = "0123456789abcdef";
        for (size_t i = 0; i < 8; ++i) {
            const uint32_t word = m_state[i];
            outHex[i * 8 + 0] = kHex[(word >> 28) & 0xFu];
            outHex[i * 8 + 1] = kHex[(word >> 24) & 0xFu];
            outHex[i * 8 + 2] = kHex[(word >> 20) & 0xFu];
            outHex[i * 8 + 3] = kHex[(word >> 16) & 0xFu];
            outHex[i * 8 + 4] = kHex[(word >> 12) & 0xFu];
            outHex[i * 8 + 5] = kHex[(word >> 8) & 0xFu];
            outHex[i * 8 + 6] = kHex[(word >> 4) & 0xFu];
            outHex[i * 8 + 7] = kHex[word & 0xFu];
        }
        outHex[64] = '\0';
    }

private:
    static constexpr uint32_t Rotr(uint32_t x, uint32_t n) noexcept {
        return (x >> n) | (x << (32u - n));
    }

    void UpdateRaw(const uint8_t* bytes, size_t size) noexcept {
        size_t offset = 0;
        while (offset < size) {
            const size_t space = 64u - m_bufferLen;
            const size_t take = (size - offset) < space ? (size - offset) : space;
            memcpy(m_buffer + m_bufferLen, bytes + offset, take);
            m_bufferLen += take;
            offset += take;
            if (m_bufferLen == 64u) {
                Compress(m_buffer);
                m_bufferLen = 0;
            }
        }
    }

    void Compress(const uint8_t block[64]) noexcept {
        static constexpr uint32_t kRound[64] = {
            0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u, 0x3956c25bu, 0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u,
            0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u, 0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u,
            0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu, 0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
            0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u, 0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u,
            0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u, 0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
            0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u, 0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
            0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u, 0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
            0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u, 0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u,
        };
        uint32_t w[64]{};
        for (size_t i = 0; i < 16; ++i) {
            w[i] = (static_cast<uint32_t>(block[i * 4 + 0]) << 24) |
                   (static_cast<uint32_t>(block[i * 4 + 1]) << 16) |
                   (static_cast<uint32_t>(block[i * 4 + 2]) << 8) |
                   static_cast<uint32_t>(block[i * 4 + 3]);
        }
        for (size_t i = 16; i < 64; ++i) {
            const uint32_t s0 = Rotr(w[i - 15], 7) ^ Rotr(w[i - 15], 18) ^ (w[i - 15] >> 3);
            const uint32_t s1 = Rotr(w[i - 2], 17) ^ Rotr(w[i - 2], 19) ^ (w[i - 2] >> 10);
            w[i] = w[i - 16] + s0 + w[i - 7] + s1;
        }
        uint32_t a = m_state[0];
        uint32_t b = m_state[1];
        uint32_t c = m_state[2];
        uint32_t d = m_state[3];
        uint32_t e = m_state[4];
        uint32_t f = m_state[5];
        uint32_t g = m_state[6];
        uint32_t h = m_state[7];
        for (size_t i = 0; i < 64; ++i) {
            const uint32_t S1 = Rotr(e, 6) ^ Rotr(e, 11) ^ Rotr(e, 25);
            const uint32_t ch = (e & f) ^ ((~e) & g);
            const uint32_t temp1 = h + S1 + ch + kRound[i] + w[i];
            const uint32_t S0 = Rotr(a, 2) ^ Rotr(a, 13) ^ Rotr(a, 22);
            const uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
            const uint32_t temp2 = S0 + maj;
            h = g;
            g = f;
            f = e;
            e = d + temp1;
            d = c;
            c = b;
            b = a;
            a = temp1 + temp2;
        }
        m_state[0] += a;
        m_state[1] += b;
        m_state[2] += c;
        m_state[3] += d;
        m_state[4] += e;
        m_state[5] += f;
        m_state[6] += g;
        m_state[7] += h;
    }

    uint32_t m_state[8]{};
    uint64_t m_totalBytes = 0;
    uint8_t m_buffer[64]{};
    size_t m_bufferLen = 0;
};

// ---------------------------------------------------------------------------
// Rolling cross-platform digest recorder (SHA-256 + FNV-1a64)
// ---------------------------------------------------------------------------
class DigestRecorder {
public:
    void RecordText(StringView tag, StringView text) noexcept {
        m_sha.UpdateText(tag);
        m_sha.UpdateText(text);
        m_fnv = MixFnv(m_fnv, tag);
        m_fnv = MixFnv(m_fnv, text);
        ++m_records;
    }

    void RecordU64(StringView tag, uint64_t value) noexcept {
        m_sha.UpdateText(tag);
        m_sha.UpdateU64(value);
        m_fnv = MixFnv(m_fnv, tag);
        m_fnv ^= value;
        m_fnv *= kFnvPrime64;
        ++m_records;
    }

    void Finalize(char outShaHex[65], uint64_t& outFnv, uint64_t& outRecords) noexcept {
        m_sha.FinalizeHex(outShaHex);
        outFnv = m_fnv;
        outRecords = m_records;
    }

private:
    static uint64_t MixFnv(uint64_t seed, StringView view) noexcept {
        uint64_t h = seed ^ static_cast<uint64_t>(view.Size());
        h *= kFnvPrime64;
        if (view.Data() != nullptr) {
            for (size_t i = 0; i < view.Size(); ++i) {
                h ^= static_cast<uint64_t>(static_cast<unsigned char>(view.Data()[i]));
                h *= kFnvPrime64;
            }
        }
        return h;
    }

    Sha256 m_sha;
    uint64_t m_fnv = kFnvOffsetBasis64;
    uint64_t m_records = 0;
};

// ---------------------------------------------------------------------------
// Grapheme cluster / combining mark & ordered font fallback chain validator
// (verifies docs/localization.md §6 invariant: never split base + combining marks)
// ---------------------------------------------------------------------------
enum class FallbackFont : uint8_t {
    GameMain = 0,
    CjkFallback,
    ArabFallback,
    HebrewFallback,
    LatinFallback,
    SymbolEmoji,
    MissingGlyph,
};

struct GraphemeCluster {
    size_t byteOffset = 0;
    size_t byteLength = 0;
    uint32_t baseCodePoint = 0;
    uint32_t codePointCount = 0;
    uint32_t combiningMarkCount = 0;
    bool hasZwj = false;
    FallbackFont selectedFont = FallbackFont::MissingGlyph;
};

[[nodiscard]] inline bool IsCombiningMarkOrExtend(uint32_t cp) noexcept {
    // Combining Diacritical Marks (Latin/Greek/etc.)
    if (cp >= 0x0300u && cp <= 0x036Fu) return true;
    // Combining Diacritical Marks Extended / Supplement / Half Marks
    if (cp >= 0x1AB0u && cp <= 0x1AFFu) return true;
    if (cp >= 0x1DC0u && cp <= 0x1DFFu) return true;
    if (cp >= 0xFE20u && cp <= 0xFE2Fu) return true;
    // Arabic Tashkeel / Harakat combining vowels & marks
    if (cp >= 0x064Bu && cp <= 0x065Fu) return true;
    if (cp == 0x0670u) return true;
    // Hebrew Niqqud combining points
    if (cp >= 0x0591u && cp <= 0x05BDu) return true;
    if (cp == 0x05BFu || cp == 0x05C1u || cp == 0x05C2u) return true;
    // Kana voiced/semi-voiced combining marks
    if (cp == 0x3099u || cp == 0x309Au) return true;
    // Variation Selectors (VS1..VS16)
    if (cp >= 0xFE00u && cp <= 0xFE0Fu) return true;
    // Emoji skin tone modifiers extend the preceding emoji before any ZWJ.
    if (cp >= 0x1F3FBu && cp <= 0x1F3FFu) {
        return true;
    }
    return false;
}

[[nodiscard]] inline bool IsBidiControl(uint32_t cp) noexcept {
    return cp == 0x200Eu || cp == 0x200Fu || (cp >= 0x202Au && cp <= 0x202Eu) ||
           (cp >= 0x2066u && cp <= 0x2069u);
}

[[nodiscard]] inline bool IsCjkCodePoint(uint32_t cp) noexcept {
    if (cp >= 0x3000u && cp <= 0x30FFu) return true;   // CJK Punctuation, Hiragana, Katakana
    if (cp >= 0x3400u && cp <= 0x4DBFu) return true;   // CJK Extension A
    if (cp >= 0x4E00u && cp <= 0x9FFFu) return true;   // CJK Unified Ideographs
    if (cp >= 0xAC00u && cp <= 0xD7AFu) return true;   // Hangul Syllables
    if (cp >= 0xFF00u && cp <= 0xFFEFu) return true;   // Fullwidth forms
    if (cp >= 0x20000u && cp <= 0x2A6DFu) return true; // CJK Extension B
    return false;
}

[[nodiscard]] inline bool IsArabicCodePoint(uint32_t cp) noexcept {
    return (cp >= 0x0600u && cp <= 0x06FFu) || (cp >= 0x0750u && cp <= 0x077Fu);
}

[[nodiscard]] inline bool IsHebrewCodePoint(uint32_t cp) noexcept {
    return cp >= 0x0590u && cp <= 0x05FFu;
}

[[nodiscard]] inline bool IsEmojiOrSymbolCodePoint(uint32_t cp) noexcept {
    return cp == 0x2764u || (cp >= 0x1F300u && cp <= 0x1FAFFu);
}

[[nodiscard]] inline FallbackFont SelectFontForCluster(uint32_t baseCp, bool hasCombining) noexcept {
    if (IsBidiControl(baseCp)) {
        return FallbackFont::GameMain;
    }
    if (baseCp >= 0x20u && baseCp <= 0x7Eu && !hasCombining) {
        return FallbackFont::GameMain;
    }
    if (IsCjkCodePoint(baseCp)) {
        return FallbackFont::CjkFallback;
    }
    if (IsArabicCodePoint(baseCp)) {
        return FallbackFont::ArabFallback;
    }
    if (IsHebrewCodePoint(baseCp)) {
        return FallbackFont::HebrewFallback;
    }
    if ((baseCp >= 0x20u && baseCp <= 0x024Fu) || (baseCp >= 0x1E00u && baseCp <= 0x1EFFu)) {
        // Extended Latin or base ASCII paired with combining diacritics
        return FallbackFont::LatinFallback;
    }
    if (IsEmojiOrSymbolCodePoint(baseCp)) {
        return FallbackFont::SymbolEmoji;
    }
    return FallbackFont::MissingGlyph;
}

// Fixture for the limited sequences in CASE-02. It does not implement UAX #29
// or certify a host's actual shaping, font selection or BiDi ordering.
[[nodiscard]] inline bool SegmentGraphemeClusters(StringView utf8, Array<GraphemeCluster>& outClusters) noexcept {
    outClusters.Clear();
    if (!ValidateUtf8(utf8.Data(), utf8.Size()).IsValid()) {
        return false;
    }
    if (utf8.Size() > 0 && !outClusters.Reserve(utf8.Size())) {
        return false;
    }
    const uint8_t* bytes = reinterpret_cast<const uint8_t*>(utf8.Data());
    size_t offset = 0;
    while (offset < utf8.Size()) {
        const Utf8Decoded first = DecodeUtf8(bytes, utf8.Size(), offset);
        if (first.error != Utf8Error::Ok) {
            return false;
        }
        GraphemeCluster cluster{};
        cluster.byteOffset = offset;
        cluster.byteLength = first.byteLength;
        cluster.baseCodePoint = first.codePoint;
        cluster.codePointCount = 1;
        offset += first.byteLength;

        while (offset < utf8.Size()) {
            const Utf8Decoded next = DecodeUtf8(bytes, utf8.Size(), offset);
            if (next.error != Utf8Error::Ok) {
                return false;
            }
            if (IsCombiningMarkOrExtend(next.codePoint)) {
                cluster.byteLength += next.byteLength;
                ++cluster.codePointCount;
                ++cluster.combiningMarkCount;
                offset += next.byteLength;
                continue;
            }
            // ZWJ joiner (U+200D) binds following emoji codepoint into the same cluster.
            if (next.codePoint == 0x200Du) {
                cluster.byteLength += next.byteLength;
                ++cluster.codePointCount;
                cluster.hasZwj = true;
                offset += next.byteLength;
                if (offset < utf8.Size()) {
                    const Utf8Decoded joined = DecodeUtf8(bytes, utf8.Size(), offset);
                    if (joined.error != Utf8Error::Ok) {
                        return false;
                    }
                    cluster.byteLength += joined.byteLength;
                    ++cluster.codePointCount;
                    offset += joined.byteLength;
                }
                continue;
            }
            break;
        }
        cluster.selectedFont = SelectFontForCluster(cluster.baseCodePoint, cluster.combiningMarkCount > 0);
        if (!outClusters.TryPushBack(cluster)) {
            return false;
        }
    }
    return true;
}

[[nodiscard]] inline bool ContainsSubstr(StringView text, StringView needle) noexcept {
    if (needle.Size() == 0) {
        return true;
    }
    if (text.Size() < needle.Size() || text.Data() == nullptr || needle.Data() == nullptr) {
        return false;
    }
    for (size_t i = 0; i + needle.Size() <= text.Size(); ++i) {
        if (memcmp(text.Data() + i, needle.Data(), needle.Size()) == 0) {
            return true;
        }
    }
    return false;
}

} // namespace nova::loc_bidi

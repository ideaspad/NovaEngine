#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <new>
#include <utility>

#include "foundation.hpp"
#include "hash/flat_hash_map.hpp"
#include "hash/hash.hpp"
#include "math/pcg32.hpp"
#include "memory/allocator.hpp"
#include "text/string.hpp"
#include "text/string_name.hpp"
#include "text/string_view.hpp"
#include "text/utf8.hpp"

namespace {

using nova::AllocatorContext;
using nova::DecodeUtf8;
using nova::EncodeUtf8;
using nova::Fnv1a64;
using nova::FlatHashMap;
using nova::FoundationVersionTag;
using nova::Hash64;
using nova::HashKey;
using nova::HeapAllocator;
using nova::IAllocator;
using nova::IsUtf8Continuation;
using nova::MakeAllocatorContext;
using nova::Pcg32;
using nova::String;
using nova::StringInternTable;
using nova::StringName;
using nova::StringView;
using nova::Utf8Decoded;
using nova::Utf8Error;
using nova::Utf8SequenceLength;
using nova::Utf8Validation;
using nova::ValidateUtf8;

// Deterministic FNV-1a64 fingerprint accumulator; all inputs widened to fixed
// integer widths so Emscripten wasm32 profiles and Android Native match bit-for-bit.
struct Fingerprint {
    uint64_t state = nova::kFnvOffsetBasis64;

    void MixU64(uint64_t value) noexcept {
        for (uint32_t i = 0; i < 8; ++i) {
            state ^= (value >> (i * 8u)) & UINT64_C(0xFF);
            state *= nova::kFnvPrime64;
        }
    }

    void MixBytes(const void* data, size_t size) noexcept {
        MixU64(static_cast<uint64_t>(size));
        if (data == nullptr || size == 0) {
            return;
        }
        const uint8_t* bytes = static_cast<const uint8_t*>(data);
        for (size_t i = 0; i < size; ++i) {
            state ^= static_cast<uint64_t>(bytes[i]);
            state *= nova::kFnvPrime64;
        }
    }

    void MixView(StringView view) noexcept { MixBytes(view.Data(), view.Size()); }
};

struct RunnerStats {
    uint64_t checks = 0;
    uint64_t failures = 0;
    const char* currentSuite = "";

    void Check(bool condition, const char* expr, int line) noexcept {
        ++checks;
        if (!condition) {
            ++failures;
            if (failures <= 32) {
                printf("FAIL [%s] line %d: %s\n", currentSuite, line, expr);
            }
        }
    }
};

#define HARDEN_CHECK(stats, cond) (stats).Check(static_cast<bool>(cond), #cond, __LINE__)

// Fault-injecting wrapper backed by Foundation's HeapAllocator so every real
// allocation exercises HeapAllocator's ownership/size/alignment accounting.
class FaultInjectAllocator final : public IAllocator {
public:
    FaultInjectAllocator() noexcept = default;
    ~FaultInjectAllocator() override = default;

    FaultInjectAllocator(const FaultInjectAllocator&) = delete;
    FaultInjectAllocator& operator=(const FaultInjectAllocator&) = delete;

    [[nodiscard]] uint64_t InstanceId() const noexcept override { return m_heap.InstanceId(); }
    [[nodiscard]] AllocatorContext Context() noexcept { return MakeAllocatorContext(*this); }

    [[nodiscard]] void* Allocate(size_t sizeBytes, size_t alignment) noexcept override {
        ++m_attempts;
        if (m_failAll || (m_failOnAttempt > 0 && static_cast<int64_t>(m_attempts) == m_failOnAttempt)) {
            ++m_injectedFailures;
            return nullptr;
        }
        return m_heap.Allocate(sizeBytes, alignment);
    }

    [[nodiscard]] bool Deallocate(void* ptr, size_t sizeBytes, size_t alignment) noexcept override {
        return m_heap.Deallocate(ptr, sizeBytes, alignment);
    }

    void FailNext() noexcept { m_failOnAttempt = static_cast<int64_t>(m_attempts + 1); }
    void FailAfterN(uint64_t succeedCount) noexcept {
        m_failOnAttempt = static_cast<int64_t>(m_attempts + succeedCount + 1);
    }
    void FailAll() noexcept { m_failAll = true; }
    void AllowAll() noexcept {
        m_failAll = false;
        m_failOnAttempt = -1;
    }

    [[nodiscard]] uint64_t Attempts() const noexcept { return m_attempts; }
    [[nodiscard]] uint64_t InjectedFailures() const noexcept { return m_injectedFailures; }
    [[nodiscard]] uint64_t ActiveCount() const noexcept { return m_heap.ActiveCount(); }
    [[nodiscard]] uint64_t ActiveBytes() const noexcept { return m_heap.ActiveBytes(); }
    [[nodiscard]] uint64_t TotalAllocs() const noexcept { return m_heap.TotalAllocationCount(); }
    [[nodiscard]] uint64_t TotalFrees() const noexcept { return m_heap.TotalDeallocationCount(); }
    [[nodiscard]] uint64_t InvalidDeallocs() const noexcept { return m_heap.InvalidDeallocationCount(); }
    [[nodiscard]] uint64_t CrossDeallocs() const noexcept { return m_heap.CrossContextDeallocationCount(); }

private:
    HeapAllocator m_heap{};
    uint64_t m_attempts = 0;
    uint64_t m_injectedFailures = 0;
    int64_t m_failOnAttempt = -1;
    bool m_failAll = false;
};

struct AllocTotals {
    uint64_t totalAllocs = 0;
    uint64_t totalFrees = 0;
    uint64_t activeCount = 0;
    uint64_t activeBytes = 0;
    uint64_t invalidDeallocs = 0;
    uint64_t crossDeallocs = 0;

    void Absorb(const FaultInjectAllocator& alloc) noexcept {
        totalAllocs += alloc.TotalAllocs();
        totalFrees += alloc.TotalFrees();
        activeCount += alloc.ActiveCount();
        activeBytes += alloc.ActiveBytes();
        invalidDeallocs += alloc.InvalidDeallocs();
        crossDeallocs += alloc.CrossDeallocs();
    }

    void AbsorbHeap(const HeapAllocator& alloc) noexcept {
        totalAllocs += alloc.TotalAllocationCount();
        totalFrees += alloc.TotalDeallocationCount();
        activeCount += alloc.ActiveCount();
        activeBytes += alloc.ActiveBytes();
        invalidDeallocs += alloc.InvalidDeallocationCount();
        crossDeallocs += alloc.CrossContextDeallocationCount();
    }
};

// Independent RFC 3629 UTF-8 oracle matching Foundation's documented error
// classification and precedence (TEXT-01).
struct OracleResult {
    Utf8Error error = Utf8Error::Ok;
    size_t errorOffset = 0;
    size_t codePointCount = 0;
    uint32_t firstCodePoint = 0;
    uint32_t firstByteLength = 0;
};

OracleResult ReferenceValidateUtf8(const uint8_t* data, size_t size) noexcept {
    OracleResult out;
    if (size != 0 && data == nullptr) {
        out.error = Utf8Error::InvalidLeadByte;
        out.errorOffset = 0;
        return out;
    }
    size_t pos = 0;
    while (pos < size) {
        const uint8_t b0 = data[pos];
        uint32_t expectedLen = 0;
        uint32_t cp = 0;
        uint32_t minCp = 0;

        if (b0 <= 0x7Fu) {
            expectedLen = 1;
            cp = b0;
            minCp = 0;
        } else if (b0 == 0xC0u || b0 == 0xC1u) {
            out.error = Utf8Error::OverlongEncoding;
            out.errorOffset = pos;
            return out;
        } else if (b0 >= 0xC2u && b0 <= 0xDFu) {
            expectedLen = 2;
            cp = b0 & 0x1Fu;
            minCp = 0x80u;
        } else if (b0 >= 0xE0u && b0 <= 0xEFu) {
            expectedLen = 3;
            cp = b0 & 0x0Fu;
            minCp = 0x800u;
        } else if (b0 >= 0xF0u && b0 <= 0xF4u) {
            expectedLen = 4;
            cp = b0 & 0x07u;
            minCp = 0x10000u;
        } else {
            out.error = Utf8Error::InvalidLeadByte;
            out.errorOffset = pos;
            return out;
        }

        if (static_cast<size_t>(expectedLen) > size - pos) {
            out.error = Utf8Error::TruncatedSequence;
            out.errorOffset = pos;
            return out;
        }

        for (uint32_t i = 1; i < expectedLen; ++i) {
            const uint8_t cont = data[pos + i];
            if ((cont & 0xC0u) != 0x80u) {
                out.error = Utf8Error::InvalidContinuation;
                out.errorOffset = pos;
                return out;
            }
            cp = (cp << 6u) | (cont & 0x3Fu);
        }

        if (cp < minCp) {
            out.error = Utf8Error::OverlongEncoding;
            out.errorOffset = pos;
            return out;
        }
        if (cp >= 0xD800u && cp <= 0xDFFFu) {
            out.error = Utf8Error::SurrogateCodePoint;
            out.errorOffset = pos;
            return out;
        }
        if (cp > 0x10FFFFu) {
            out.error = Utf8Error::CodePointOutOfRange;
            out.errorOffset = pos;
            return out;
        }

        if (out.codePointCount == 0) {
            out.firstCodePoint = cp;
            out.firstByteLength = expectedLen;
        }
        pos += expectedLen;
        ++out.codePointCount;
    }
    return out;
}

uint64_t ConstantCollisionHash(void* context, const char* /*data*/, size_t /*size*/, uint64_t seed) noexcept {
    if (context != nullptr) {
        uint64_t* calls = static_cast<uint64_t*>(context);
        ++(*calls);
    }
    return UINT64_C(0xCAFEBABE0000002A) ^ (seed & UINT64_C(0xFF));
}

// Produces hashes sharing low 3 bits (all collide into bucket 5 when bucketCount==8)
// and progressively splitting as bucketCount doubles to 16, 32, 64, 128.
uint64_t LowBitSplitHash(void* /*context*/, const char* data, size_t size, uint64_t /*seed*/) noexcept {
    const uint64_t base = Fnv1a64(data, size);
    return (base << 3u) | UINT64_C(5);
}

void SelfMoveAssignHelper(String& dst, String& src) noexcept { dst = std::move(src); }

// ---------------------------------------------------------------------------
// Suite 1: Exhaustive UTF-8 code points, 1/2/3/4-byte boundary oracle
// ---------------------------------------------------------------------------
uint64_t RunSuiteUtf8Exhaustive(RunnerStats& stats) noexcept {
    stats.currentSuite = "UTF8_EXHAUSTIVE";
    Fingerprint fp;

    // 1. Exhaustive 256-byte lead & continuation classification.
    for (uint32_t b = 0; b < 256; ++b) {
        const uint8_t byte = static_cast<uint8_t>(b);
        const bool expectedCont = (b >= 0x80u && b <= 0xBFu);
        HARDEN_CHECK(stats, IsUtf8Continuation(byte) == expectedCont);
        uint32_t expectedLen = 0;
        if (b < 0x80u) {
            expectedLen = 1;
        } else if (b >= 0xC2u && b <= 0xDFu) {
            expectedLen = 2;
        } else if (b >= 0xE0u && b <= 0xEFu) {
            expectedLen = 3;
        } else if (b >= 0xF0u && b <= 0xF4u) {
            expectedLen = 4;
        }
        HARDEN_CHECK(stats, Utf8SequenceLength(byte) == expectedLen);
        fp.MixU64((static_cast<uint64_t>(expectedCont ? 1u : 0u) << 8u) | expectedLen);
    }

    // 2. Exhaustive all 1,114,112 Unicode code points U+0000..U+10FFFF:
    //    Encode -> Decode -> Validate + strict prefix truncation check.
    uint64_t validScalars = 0;
    uint64_t rejectedSurrogates = 0;
    uint64_t truncatedPrefixesVerified = 0;
    bool allRoundTripsOk = true;
    bool allSurrogatesUntouched = true;
    bool allTruncationsOk = true;

    for (uint32_t cp = 0; cp <= 0x10FFFFu; ++cp) {
        uint8_t buf[4] = {0xA5u, 0x5Au, 0x3Cu, 0xC3u};
        const uint32_t encodedLen = EncodeUtf8(cp, buf);
        if (cp >= 0xD800u && cp <= 0xDFFFu) {
            if (encodedLen != 0 || buf[0] != 0xA5u || buf[1] != 0x5Au || buf[2] != 0x3Cu || buf[3] != 0xC3u) {
                allSurrogatesUntouched = false;
            }
            ++rejectedSurrogates;
            continue;
        }
        const uint32_t expectedLen = (cp <= 0x7Fu) ? 1u : (cp <= 0x7FFu) ? 2u : (cp <= 0xFFFFu) ? 3u : 4u;
        if (encodedLen != expectedLen) {
            allRoundTripsOk = false;
            continue;
        }
        // Trailing bytes beyond encodedLen must remain untouched.
        const uint8_t sentinel[4] = {0xA5u, 0x5Au, 0x3Cu, 0xC3u};
        for (uint32_t t = encodedLen; t < 4; ++t) {
            if (buf[t] != sentinel[t]) {
                allRoundTripsOk = false;
            }
        }
        const Utf8Decoded dec = DecodeUtf8(buf, encodedLen, 0);
        const Utf8Validation val = ValidateUtf8(buf, encodedLen);
        if (dec.error != Utf8Error::Ok || dec.codePoint != cp || dec.byteLength != encodedLen || !val.IsValid() ||
            val.codePointCount != 1 || val.byteCount != encodedLen || val.errorOffset != 0) {
            allRoundTripsOk = false;
        }
        // Strict prefixes of multi-byte scalar values must report TruncatedSequence at 0.
        for (uint32_t prefixLen = 1; prefixLen < encodedLen; ++prefixLen) {
            const Utf8Validation truncVal = ValidateUtf8(buf, prefixLen);
            if (truncVal.error != Utf8Error::TruncatedSequence || truncVal.errorOffset != 0 ||
                truncVal.codePointCount != 0 || truncVal.byteCount != prefixLen) {
                allTruncationsOk = false;
            }
            ++truncatedPrefixesVerified;
        }
        // Sampled mixing every 257th scalar keeps fingerprint sensitive to byte layout.
        if ((cp % 257u) == 0u || cp == 0x7Fu || cp == 0x80u || cp == 0x7FFu || cp == 0x800u || cp == 0xD7FFu ||
            cp == 0xE000u || cp == 0xFFFFu || cp == 0x10000u || cp == 0x10FFFFu) {
            fp.MixU64(cp);
            fp.MixBytes(buf, encodedLen);
        }
        ++validScalars;
    }

    HARDEN_CHECK(stats, validScalars == 1112064u);
    HARDEN_CHECK(stats, rejectedSurrogates == 2048u);
    HARDEN_CHECK(stats, allRoundTripsOk);
    HARDEN_CHECK(stats, allSurrogatesUntouched);
    HARDEN_CHECK(stats, allTruncationsOk);
    fp.MixU64(validScalars);
    fp.MixU64(rejectedSurrogates);
    fp.MixU64(truncatedPrefixesVerified);

    // 3. Out-of-range EncodeUtf8 boundary points (> U+10FFFF).
    const uint32_t invalidEncodePoints[] = {0x110000u, 0x110001u, 0x1FFFFFu, 0x200000u,
                                            0x7FFFFFFFu, 0x80000000u, 0xFFFFFFFEu, 0xFFFFFFFFu};
    for (size_t i = 0; i < sizeof(invalidEncodePoints) / sizeof(invalidEncodePoints[0]); ++i) {
        uint8_t buf[4] = {0x11u, 0x22u, 0x33u, 0x44u};
        HARDEN_CHECK(stats, EncodeUtf8(invalidEncodePoints[i], buf) == 0);
        HARDEN_CHECK(stats, buf[0] == 0x11u && buf[1] == 0x22u && buf[2] == 0x33u && buf[3] == 0x44u);
    }

    // 4. Exhaustive 1-byte (256) and 2-byte (65,536) decoder/validator vs RFC 3629 oracle.
    bool oneByteAllMatch = true;
    uint64_t oneByteErrorHistogram[7] = {};
    for (uint32_t b0 = 0; b0 < 256; ++b0) {
        const uint8_t seq[1] = {static_cast<uint8_t>(b0)};
        const Utf8Validation val = ValidateUtf8(seq, 1);
        const Utf8Decoded dec = DecodeUtf8(seq, 1, 0);
        const OracleResult ref = ReferenceValidateUtf8(seq, 1);
        if (val.error != ref.error || val.errorOffset != ref.errorOffset || val.codePointCount != ref.codePointCount ||
            dec.error != ref.error || (ref.error == Utf8Error::Ok && (dec.codePoint != ref.firstCodePoint || dec.byteLength != 1))) {
            oneByteAllMatch = false;
        }
        ++oneByteErrorHistogram[static_cast<uint8_t>(val.error)];
    }
    HARDEN_CHECK(stats, oneByteAllMatch);
    // Exact 1-byte counts: 128 ASCII Ok, 75 InvalidLeadByte (80..BF=64 + F5..FF=11),
    // 2 OverlongEncoding (C0,C1), 51 TruncatedSequence (C2..F4).
    HARDEN_CHECK(stats, oneByteErrorHistogram[static_cast<uint8_t>(Utf8Error::Ok)] == 128u);
    HARDEN_CHECK(stats, oneByteErrorHistogram[static_cast<uint8_t>(Utf8Error::InvalidLeadByte)] == 75u);
    HARDEN_CHECK(stats, oneByteErrorHistogram[static_cast<uint8_t>(Utf8Error::OverlongEncoding)] == 2u);
    HARDEN_CHECK(stats, oneByteErrorHistogram[static_cast<uint8_t>(Utf8Error::TruncatedSequence)] == 51u);

    bool twoByteAllMatch = true;
    uint64_t twoByteErrorHistogram[7] = {};
    for (uint32_t b0 = 0; b0 < 256; ++b0) {
        for (uint32_t b1 = 0; b1 < 256; ++b1) {
            const uint8_t seq[2] = {static_cast<uint8_t>(b0), static_cast<uint8_t>(b1)};
            const Utf8Validation val = ValidateUtf8(seq, 2);
            const OracleResult ref = ReferenceValidateUtf8(seq, 2);
            if (val.error != ref.error || val.errorOffset != ref.errorOffset ||
                val.codePointCount != ref.codePointCount) {
                twoByteAllMatch = false;
            }
            ++twoByteErrorHistogram[static_cast<uint8_t>(val.error)];
        }
    }
    HARDEN_CHECK(stats, twoByteAllMatch);
    for (size_t i = 0; i < 7; ++i) {
        fp.MixU64(oneByteErrorHistogram[i]);
        fp.MixU64(twoByteErrorHistogram[i]);
    }

    // 5. Critical 3-byte & 4-byte boundary matrix (overlongs, surrogates, >U+10FFFF,
    //    error-precedence combinations, BOM & Unicode non-characters).
    const uint8_t criticalBytes[] = {0x00u, 0x41u, 0x7Fu, 0x80u, 0x8Fu, 0x90u, 0x9Fu, 0xA0u, 0xBFu, 0xC0u, 0xFFu};
    const size_t criticalCount = sizeof(criticalBytes) / sizeof(criticalBytes[0]);

    bool threeByteMatrixOk = true;
    uint64_t threeByteCounts[7] = {};
    for (uint32_t b0 = 0xE0u; b0 <= 0xEFu; ++b0) {
        for (size_t i1 = 0; i1 < criticalCount; ++i1) {
            for (size_t i2 = 0; i2 < criticalCount; ++i2) {
                const uint8_t seq[3] = {static_cast<uint8_t>(b0), criticalBytes[i1], criticalBytes[i2]};
                const Utf8Validation val = ValidateUtf8(seq, 3);
                const Utf8Decoded dec = DecodeUtf8(seq, 3, 0);
                const OracleResult ref = ReferenceValidateUtf8(seq, 3);
                if (val.error != ref.error || val.errorOffset != ref.errorOffset ||
                    val.codePointCount != ref.codePointCount || dec.error != ref.error) {
                    threeByteMatrixOk = false;
                }
                ++threeByteCounts[static_cast<uint8_t>(val.error)];
            }
        }
    }
    HARDEN_CHECK(stats, threeByteMatrixOk);

    bool fourByteMatrixOk = true;
    uint64_t fourByteCounts[7] = {};
    for (uint32_t b0 = 0xF0u; b0 <= 0xF4u; ++b0) {
        for (size_t i1 = 0; i1 < criticalCount; ++i1) {
            for (size_t i2 = 0; i2 < criticalCount; ++i2) {
                for (size_t i3 = 0; i3 < criticalCount; ++i3) {
                    const uint8_t seq[4] = {static_cast<uint8_t>(b0), criticalBytes[i1], criticalBytes[i2],
                                            criticalBytes[i3]};
                    const Utf8Validation val = ValidateUtf8(seq, 4);
                    const Utf8Decoded dec = DecodeUtf8(seq, 4, 0);
                    const OracleResult ref = ReferenceValidateUtf8(seq, 4);
                    if (val.error != ref.error || val.errorOffset != ref.errorOffset ||
                        val.codePointCount != ref.codePointCount || dec.error != ref.error) {
                        fourByteMatrixOk = false;
                    }
                    ++fourByteCounts[static_cast<uint8_t>(val.error)];
                }
            }
        }
    }
    HARDEN_CHECK(stats, fourByteMatrixOk);
    for (size_t i = 0; i < 7; ++i) {
        fp.MixU64(threeByteCounts[i]);
        fp.MixU64(fourByteCounts[i]);
    }

    // Explicit precedence & boundary checks.
    const uint8_t overlongSurrogate4[4] = {0xF0u, 0x8Du, 0xA0u, 0x80u}; // overlong U+D800
    HARDEN_CHECK(stats, ValidateUtf8(overlongSurrogate4, 4).error == Utf8Error::OverlongEncoding);
    const uint8_t truncBeforeBadCont[2] = {0xE0u, 0x41u};
    HARDEN_CHECK(stats, ValidateUtf8(truncBeforeBadCont, 2).error == Utf8Error::TruncatedSequence);
    const uint8_t badContBeforeOverlong[3] = {0xE0u, 0x80u, 0x41u};
    HARDEN_CHECK(stats, ValidateUtf8(badContBeforeOverlong, 3).error == Utf8Error::InvalidContinuation);
    const uint8_t badContBeforeSurrogate[3] = {0xEDu, 0xA0u, 0x41u};
    HARDEN_CHECK(stats, ValidateUtf8(badContBeforeSurrogate, 3).error == Utf8Error::InvalidContinuation);
    const uint8_t badContBeforeRange[4] = {0xF4u, 0x90u, 0x80u, 0x41u};
    HARDEN_CHECK(stats, ValidateUtf8(badContBeforeRange, 4).error == Utf8Error::InvalidContinuation);
    const uint8_t bom[3] = {0xEFu, 0xBBu, 0xBFu};
    const Utf8Decoded bomDec = DecodeUtf8(bom, 3, 0);
    HARDEN_CHECK(stats, bomDec.error == Utf8Error::Ok && bomDec.codePoint == 0xFEFFu && bomDec.byteLength == 3);
    // Unicode non-characters are valid scalar values in UTF-8.
    const uint32_t nonChars[] = {0xFDD0u, 0xFDEFu, 0xFFFEu, 0xFFFFu, 0x10FFFEu, 0x10FFFFu};
    for (size_t i = 0; i < sizeof(nonChars) / sizeof(nonChars[0]); ++i) {
        uint8_t tmp[4] = {};
        const uint32_t len = EncodeUtf8(nonChars[i], tmp);
        const Utf8Validation v = ValidateUtf8(tmp, len);
        const Utf8Decoded d = DecodeUtf8(tmp, len, 0);
        HARDEN_CHECK(stats, len >= 3 && v.IsValid() && d.error == Utf8Error::Ok && d.codePoint == nonChars[i]);
        fp.MixU64(d.codePoint);
    }

    // R7 UTF-8 explicit boundary & null-output checks:
    // max overlong 2/3/4-byte forms, exact surrogate neighbors U+D7FF/U+D800/U+DFFF/U+E000,
    // U+10FFFF vs U+110000 vs 0xF5 lead, EncodeUtf8(cp, nullptr), and char* overload signed-byte safety.
    {
        const uint8_t overlong2Max[2] = {0xC1u, 0xBFu};
        const uint8_t overlong3Max[3] = {0xE0u, 0x9Fu, 0xBFu};
        const uint8_t overlong4Max[4] = {0xF0u, 0x8Fu, 0xBFu, 0xBFu};
        HARDEN_CHECK(stats, ValidateUtf8(overlong2Max, 2).error == Utf8Error::OverlongEncoding &&
                                ValidateUtf8(overlong2Max, 2).errorOffset == 0);
        HARDEN_CHECK(stats, ValidateUtf8(overlong3Max, 3).error == Utf8Error::OverlongEncoding &&
                                ValidateUtf8(overlong3Max, 3).errorOffset == 0);
        HARDEN_CHECK(stats, ValidateUtf8(overlong4Max, 4).error == Utf8Error::OverlongEncoding &&
                                ValidateUtf8(overlong4Max, 4).errorOffset == 0);

        const uint8_t beforeSurr[3] = {0xEDu, 0x9Fu, 0xBFu};
        const uint8_t firstSurr[3] = {0xEDu, 0xA0u, 0x80u};
        const uint8_t lastSurr[3] = {0xEDu, 0xBFu, 0xBFu};
        const uint8_t afterSurr[3] = {0xEEu, 0x80u, 0x80u};
        const Utf8Decoded decBefore = DecodeUtf8(beforeSurr, 3, 0);
        const Utf8Decoded decAfter = DecodeUtf8(afterSurr, 3, 0);
        HARDEN_CHECK(stats, decBefore.error == Utf8Error::Ok && decBefore.codePoint == 0xD7FFu &&
                                decBefore.byteLength == 3);
        HARDEN_CHECK(stats, DecodeUtf8(firstSurr, 3, 0).error == Utf8Error::SurrogateCodePoint);
        HARDEN_CHECK(stats, DecodeUtf8(lastSurr, 3, 0).error == Utf8Error::SurrogateCodePoint);
        HARDEN_CHECK(stats, decAfter.error == Utf8Error::Ok && decAfter.codePoint == 0xE000u &&
                                decAfter.byteLength == 3);

        const uint8_t maxScalar[4] = {0xF4u, 0x8Fu, 0xBFu, 0xBFu};
        const uint8_t pastMaxScalar[4] = {0xF4u, 0x90u, 0x80u, 0x80u};
        const uint8_t leadF5[4] = {0xF5u, 0x80u, 0x80u, 0x80u};
        HARDEN_CHECK(stats, DecodeUtf8(maxScalar, 4, 0).error == Utf8Error::Ok &&
                                DecodeUtf8(maxScalar, 4, 0).codePoint == 0x10FFFFu);
        HARDEN_CHECK(stats, ValidateUtf8(pastMaxScalar, 4).error == Utf8Error::CodePointOutOfRange);
        HARDEN_CHECK(stats, ValidateUtf8(leadF5, 4).error == Utf8Error::InvalidLeadByte);

        // EncodeUtf8 null output buffer must return 0 safely for valid and invalid code points.
        HARDEN_CHECK(stats, EncodeUtf8(0x41u, nullptr) == 0);
        HARDEN_CHECK(stats, EncodeUtf8(0x4E2Du, nullptr) == 0);
        HARDEN_CHECK(stats, EncodeUtf8(0x1F600u, nullptr) == 0);
        HARDEN_CHECK(stats, EncodeUtf8(0xD800u, nullptr) == 0);
        HARDEN_CHECK(stats, EncodeUtf8(0x110000u, nullptr) == 0);

        // ValidateUtf8(const char*, size_t) null and negative signed-char handling.
        HARDEN_CHECK(stats, ValidateUtf8(static_cast<const char*>(nullptr), 0).IsValid());
        HARDEN_CHECK(stats, ValidateUtf8(static_cast<const char*>(nullptr), 3).error == Utf8Error::InvalidLeadByte);
        const char signedHighBytes[2] = {static_cast<char>(-1), static_cast<char>(-128)};
        HARDEN_CHECK(stats, ValidateUtf8(signedHighBytes, 2).error == Utf8Error::InvalidLeadByte &&
                                ValidateUtf8(signedHighBytes, 2).errorOffset == 0);
        fp.MixU64(decBefore.codePoint);
        fp.MixU64(decAfter.codePoint);
    }

    return fp.state;
}

// ---------------------------------------------------------------------------
// Suite 2: Malformed UTF-8 offset precision, non-NUL heap bounds & stream fuzz
// ---------------------------------------------------------------------------
uint64_t RunSuiteUtf8Offsets(RunnerStats& stats, uint64_t seed) noexcept {
    stats.currentSuite = "UTF8_OFFSETS";
    Fingerprint fp;

    // 1. Null and out-of-bounds offset boundaries.
    const Utf8Validation nullZero = ValidateUtf8(static_cast<const uint8_t*>(nullptr), 0);
    HARDEN_CHECK(stats, nullZero.IsValid() && nullZero.errorOffset == 0 && nullZero.codePointCount == 0 &&
                            nullZero.byteCount == 0);
    const Utf8Validation nullNonZero = ValidateUtf8(static_cast<const uint8_t*>(nullptr), 7);
    HARDEN_CHECK(stats, !nullNonZero.IsValid() && nullNonZero.error == Utf8Error::InvalidLeadByte &&
                            nullNonZero.errorOffset == 0 && nullNonZero.byteCount == 7);
    const Utf8Decoded decNull0 = DecodeUtf8(nullptr, 0, 0);
    const Utf8Decoded decNull5 = DecodeUtf8(nullptr, 5, 0);
    const uint8_t sample[4] = {'a', 'b', 'c', 'd'};
    const Utf8Decoded decAtEnd = DecodeUtf8(sample, 4, 4);
    const Utf8Decoded decPast = DecodeUtf8(sample, 4, 5);
    const Utf8Decoded decMax = DecodeUtf8(sample, 4, SIZE_MAX);
    HARDEN_CHECK(stats, decNull0.error == Utf8Error::TruncatedSequence && decNull0.byteLength == 0);
    HARDEN_CHECK(stats, decNull5.error == Utf8Error::TruncatedSequence && decNull5.byteLength == 0);
    HARDEN_CHECK(stats, decAtEnd.error == Utf8Error::TruncatedSequence && decAtEnd.byteLength == 0);
    HARDEN_CHECK(stats, decPast.error == Utf8Error::TruncatedSequence && decPast.byteLength == 0);
    HARDEN_CHECK(stats, decMax.error == Utf8Error::TruncatedSequence && decMax.byteLength == 0);

    // 2. Varied valid prefixes (including embedded NULs + 1/2/3/4-byte scalars)
    //    followed by each malformed error class + second trailing malformed byte
    //    to prove first-error stop and exact errorOffset/codePointCount.
    struct PrefixCase {
        uint8_t bytes[16];
        size_t byteLen;
        size_t cpCount;
    };
    const PrefixCase prefixes[] = {
        {{0}, 0, 0},
        {{0x00u}, 1, 1},                                                             // single NUL
        {{'A', 0x00u, 'Z'}, 3, 3},                                                   // ASCII + NUL
        {{0xC3u, 0xA9u, 0x00u}, 3, 2},                                               // U+00E9 + NUL
        {{0xE4u, 0xB8u, 0xADu, 0xE6u, 0x96u, 0x87u}, 6, 2},                          // 中文
        {{0xF0u, 0x9Fu, 0x98u, 0x80u, 0x00u, 0xC3u, 0xA9u}, 7, 3},                   // 😀 + NUL + é
        {{'!', 0xC2u, 0xA2u, 0xE2u, 0x82u, 0xACu, 0xF0u, 0x90u, 0x8Du, 0x88u}, 10, 4} // 1+2+3+4
    };
    struct BadTail {
        uint8_t bytes[6];
        size_t byteLen;
        Utf8Error expectedError;
    };
    const BadTail badTails[] = {
        {{0x80u, 0xFFu}, 2, Utf8Error::InvalidLeadByte},
        {{0xF5u, 0x80u, 0x80u, 0x80u}, 4, Utf8Error::InvalidLeadByte},
        {{0xC2u, 0x41u, 0xFFu}, 3, Utf8Error::InvalidContinuation},
        {{0xE4u, 0xB8u, 0x00u, 0xFFu}, 4, Utf8Error::InvalidContinuation},
        {{0xF0u, 0x9Fu, 0x98u, 0x7Fu}, 4, Utf8Error::InvalidContinuation},
        {{0xC2u}, 1, Utf8Error::TruncatedSequence},
        {{0xE4u, 0xB8u}, 2, Utf8Error::TruncatedSequence},
        {{0xF0u, 0x9Fu, 0x98u}, 3, Utf8Error::TruncatedSequence},
        {{0xC0u, 0xAFu, 0xFFu}, 3, Utf8Error::OverlongEncoding},
        {{0xC1u}, 1, Utf8Error::OverlongEncoding},
        {{0xE0u, 0x9Fu, 0xBFu, 0x80u}, 4, Utf8Error::OverlongEncoding},
        {{0xF0u, 0x8Fu, 0xBFu, 0xBFu, 0x80u}, 5, Utf8Error::OverlongEncoding},
        {{0xEDu, 0xA0u, 0x80u, 0xFFu}, 4, Utf8Error::SurrogateCodePoint},
        {{0xEDu, 0xBFu, 0xBFu, 0x41u}, 4, Utf8Error::SurrogateCodePoint},
        {{0xF4u, 0x90u, 0x80u, 0x80u, 0xFFu}, 5, Utf8Error::CodePointOutOfRange},
    };

    for (size_t p = 0; p < sizeof(prefixes) / sizeof(prefixes[0]); ++p) {
        for (size_t b = 0; b < sizeof(badTails) / sizeof(badTails[0]); ++b) {
            const size_t totalLen = prefixes[p].byteLen + badTails[b].byteLen;
            // Exact-sized heap allocation without NUL terminator so ASan catches
            // any 1-byte over-read past totalLen.
            uint8_t* exactBuf = static_cast<uint8_t*>(malloc(totalLen));
            HARDEN_CHECK(stats, exactBuf != nullptr);
            if (exactBuf == nullptr) {
                continue;
            }
            if (prefixes[p].byteLen > 0) {
                memcpy(exactBuf, prefixes[p].bytes, prefixes[p].byteLen);
            }
            memcpy(exactBuf + prefixes[p].byteLen, badTails[b].bytes, badTails[b].byteLen);

            const Utf8Validation val = ValidateUtf8(exactBuf, totalLen);
            HARDEN_CHECK(stats, !val.IsValid());
            HARDEN_CHECK(stats, val.error == badTails[b].expectedError);
            HARDEN_CHECK(stats, val.errorOffset == prefixes[p].byteLen);
            HARDEN_CHECK(stats, val.codePointCount == prefixes[p].cpCount);
            HARDEN_CHECK(stats, val.byteCount == totalLen);

            const Utf8Decoded decAtErr = DecodeUtf8(exactBuf, totalLen, prefixes[p].byteLen);
            HARDEN_CHECK(stats, decAtErr.error == badTails[b].expectedError && decAtErr.byteLength == 0);

            fp.MixU64(static_cast<uint64_t>(val.error));
            fp.MixU64(static_cast<uint64_t>(val.errorOffset));
            fp.MixU64(static_cast<uint64_t>(val.codePointCount));
            fp.MixU64(static_cast<uint64_t>(val.byteCount));
            free(exactBuf);
        }
    }

    // 3. 2,000 deterministic mixed/malformed UTF-8 fuzz streams vs reference oracle.
    Pcg32 rng(seed ^ UINT64_C(0x5554463800000002), 2);
    uint64_t fuzzValidCount = 0;
    uint64_t fuzzErrorCounts[7] = {};
    for (uint32_t iter = 0; iter < 2000; ++iter) {
        uint8_t buf[96] = {};
        size_t len = 0;
        const uint32_t mode = rng.NextU32() % 4u;
        if (mode == 0) {
            // Pure random bytes (0..64 bytes)
            len = rng.NextU32() % 65u;
            for (size_t i = 0; i < len; ++i) {
                buf[i] = static_cast<uint8_t>(rng.NextU32() & 0xFFu);
            }
        } else {
            // Valid prefix of 0..16 random scalar values (including NUL, 2/3/4-byte)
            const uint32_t prefixCps = rng.NextU32() % 17u;
            for (uint32_t k = 0; k < prefixCps && len + 4 <= 80; ++k) {
                const uint32_t bucket = rng.NextU32() % 5u;
                uint32_t cp = 0;
                if (bucket == 0) {
                    cp = 0; // embedded NUL
                } else if (bucket == 1) {
                    cp = rng.NextU32() % 0x80u;
                } else if (bucket == 2) {
                    cp = 0x80u + (rng.NextU32() % (0x800u - 0x80u));
                } else if (bucket == 3) {
                    const uint32_t raw = 0x800u + (rng.NextU32() % (0x10000u - 0x800u - 0x800u));
                    cp = raw >= 0xD800u ? raw + 0x800u : raw;
                } else {
                    cp = 0x10000u + (rng.NextU32() % (0x110000u - 0x10000u));
                }
                uint8_t enc[4] = {};
                const uint32_t encLen = EncodeUtf8(cp, enc);
                memcpy(buf + len, enc, encLen);
                len += encLen;
            }
            if (mode == 2 && len > 0) {
                // Inject 1..3 random byte mutations inside the buffer.
                const uint32_t flips = 1u + (rng.NextU32() % 3u);
                for (uint32_t f = 0; f < flips; ++f) {
                    const size_t idx = rng.NextU32() % len;
                    buf[idx] = static_cast<uint8_t>(rng.NextU32() & 0xFFu);
                }
            } else if (mode == 3 && len > 1) {
                // Random truncation mid-stream.
                len = 1u + (rng.NextU32() % (len - 1u));
            }
        }

        const Utf8Validation val = ValidateUtf8(buf, len);
        const OracleResult ref = ReferenceValidateUtf8(buf, len);
        HARDEN_CHECK(stats, val.error == ref.error);
        HARDEN_CHECK(stats, val.errorOffset == ref.errorOffset);
        HARDEN_CHECK(stats, val.codePointCount == ref.codePointCount);
        HARDEN_CHECK(stats, val.byteCount == len);

        if (val.IsValid()) {
            ++fuzzValidCount;
            // Walk every code point via DecodeUtf8 and confirm exact re-encode identity.
            size_t pos = 0;
            size_t walked = 0;
            uint8_t reenc[96] = {};
            size_t reencLen = 0;
            while (pos < len) {
                const Utf8Decoded dec = DecodeUtf8(buf, len, pos);
                HARDEN_CHECK(stats, dec.error == Utf8Error::Ok && dec.byteLength >= 1 && dec.byteLength <= 4);
                uint8_t tmp[4] = {};
                const uint32_t n = EncodeUtf8(dec.codePoint, tmp);
                HARDEN_CHECK(stats, n == dec.byteLength);
                memcpy(reenc + reencLen, tmp, n);
                reencLen += n;
                pos += dec.byteLength;
                ++walked;
            }
            HARDEN_CHECK(stats, pos == len && walked == val.codePointCount && reencLen == len);
            if (len > 0) {
                HARDEN_CHECK(stats, memcmp(buf, reenc, len) == 0);
            }
        }
        ++fuzzErrorCounts[static_cast<uint8_t>(val.error)];
        fp.MixU64(static_cast<uint64_t>(val.error));
        fp.MixU64(static_cast<uint64_t>(val.errorOffset));
        fp.MixU64(static_cast<uint64_t>(val.codePointCount));
    }

    HARDEN_CHECK(stats, fuzzValidCount > 0);
    for (size_t i = 0; i < 7; ++i) {
        fp.MixU64(fuzzErrorCounts[i]);
    }
    return fp.state;
}

// ---------------------------------------------------------------------------
// Suite 3: StringView bounds, overflow safety, non-NUL heap slices & NUL ops
// ---------------------------------------------------------------------------
uint64_t RunSuiteStringView(RunnerStats& stats) noexcept {
    stats.currentSuite = "STRING_VIEW";
    Fingerprint fp;

    // 1. Null and empty equivalences.
    const StringView vDefault;
    const StringView vNullCstr(static_cast<const char*>(nullptr));
    const StringView vNullLen0(nullptr, 0);
    const StringView vNullLen5(nullptr, 5);
    const StringView vNullLenMax(nullptr, SIZE_MAX);
    const StringView vEmptyLiteral("");
    const StringView vZeroSlice("abcdef", 0);

    const StringView empties[] = {vDefault, vNullCstr, vNullLen0, vNullLen5, vNullLenMax, vEmptyLiteral, vZeroSlice};
    for (size_t i = 0; i < sizeof(empties) / sizeof(empties[0]); ++i) {
        HARDEN_CHECK(stats, empties[i].IsEmpty() && empties[i].Size() == 0 && empties[i].ByteLength() == 0);
        HARDEN_CHECK(stats, !empties[i].ContainsEmbeddedNul());
        HARDEN_CHECK(stats, empties[i].CheckUtf8().IsValid() && empties[i].CheckUtf8().codePointCount == 0);
        HARDEN_CHECK(stats, empties[i].StartsWith(vDefault) && empties[i].EndsWith(vDefault));
        HARDEN_CHECK(stats, empties[i].StartsWith(vEmptyLiteral) && empties[i].EndsWith(vEmptyLiteral));
        HARDEN_CHECK(stats, !empties[i].StartsWith("a") && !empties[i].EndsWith("a"));
        HARDEN_CHECK(stats, empties[i].First(0).IsEmpty() && empties[i].Last(0).IsEmpty());
        HARDEN_CHECK(stats, empties[i].First(1).IsEmpty() && empties[i].Last(1).IsEmpty());
        HARDEN_CHECK(stats, empties[i].First(SIZE_MAX).IsEmpty() && empties[i].Last(SIZE_MAX).IsEmpty());
        for (size_t j = 0; j < sizeof(empties) / sizeof(empties[0]); ++j) {
            HARDEN_CHECK(stats, empties[i] == empties[j] && !(empties[i] != empties[j]));
        }
        StringView sub("sentinel");
        HARDEN_CHECK(stats, empties[i].TrySubstr(0, 0, sub) && sub.IsEmpty());
        StringView untouched("sentinel");
        HARDEN_CHECK(stats, !empties[i].TrySubstr(0, 1, untouched) && untouched == StringView("sentinel"));
        HARDEN_CHECK(stats, !empties[i].TrySubstr(1, 0, untouched) && untouched == StringView("sentinel"));
        HARDEN_CHECK(stats, !empties[i].TrySubstr(SIZE_MAX, 0, untouched) && untouched == StringView("sentinel"));
        HARDEN_CHECK(stats, !empties[i].TrySubstr(0, SIZE_MAX, untouched) && untouched == StringView("sentinel"));
        fp.MixU64(Fnv1a64(empties[i]));
        fp.MixU64(Hash64(empties[i], 7));
    }

    // 2. Non-NUL-terminated exact-sized heap buffers (ASan catches 1-byte over-read).
    const char rawPattern[] = {'N', 'o', 'v', 'a', '\0', 'E', 'n', 'g', static_cast<char>(0xC3u),
                               static_cast<char>(0xA9u), static_cast<char>(0xFFu), '!'};
    const size_t patternLen = sizeof(rawPattern);
    for (size_t n = 1; n <= patternLen; ++n) {
        char* heapBuf = static_cast<char*>(malloc(n));
        HARDEN_CHECK(stats, heapBuf != nullptr);
        if (heapBuf == nullptr) {
            continue;
        }
        memcpy(heapBuf, rawPattern, n);
        const StringView view = StringView::FromBytes(heapBuf, n);
        HARDEN_CHECK(stats, view.Size() == n && view.ByteLength() == n && !view.IsEmpty());
        HARDEN_CHECK(stats, view[0] == rawPattern[0] && view[n - 1] == rawPattern[n - 1]);
        HARDEN_CHECK(stats, view == StringView::FromBytes(rawPattern, n));
        HARDEN_CHECK(stats, view.StartsWith(StringView::FromBytes(rawPattern, n)));
        HARDEN_CHECK(stats, view.EndsWith(StringView::FromBytes(rawPattern, n)));
        HARDEN_CHECK(stats, view.StartsWith(StringView::FromBytes(rawPattern, 1)));
        HARDEN_CHECK(stats, view.EndsWith(StringView::FromBytes(rawPattern + n - 1, 1)));
        HARDEN_CHECK(stats, view.ContainsEmbeddedNul() == (n >= 5));
        const Utf8Validation utf8 = view.CheckUtf8();
        // Byte index 10 (0xFF) is invalid UTF-8 lead; index 8 (0xC3) alone at n==9 is truncated.
        if (n < 9) {
            HARDEN_CHECK(stats, utf8.IsValid());
        } else if (n == 9) {
            HARDEN_CHECK(stats, utf8.error == Utf8Error::TruncatedSequence && utf8.errorOffset == 8);
        } else if (n == 10) {
            HARDEN_CHECK(stats, utf8.IsValid());
        } else {
            HARDEN_CHECK(stats, utf8.error == Utf8Error::InvalidLeadByte && utf8.errorOffset == 10);
        }
        fp.MixU64(Fnv1a64(view));
        fp.MixU64(Hash64(view, 99));
        fp.MixU64(HashKey(view));
        fp.MixU64(static_cast<uint64_t>(utf8.error));
        fp.MixU64(static_cast<uint64_t>(utf8.errorOffset));
        free(heapBuf);
    }

    // 3. Overflow-safe TrySubstr / Substr / First / Last on non-empty view.
    const char abc[] = {'a', '\0', 'b', 'c', '\0', 'd'};
    const StringView sv(abc, 6);
    StringView guard("keep-me");
    HARDEN_CHECK(stats, !sv.TrySubstr(1, SIZE_MAX, guard) && guard == StringView("keep-me"));
    HARDEN_CHECK(stats, !sv.TrySubstr(6, 1, guard) && guard == StringView("keep-me"));
    HARDEN_CHECK(stats, !sv.TrySubstr(7, 0, guard) && guard == StringView("keep-me"));
    HARDEN_CHECK(stats, !sv.TrySubstr(SIZE_MAX, 0, guard) && guard == StringView("keep-me"));
    HARDEN_CHECK(stats, !sv.TrySubstr(SIZE_MAX, SIZE_MAX, guard) && guard == StringView("keep-me"));
    HARDEN_CHECK(stats, !sv.TrySubstr(3, 4, guard) && guard == StringView("keep-me"));
    HARDEN_CHECK(stats, sv.Substr(1, SIZE_MAX).IsEmpty());
    HARDEN_CHECK(stats, sv.Substr(SIZE_MAX, 1).IsEmpty());
    HARDEN_CHECK(stats, sv.First(7).IsEmpty() && sv.First(SIZE_MAX).IsEmpty());
    HARDEN_CHECK(stats, sv.Last(7).IsEmpty() && sv.Last(SIZE_MAX).IsEmpty());
    HARDEN_CHECK(stats, sv.TrySubstr(6, 0, guard) && guard.IsEmpty());
    HARDEN_CHECK(stats, sv.First(0).IsEmpty() && sv.Last(0).IsEmpty());
    HARDEN_CHECK(stats, sv.First(6) == sv && sv.Last(6) == sv);
    HARDEN_CHECK(stats, sv.First(2) == StringView("a\0", 2) && sv.First(2).ContainsEmbeddedNul());
    HARDEN_CHECK(stats, sv.Last(2) == StringView("\0d", 2) && sv.Last(2).ContainsEmbeddedNul());
    HARDEN_CHECK(stats, sv.Substr(2, 2) == StringView("bc") && !sv.Substr(2, 2).ContainsEmbeddedNul());

    // 4. Embedded NUL discrimination in C-string ctor vs FromBytes, Equals, StartsWith, EndsWith.
    const StringView cstrStop("a\0b");
    HARDEN_CHECK(stats, cstrStop.Size() == 1 && cstrStop == StringView("a") && !cstrStop.ContainsEmbeddedNul());
    const StringView nulAB("a\0b", 3);
    const StringView nulAC("a\0c", 3);
    const StringView nulAD("d\0b", 3);
    HARDEN_CHECK(stats, nulAB != nulAC && nulAB != cstrStop && nulAB != nulAD);
    HARDEN_CHECK(stats, nulAB.StartsWith(StringView("a\0", 2)) && !nulAB.StartsWith(StringView("a\0c", 3)));
    HARDEN_CHECK(stats, nulAB.EndsWith(StringView("\0b", 2)) && !nulAB.EndsWith(StringView("\0c", 2)));

    // 5. Slicing mid-UTF-8 code point reports exact errors.
    const uint8_t cjkBytes[6] = {0xE4u, 0xB8u, 0xADu, 0xE6u, 0x96u, 0x87u}; // 中文
    const StringView cjk(reinterpret_cast<const char*>(cjkBytes), 6);
    HARDEN_CHECK(stats, cjk.CheckUtf8().IsValid() && cjk.CheckUtf8().codePointCount == 2);
    HARDEN_CHECK(stats, cjk.Substr(0, 2).CheckUtf8().error == Utf8Error::TruncatedSequence);
    HARDEN_CHECK(stats, cjk.Substr(1, 3).CheckUtf8().error == Utf8Error::InvalidLeadByte);
    HARDEN_CHECK(stats, cjk.Substr(0, 4).CheckUtf8().error == Utf8Error::TruncatedSequence);
    HARDEN_CHECK(stats, cjk.Substr(0, 4).CheckUtf8().errorOffset == 3);
    HARDEN_CHECK(stats, cjk.Substr(3, 3).CheckUtf8().IsValid() && cjk.Substr(3, 3).CheckUtf8().codePointCount == 1);
    fp.MixView(cjk.Substr(3, 3));
    fp.MixView(nulAB);

    // 6. R7 self-aliasing TrySubstr, embedded-NUL multi-segment StartsWith/EndsWith,
    //    and R7 Hash64(nullptr, nonZero) / RotateLeft64 shift-wrap invariants.
    {
        StringView selfSlice("abcdef");
        HARDEN_CHECK(stats, !selfSlice.TrySubstr(1, SIZE_MAX, selfSlice) && selfSlice == StringView("abcdef"));
        HARDEN_CHECK(stats, !selfSlice.TrySubstr(SIZE_MAX, 0, selfSlice) && selfSlice == StringView("abcdef"));
        HARDEN_CHECK(stats, selfSlice.TrySubstr(2, 3, selfSlice) && selfSlice == StringView("cde"));
        StringView selfNul("x\0yz\0w", 6);
        HARDEN_CHECK(stats, selfNul.StartsWith(StringView("x\0y", 3)) && !selfNul.StartsWith(StringView("x\0z", 3)));
        HARDEN_CHECK(stats, selfNul.EndsWith(StringView("z\0w", 3)) && !selfNul.EndsWith(StringView("z\0v", 3)));
        HARDEN_CHECK(stats, selfNul.TrySubstr(1, 4, selfNul) && selfNul == StringView("\0yz\0", 4));
        fp.MixView(selfSlice);
        fp.MixView(selfNul);

        // R7 Hash64(nullptr, nonZero, seed) must equal Hash64("", 0, seed) (effectiveSize == 0).
        const uint64_t hNull100 = Hash64(static_cast<const void*>(nullptr), 100, 0x51525354u);
        const uint64_t hEmpty = Hash64("", 0, 0x51525354u);
        HARDEN_CHECK(stats, hNull100 == hEmpty);
        const uint64_t rotBase = UINT64_C(0x0123456789ABCDEF);
        HARDEN_CHECK(stats, nova::RotateLeft64(rotBase, 0u) == rotBase);
        HARDEN_CHECK(stats, nova::RotateLeft64(rotBase, 64u) == rotBase);
        HARDEN_CHECK(stats, nova::RotateLeft64(rotBase, 65u) == nova::RotateLeft64(rotBase, 1u));
        HARDEN_CHECK(stats, nova::RotateLeft64(rotBase, 128u) == rotBase);
        fp.MixU64(hNull100);
        fp.MixU64(nova::RotateLeft64(rotBase, 65u));
    }

    return fp.state;
}

// ---------------------------------------------------------------------------
// Suite 4: Owning String NUL safety, overflow, OOM atomicity & allocator transfer
// ---------------------------------------------------------------------------
uint64_t RunSuiteStringOwning(RunnerStats& stats, AllocTotals& totals) noexcept {
    stats.currentSuite = "STRING_OWNING";
    Fingerprint fp;

    // 1. Default String (invalid allocator).
    {
        String invalid;
        HARDEN_CHECK(stats, invalid.IsEmpty() && invalid.Size() == 0 && invalid.Capacity() == 0);
        HARDEN_CHECK(stats, !invalid.GetAllocator().IsValid());
        HARDEN_CHECK(stats, invalid.Data() != nullptr && strcmp(invalid.Data(), "") == 0);
        HARDEN_CHECK(stats, invalid.TryCStr() != nullptr && strcmp(invalid.TryCStr(), "") == 0);
        HARDEN_CHECK(stats, invalid.View().IsEmpty() && invalid.View().Data() == nullptr);
        HARDEN_CHECK(stats, invalid.StorageGeneration() == 0);
        HARDEN_CHECK(stats, invalid.TryAssign(StringView()));
        HARDEN_CHECK(stats, invalid.TryAssign(StringView("")));
        HARDEN_CHECK(stats, invalid.TryAppend(StringView()));
        HARDEN_CHECK(stats, invalid.TryAppend(StringView("")));
        HARDEN_CHECK(stats, invalid.TryAssignCString(StringView("")));
        HARDEN_CHECK(stats, invalid.TryAppendCString(StringView("")));
        HARDEN_CHECK(stats, !invalid.TryAssign(StringView("x")));
        HARDEN_CHECK(stats, !invalid.TryAppend(StringView("x")));
        HARDEN_CHECK(stats, !invalid.TryAssignCString(StringView("x")));
        HARDEN_CHECK(stats, !invalid.TryAppendCString(StringView("x")));
        HARDEN_CHECK(stats, invalid.IsEmpty() && invalid.Capacity() == 0 && invalid.StorageGeneration() == 0);
        invalid.Clear();
        invalid.Release();
    }

    // 2. Embedded NUL matrix, C-string rejections, zero-alloc rejection, and recovery.
    FaultInjectAllocator alloc;
    {
        String s(alloc.Context());
        const char* nulPayloads[] = {"\0", "\0abc", "a\0b", "a\0\0\0b", "abc\0", "\0\0\0\0"};
        const size_t nulLens[] = {1, 4, 3, 5, 4, 4};

        // On empty string, TryAssignCString/TryAppendCString reject embedded NUL with 0 alloc attempts.
        for (size_t i = 0; i < sizeof(nulLens) / sizeof(nulLens[0]); ++i) {
            const uint64_t attemptsBefore = alloc.Attempts();
            const StringView badView(nulPayloads[i], nulLens[i]);
            HARDEN_CHECK(stats, !s.TryAssignCString(badView));
            HARDEN_CHECK(stats, !s.TryAppendCString(badView));
            HARDEN_CHECK(stats, alloc.Attempts() == attemptsBefore);
            HARDEN_CHECK(stats, s.IsEmpty() && s.Capacity() == 0 && s.TryCStr() != nullptr);
        }

        // Assign each embedded NUL payload via TryAssign and verify full invariants.
        for (size_t i = 0; i < sizeof(nulLens) / sizeof(nulLens[0]); ++i) {
            const StringView nulView(nulPayloads[i], nulLens[i]);
            HARDEN_CHECK(stats, s.TryAssign(nulView));
            HARDEN_CHECK(stats, s.Size() == nulLens[i] && s.View() == nulView);
            HARDEN_CHECK(stats, s.ContainsEmbeddedNul());
            HARDEN_CHECK(stats, s.TryCStr() == nullptr);
            HARDEN_CHECK(stats, s.Data()[s.Size()] == '\0');
            HARDEN_CHECK(stats, s.CheckUtf8().IsValid() && s.CheckUtf8().codePointCount == nulLens[i]);

            // TryAssignCString / TryAppendCString with embedded NUL must preserve exact state and do 0 allocs.
            const char* ptrBefore = s.Data();
            const size_t capBefore = s.Capacity();
            const uint64_t genBefore = s.StorageGeneration();
            const uint64_t attemptsBefore = alloc.Attempts();
            HARDEN_CHECK(stats, !s.TryAssignCString(nulView));
            HARDEN_CHECK(stats, !s.TryAppendCString(nulView));
            HARDEN_CHECK(stats, alloc.Attempts() == attemptsBefore);
            HARDEN_CHECK(stats, s.Data() == ptrBefore && s.Capacity() == capBefore &&
                                    s.StorageGeneration() == genBefore && s.View() == nulView);
            fp.MixView(s.View());
        }

        // TryAppendCString("tail") onto a String already containing embedded NUL appends bytes
        // while TryCStr() still accurately returns nullptr because of the earlier NUL.
        HARDEN_CHECK(stats, s.TryAssign(StringView("a\0b", 3)));
        HARDEN_CHECK(stats, s.TryAppendCString(StringView("cd")));
        HARDEN_CHECK(stats, s.View() == StringView("a\0bcd", 5));
        HARDEN_CHECK(stats, s.ContainsEmbeddedNul() && s.TryCStr() == nullptr);
        fp.MixView(s.View());

        // Recovery via Clear(), TryAssign(""), TryAssignCString("clean"), Release().
        const size_t capBeforeClear = s.Capacity();
        const uint64_t genBeforeClear = s.StorageGeneration();
        s.Clear();
        HARDEN_CHECK(stats, s.IsEmpty() && s.Capacity() == capBeforeClear && s.StorageGeneration() == genBeforeClear);
        HARDEN_CHECK(stats, !s.ContainsEmbeddedNul() && s.TryCStr() != nullptr && strcmp(s.TryCStr(), "") == 0);

        HARDEN_CHECK(stats, s.TryAssign(StringView("x\0y", 3)));
        HARDEN_CHECK(stats, s.TryAssign(StringView()));
        HARDEN_CHECK(stats, s.IsEmpty() && !s.ContainsEmbeddedNul() && s.TryCStr() != nullptr);

        HARDEN_CHECK(stats, s.TryAssign(StringView("x\0y", 3)));
        HARDEN_CHECK(stats, s.TryAssignCString(StringView("clean")));
        HARDEN_CHECK(stats, !s.ContainsEmbeddedNul() && s.TryCStr() != nullptr && strcmp(s.TryCStr(), "clean") == 0);

        // 3. Size overflow guards (zero allocations, zero state change).
        const char dummy = 'Z';
        const char* ptrBeforeOv = s.Data();
        const uint64_t attemptsBeforeOv = alloc.Attempts();
        HARDEN_CHECK(stats, !s.TryAppend(StringView(&dummy, SIZE_MAX)));
        HARDEN_CHECK(stats, !s.TryAppend(StringView(&dummy, SIZE_MAX - s.Size() + 1)));
        HARDEN_CHECK(stats, !s.TryAssign(StringView(&dummy, SIZE_MAX)));
        HARDEN_CHECK(stats, alloc.Attempts() == attemptsBeforeOv);
        HARDEN_CHECK(stats, s.View() == StringView("clean") && s.Data() == ptrBeforeOv);

        // Also test TryAssign(SIZE_MAX) on an empty String (capacity == 0).
        String emptyOv(alloc.Context());
        const uint64_t attemptsEmptyOv = alloc.Attempts();
        HARDEN_CHECK(stats, !emptyOv.TryAssign(StringView(&dummy, SIZE_MAX)));
        HARDEN_CHECK(stats, alloc.Attempts() == attemptsEmptyOv && emptyOv.IsEmpty() && emptyOv.Capacity() == 0);

        // 4. OOM rollback at initial assign, growth assign, growth append, TryCopyFrom.
        String oomStr(alloc.Context());
        alloc.FailNext();
        HARDEN_CHECK(stats, !oomStr.TryAssign(StringView("initial")));
        HARDEN_CHECK(stats, oomStr.IsEmpty() && oomStr.Capacity() == 0 && oomStr.StorageGeneration() == 0);
        alloc.AllowAll();
        HARDEN_CHECK(stats, oomStr.TryAssign(StringView("base")));
        const uint64_t genBase = oomStr.StorageGeneration();
        const char* dataBase = oomStr.Data();
        HARDEN_CHECK(stats, genBase == 1);

        alloc.FailNext();
        HARDEN_CHECK(stats, !oomStr.TryAssign(StringView("much-longer-string-requiring-reallocation-0123456789")));
        HARDEN_CHECK(stats, oomStr.View() == StringView("base") && oomStr.Data() == dataBase &&
                                oomStr.StorageGeneration() == genBase);

        alloc.FailNext();
        HARDEN_CHECK(stats, !oomStr.TryAppend(StringView("-suffix-exceeding-current-capacity-0123456789")));
        HARDEN_CHECK(stats, oomStr.View() == StringView("base") && oomStr.Data() == dataBase &&
                                oomStr.StorageGeneration() == genBase);

        String bigSrc(alloc.Context());
        HARDEN_CHECK(stats, bigSrc.TryAssign(StringView("source-larger-than-base-capacity-0123456789")));
        alloc.FailNext();
        HARDEN_CHECK(stats, !oomStr.TryCopyFrom(bigSrc));
        HARDEN_CHECK(stats, oomStr.View() == StringView("base") && oomStr.Data() == dataBase &&
                                oomStr.StorageGeneration() == genBase);

        // In-capacity overwrite succeeds even under FailAll() with 0 allocation attempts.
        alloc.FailAll();
        const uint64_t attemptsInCap = alloc.Attempts();
        HARDEN_CHECK(stats, oomStr.TryAssign(StringView("ok")));
        HARDEN_CHECK(stats, oomStr.TryAppend(StringView("!")));
        HARDEN_CHECK(stats, alloc.Attempts() == attemptsInCap && oomStr.View() == StringView("ok!") &&
                                oomStr.StorageGeneration() == genBase);
        alloc.AllowAll();

        // Growth increments StorageGeneration monotonically.
        HARDEN_CHECK(stats, oomStr.TryCopyFrom(bigSrc));
        HARDEN_CHECK(stats, oomStr.StorageGeneration() == genBase + 1 && oomStr.View() == bigSrc.View());
        fp.MixU64(oomStr.StorageGeneration());
        fp.MixView(oomStr.View());

        // Self-move assignment via reference alias must be a safe no-op.
        const uint64_t genSelf = oomStr.StorageGeneration();
        const char* ptrSelf = oomStr.Data();
        SelfMoveAssignHelper(oomStr, oomStr);
        HARDEN_CHECK(stats, oomStr.View() == bigSrc.View() && oomStr.Data() == ptrSelf &&
                                oomStr.StorageGeneration() == genSelf);

        // R7 String self-copy, embedded-NUL self-alias append/assign, and self-append OOM rollback.
        {
            HARDEN_CHECK(stats, oomStr.TryCopyFrom(oomStr));
            HARDEN_CHECK(stats, oomStr.View() == bigSrc.View() && oomStr.Data() == ptrSelf &&
                                    oomStr.StorageGeneration() == genSelf);

            String nulAlias(alloc.Context());
            HARDEN_CHECK(stats, nulAlias.TryAssign(StringView("a\0bc", 4)));
            HARDEN_CHECK(stats, nulAlias.TryCopyFrom(nulAlias));
            HARDEN_CHECK(stats, nulAlias.View() == StringView("a\0bc", 4) && nulAlias.ContainsEmbeddedNul());
            HARDEN_CHECK(stats, nulAlias.TryAppend(nulAlias.View()));
            HARDEN_CHECK(stats, nulAlias.Size() == 8 && nulAlias.View() == StringView("a\0bca\0bc", 8));
            HARDEN_CHECK(stats, nulAlias.ContainsEmbeddedNul() && nulAlias.TryCStr() == nullptr);
            HARDEN_CHECK(stats, nulAlias.TryAssign(nulAlias.View().Substr(1, 4)));
            HARDEN_CHECK(stats, nulAlias.Size() == 4 && nulAlias.View() == StringView("\0bca", 4));
            const uint64_t cstrAtt = alloc.Attempts();
            HARDEN_CHECK(stats, !nulAlias.TryAssignCString(nulAlias.View()) && alloc.Attempts() == cstrAtt);
            HARDEN_CHECK(stats, !nulAlias.TryAppendCString(nulAlias.View()) && alloc.Attempts() == cstrAtt);
            HARDEN_CHECK(stats, nulAlias.View() == StringView("\0bca", 4));
            fp.MixView(nulAlias.View());

            String oomSelf(alloc.Context());
            HARDEN_CHECK(stats, oomSelf.TryAssign(StringView("exact4")));
            const char* selfPtrBefore = oomSelf.Data();
            const size_t selfCapBefore = oomSelf.Capacity();
            const uint64_t selfGenBefore = oomSelf.StorageGeneration();
            alloc.FailNext();
            HARDEN_CHECK(stats, !oomSelf.TryAppend(oomSelf.View()));
            alloc.AllowAll();
            HARDEN_CHECK(stats, oomSelf.View() == StringView("exact4") && oomSelf.Data() == selfPtrBefore &&
                                    oomSelf.Capacity() == selfCapBefore &&
                                    oomSelf.StorageGeneration() == selfGenBefore);
            HARDEN_CHECK(stats, oomSelf.TryAppend(oomSelf.View()) && oomSelf.View() == StringView("exact4exact4"));
            fp.MixView(oomSelf.View());
        }

        // Raw malformed UTF-8 stored in String accurately reports error & offset.
        const uint8_t badUtf8[] = {'O', 'K', 0xEDu, 0xA0u, 0x80u};
        HARDEN_CHECK(stats, oomStr.TryAssign(StringView(reinterpret_cast<const char*>(badUtf8), sizeof(badUtf8))));
        const Utf8Validation badCheck = oomStr.CheckUtf8();
        HARDEN_CHECK(stats, !badCheck.IsValid() && badCheck.error == Utf8Error::SurrogateCodePoint &&
                                badCheck.errorOffset == 2 && badCheck.codePointCount == 2);
        fp.MixU64(static_cast<uint64_t>(badCheck.error));
        fp.MixU64(static_cast<uint64_t>(badCheck.errorOffset));

        // Release resets capacity & generation and allows clean reuse.
        oomStr.Release();
        HARDEN_CHECK(stats, oomStr.IsEmpty() && oomStr.Capacity() == 0 && oomStr.StorageGeneration() == 0);
        HARDEN_CHECK(stats, oomStr.TryAssign(StringView("reborn")) && oomStr.StorageGeneration() == 1);
        fp.MixView(oomStr.View());

        // 4b. String::Reserve() exact sizing, zero-alloc append, OOM rollback, overflow guard, and FlatHashMap<String>.
        {
            String reserved(alloc.Context());
            HARDEN_CHECK(stats, reserved.Reserve(0) && reserved.Capacity() == 0);
            HARDEN_CHECK(stats, reserved.Reserve(48) && reserved.Capacity() == 48 && reserved.StorageGeneration() == 1);
            const uint64_t resAttempts = alloc.Attempts();
            const char* resPtr = reserved.Data();
            HARDEN_CHECK(stats, reserved.Reserve(24) && reserved.Reserve(48));
            HARDEN_CHECK(stats, alloc.Attempts() == resAttempts && reserved.Data() == resPtr);
            HARDEN_CHECK(stats, reserved.TryAssign(StringView("prefix")) && reserved.TryAppend(StringView("_suffix")));
            HARDEN_CHECK(stats, alloc.Attempts() == resAttempts && reserved.View() == StringView("prefix_suffix"));
            HARDEN_CHECK(stats, !reserved.Reserve(SIZE_MAX) && alloc.Attempts() == resAttempts);
            alloc.FailNext();
            HARDEN_CHECK(stats, !reserved.Reserve(128) && reserved.Capacity() == 48 && reserved.Data() == resPtr &&
                                    reserved.View() == StringView("prefix_suffix"));
            alloc.AllowAll();
            HARDEN_CHECK(stats, reserved.Reserve(128) && reserved.Capacity() == 128 &&
                                    reserved.View() == StringView("prefix_suffix"));
            fp.MixU64(HashKey(reserved));

            using StrU64Map = FlatHashMap<String, uint64_t>;
            StrU64Map strMap(alloc.Context());
            const char* mapKeys[] = {"alpha", "beta", "gamma", "delta", "\xE4\xB8\xAD\xE6\x96\x87", "k0", "k1", "k2"};
            for (size_t i = 0; i < 8; ++i) {
                String mk(alloc.Context());
                HARDEN_CHECK(stats, mk.TryAssign(StringView(mapKeys[i])));
                HARDEN_CHECK(stats, strMap.TryInsert(std::move(mk), static_cast<uint64_t>(i + 100u)) ==
                                        StrU64Map::MapStatus::Ok);
            }
            for (size_t i = 0; i < 8; ++i) {
                String lookup(alloc.Context());
                HARDEN_CHECK(stats, lookup.TryAssign(StringView(mapKeys[i])));
                const uint64_t* v = strMap.Find(lookup);
                HARDEN_CHECK(stats, v != nullptr && *v == static_cast<uint64_t>(i + 100u));
                if (v != nullptr) {
                    fp.MixU64(*v);
                }
            }
        }
    }
    HARDEN_CHECK(stats, alloc.ActiveCount() == 0 && alloc.ActiveBytes() == 0 && alloc.InvalidDeallocs() == 0 &&
                            alloc.CrossDeallocs() == 0);
    totals.Absorb(alloc);

    // 5. Cross-allocator move construction & move assignment (zero cross-context deallocs!).
    HeapAllocator heapA;
    HeapAllocator heapB;
    {
        String strA(heapA.Context());
        String strB(heapB.Context());
        HARDEN_CHECK(stats, strA.TryAssign(StringView("owned-by-heap-A-12345")));
        HARDEN_CHECK(stats, strB.TryAssign(StringView("owned-by-heap-B-67890")));
        HARDEN_CHECK(stats, heapA.ActiveCount() == 1 && heapB.ActiveCount() == 1);

        // Move-assign strB into strA: old strA storage must free to heapA, strA now tracks heapB.
        strA = std::move(strB);
        HARDEN_CHECK(stats, heapA.ActiveCount() == 0 && heapA.ActiveBytes() == 0);
        HARDEN_CHECK(stats, heapB.ActiveCount() == 1);
        HARDEN_CHECK(stats, strA.View() == StringView("owned-by-heap-B-67890"));
        HARDEN_CHECK(stats, strA.GetAllocator().instanceId == heapB.InstanceId());
        HARDEN_CHECK(stats, strB.IsEmpty() && strB.Capacity() == 0 && strB.StorageGeneration() == 0);

        // Moved-from strB still retains heapB allocator context and can be reused cleanly!
        HARDEN_CHECK(stats, strB.TryAssign(StringView("reused-after-move")));
        HARDEN_CHECK(stats, heapB.ActiveCount() == 2);

        // Move construct from strA into strC.
        String strC(std::move(strA));
        HARDEN_CHECK(stats, strA.IsEmpty() && strC.View() == StringView("owned-by-heap-B-67890"));
        fp.MixView(strC.View());
        fp.MixView(strB.View());
    }
    HARDEN_CHECK(stats, heapA.ActiveCount() == 0 && heapA.ActiveBytes() == 0 &&
                            heapA.InvalidDeallocationCount() == 0 && heapA.CrossContextDeallocationCount() == 0);
    HARDEN_CHECK(stats, heapB.ActiveCount() == 0 && heapB.ActiveBytes() == 0 &&
                            heapB.InvalidDeallocationCount() == 0 && heapB.CrossContextDeallocationCount() == 0);
    totals.AbsorbHeap(heapA);
    totals.AbsorbHeap(heapB);

    return fp.state;
}

// ---------------------------------------------------------------------------
// Suite 5: StringName & StringInternTable collisions, OOM, ABA & NUL keys
// ---------------------------------------------------------------------------
uint64_t RunSuiteStringIntern(RunnerStats& stats, AllocTotals& totals) noexcept {
    stats.currentSuite = "STRING_INTERN";
    Fingerprint fp;

    // 1. Default invalid StringName and default invalid-allocator StringInternTable.
    {
        const StringName defA;
        const StringName defB;
        HARDEN_CHECK(stats, !defA.IsValid() && defA.Index() == 0 && defA.Table() == nullptr &&
                                defA.TableInstanceId() == 0 && defA.View().IsEmpty() && defA.Hash() == 0);
        HARDEN_CHECK(stats, defA == defB && !(defA != defB));

        StringInternTable invalidTable;
        HARDEN_CHECK(stats, invalidTable.Count() == 0 && invalidTable.BucketCount() == 0 &&
                                invalidTable.InstanceId() == 0);
        StringName out;
        HARDEN_CHECK(stats, !invalidTable.TryIntern(StringView("x"), out) && !out.IsValid());
        HARDEN_CHECK(stats, !invalidTable.Find(StringView("x")).IsValid());
        HARDEN_CHECK(stats, invalidTable.EntryView(0).IsEmpty() && invalidTable.EntryView(1).IsEmpty() &&
                                invalidTable.EntryView(UINT32_MAX).IsEmpty());
        HARDEN_CHECK(stats, invalidTable.EntryHash(0) == 0 && invalidTable.EntryHash(1) == 0 &&
                                invalidTable.EntryHash(UINT32_MAX) == 0);
        invalidTable.Clear();
        invalidTable.Release();
    }

    // 2. Empty string + embedded-NUL key matrix under BOTH default FNV-1a64 and ConstantCollisionHash.
    FaultInjectAllocator nulAlloc;
    for (int hashMode = 0; hashMode < 2; ++hashMode) {
        uint64_t hashCalls = 0;
        StringInternTable table(nulAlloc.Context(), hashMode == 1 ? &ConstantCollisionHash : nullptr,
                                hashMode == 1 ? &hashCalls : nullptr,
                                StringInternTable::kDefaultSeed + static_cast<uint64_t>(hashMode));

        // Null-pointer empty view and literal "" must map to the exact same valid StringName.
        StringName emptyFromNull;
        StringName emptyFromLit;
        HARDEN_CHECK(stats, table.TryIntern(StringView(), emptyFromNull));
        HARDEN_CHECK(stats, emptyFromNull.IsValid() && emptyFromNull.Index() == 1 && emptyFromNull.View().IsEmpty());
        HARDEN_CHECK(stats, emptyFromNull != StringName());
        const uint64_t attemptsBeforeDupEmpty = nulAlloc.Attempts();
        HARDEN_CHECK(stats, table.TryIntern(StringView(""), emptyFromLit));
        HARDEN_CHECK(stats, emptyFromLit == emptyFromNull && table.Count() == 1 &&
                                nulAlloc.Attempts() == attemptsBeforeDupEmpty);
        HARDEN_CHECK(stats, table.Find(StringView()) == emptyFromNull);
        HARDEN_CHECK(stats, table.Find(StringView("")) == emptyFromNull);

        // 7 distinct non-empty NUL / ASCII keys must all stay distinct.
        const char* keys[] = {"\0", "\0\0", "a", "a\0", "\0a", "a\0b", "a\0c"};
        const size_t keyLens[] = {1, 2, 1, 2, 2, 3, 3};
        StringName handles[7];
        for (size_t i = 0; i < 7; ++i) {
            const StringView kv(keys[i], keyLens[i]);
            HARDEN_CHECK(stats, table.TryIntern(kv, handles[i]));
            HARDEN_CHECK(stats, handles[i].IsValid() && handles[i].View() == kv);
            HARDEN_CHECK(stats, handles[i] != emptyFromNull);
            for (size_t prev = 0; prev < i; ++prev) {
                HARDEN_CHECK(stats, handles[i] != handles[prev]);
            }
            fp.MixU64(handles[i].Index());
            fp.MixU64(handles[i].Hash());
            fp.MixView(handles[i].View());
        }
        HARDEN_CHECK(stats, table.Count() == 8);

        // Under FailAll(), re-interning & Find for all 8 keys succeed with 0 allocation attempts.
        nulAlloc.FailAll();
        const uint64_t attemptsFailAll = nulAlloc.Attempts();
        for (size_t i = 0; i < 7; ++i) {
            const StringView kv(keys[i], keyLens[i]);
            StringName dup;
            HARDEN_CHECK(stats, table.TryIntern(kv, dup) && dup == handles[i]);
            HARDEN_CHECK(stats, table.Find(kv) == handles[i]);
        }
        HARDEN_CHECK(stats, !table.Find(StringView("a\0d", 3)).IsValid());
        HARDEN_CHECK(stats, nulAlloc.Attempts() == attemptsFailAll);
        nulAlloc.AllowAll();

        if (hashMode == 1) {
            HARDEN_CHECK(stats, hashCalls > 0);
            // Overflow guard on CheckAddSize(SIZE_MAX, 1) with non-dereferencing hash.
            const char dummy = 'Q';
            StringName ovOut;
            HARDEN_CHECK(stats, !table.TryIntern(StringView(&dummy, SIZE_MAX), ovOut) && !ovOut.IsValid());
            HARDEN_CHECK(stats, table.Count() == 8);
        }
    }
    HARDEN_CHECK(stats, nulAlloc.ActiveCount() == 0 && nulAlloc.ActiveBytes() == 0 &&
                            nulAlloc.InvalidDeallocs() == 0 && nulAlloc.CrossDeallocs() == 0);
    totals.Absorb(nulAlloc);

    // 3. Collision & rehash torture: both constant-collision AND low-bit splitting hash across 0..160 entries.
    FaultInjectAllocator rehashAlloc;
    for (int mode = 0; mode < 2; ++mode) {
        StringInternTable table(rehashAlloc.Context(),
                                mode == 0 ? &ConstantCollisionHash : &LowBitSplitHash, nullptr, 0x13579BDFu);
        constexpr size_t kEntryCount = 160;
        StringName names[kEntryCount];
        uint64_t savedHashes[kEntryCount] = {};
        char storage[kEntryCount][16] = {};

        for (size_t i = 0; i < kEntryCount; ++i) {
            // Embed a NUL on every 7th key to combine collision+rehash+embedded-NUL.
            const bool withNul = (i % 7u) == 0u;
            const size_t len = withNul ? 9u : 8u;
            storage[i][0] = 'k';
            storage[i][1] = static_cast<char>('0' + ((i / 100u) % 10u));
            storage[i][2] = static_cast<char>('0' + ((i / 10u) % 10u));
            storage[i][3] = static_cast<char>('0' + (i % 10u));
            storage[i][4] = withNul ? '\0' : '_';
            storage[i][5] = 'v';
            storage[i][6] = static_cast<char>('a' + (i % 26u));
            storage[i][7] = static_cast<char>('A' + ((i * 3u) % 26u));
            storage[i][8] = withNul ? '!' : '\0';

            const StringView kv(storage[i], len);
            HARDEN_CHECK(stats, table.TryIntern(kv, names[i]));
            HARDEN_CHECK(stats, names[i].IsValid() && names[i].Index() == static_cast<uint32_t>(i + 1));
            HARDEN_CHECK(stats, names[i].View() == kv);
            savedHashes[i] = names[i].Hash();

            // Verify bucket count grows as power of two at exact load-factor thresholds.
            HARDEN_CHECK(stats, nova::IsPowerOfTwo(table.BucketCount()));
            HARDEN_CHECK(stats, table.Count() == i + 1);
        }

        // Verify ALL 160 entries survive all bucket & entry doublings intact.
        for (size_t i = 0; i < kEntryCount; ++i) {
            const size_t len = ((i % 7u) == 0u) ? 9u : 8u;
            const StringView kv(storage[i], len);
            const StringName found = table.Find(kv);
            HARDEN_CHECK(stats, found == names[i]);
            HARDEN_CHECK(stats, found.Index() == static_cast<uint32_t>(i + 1));
            HARDEN_CHECK(stats, found.Hash() == savedHashes[i]);
            HARDEN_CHECK(stats, found.View() == kv);
            fp.MixU64(found.Index());
            fp.MixU64(found.Hash());
        }
        HARDEN_CHECK(stats, table.EntryView(static_cast<uint32_t>(kEntryCount + 1)).IsEmpty());
        HARDEN_CHECK(stats, table.EntryHash(static_cast<uint32_t>(kEntryCount + 1)) == 0);
        fp.MixU64(static_cast<uint64_t>(table.BucketCount()));
    }
    HARDEN_CHECK(stats, rehashAlloc.ActiveCount() == 0 && rehashAlloc.ActiveBytes() == 0);
    totals.Absorb(rehashAlloc);

    // 4. Precision 3-point OOM injection inside TryIntern (GrowBuckets, GrowEntries, BytesAlloc).
    FaultInjectAllocator oomAlloc;
    {
        // (a) Brand-new empty table: fail #1 (GrowBuckets), fail #2 (GrowEntries), fail #3 (bytes).
        for (uint64_t failStep = 0; failStep < 3; ++failStep) {
            StringInternTable t(oomAlloc.Context());
            oomAlloc.FailAfterN(failStep);
            StringName failed;
            HARDEN_CHECK(stats, !t.TryIntern(StringView("first"), failed) && !failed.IsValid() && t.Count() == 0);
            oomAlloc.AllowAll();
            StringName ok;
            HARDEN_CHECK(stats, t.TryIntern(StringView("first"), ok) && ok.IsValid() && ok.View() == StringView("first"));
            HARDEN_CHECK(stats, t.Count() == 1 && t.Find(StringView("first")) == ok);
            fp.MixU64(ok.Index());
        }

        // (b) Existing table at bucket-rehash boundary (Count==6 -> 7th triggers GrowBuckets 8->16)
        //     and entry-growth boundary (Count==8 -> 9th triggers GrowEntries 8->16).
        StringInternTable t(oomAlloc.Context());
        char keyBuf[12][8] = {};
        StringName saved[12];
        for (size_t i = 0; i < 6; ++i) {
            keyBuf[i][0] = 'e';
            keyBuf[i][1] = static_cast<char>('0' + i);
            HARDEN_CHECK(stats, t.TryIntern(StringView(keyBuf[i], 2), saved[i]));
        }
        HARDEN_CHECK(stats, t.Count() == 6 && t.BucketCount() == 8);

        // Fail GrowBuckets on 7th entry: bucketCount stays 8, all 6 entries intact.
        oomAlloc.FailNext();
        StringName failBucket;
        HARDEN_CHECK(stats, !t.TryIntern(StringView("e6"), failBucket) && !failBucket.IsValid());
        HARDEN_CHECK(stats, t.Count() == 6 && t.BucketCount() == 8);
        for (size_t i = 0; i < 6; ++i) {
            HARDEN_CHECK(stats, t.Find(StringView(keyBuf[i], 2)) == saved[i]);
        }

        // Allow GrowBuckets (1st alloc), fail bytes alloc (2nd alloc) on 7th entry!
        oomAlloc.FailAfterN(1);
        HARDEN_CHECK(stats, !t.TryIntern(StringView("e6"), failBucket) && !failBucket.IsValid());
        HARDEN_CHECK(stats, t.Count() == 6 && t.BucketCount() == 16);
        for (size_t i = 0; i < 6; ++i) {
            HARDEN_CHECK(stats, t.Find(StringView(keyBuf[i], 2)) == saved[i]);
        }
        oomAlloc.AllowAll();
        HARDEN_CHECK(stats, t.TryIntern(StringView("e6"), saved[6]) && t.TryIntern(StringView("e7"), saved[7]));
        HARDEN_CHECK(stats, t.Count() == 8 && t.BucketCount() == 16);

        // Now at Count == 8 == m_entryCapacity: 9th entry triggers GrowEntries 8->16.
        // Fail GrowEntries (1st alloc).
        oomAlloc.FailNext();
        StringName failEntries;
        HARDEN_CHECK(stats, !t.TryIntern(StringView("e8"), failEntries) && !failEntries.IsValid() && t.Count() == 8);
        for (size_t i = 0; i < 6; ++i) {
            HARDEN_CHECK(stats, t.Find(StringView(keyBuf[i], 2)) == saved[i]);
        }
        HARDEN_CHECK(stats, t.Find(StringView("e6")) == saved[6] && t.Find(StringView("e7")) == saved[7]);

        // Allow GrowEntries (1st alloc), fail bytes alloc (2nd alloc).
        oomAlloc.FailAfterN(1);
        HARDEN_CHECK(stats, !t.TryIntern(StringView("e8"), failEntries) && !failEntries.IsValid() && t.Count() == 8);
        oomAlloc.AllowAll();
        HARDEN_CHECK(stats, t.TryIntern(StringView("e8"), saved[8]) && t.Count() == 9);
        HARDEN_CHECK(stats, t.Find(StringView("e8")) == saved[8]);

        // (c) Clear() & Release() lifecycle + reuse + idempotency + R7 post-Clear/Release invalidation
        //     and post-Release GrowEntries OOM rollback preserving pre-initialized outName.
        const size_t bucketsBeforeClear = t.BucketCount();
        const uint32_t genBeforeClear = t.Generation();
        const StringName preClearHandle = saved[8];
        t.Clear();
        HARDEN_CHECK(stats, t.Count() == 0 && t.BucketCount() == bucketsBeforeClear);
        HARDEN_CHECK(stats, t.Generation() == genBeforeClear + 1u);
        HARDEN_CHECK(stats, preClearHandle.View().IsEmpty() && preClearHandle.Hash() == 0);
        HARDEN_CHECK(stats, !t.Find(StringView("e6")).IsValid() && t.EntryView(1).IsEmpty() && t.EntryHash(1) == 0);
        t.Clear(); // idempotent
        StringName afterClear;
        HARDEN_CHECK(stats, t.TryIntern(StringView("post-clear"), afterClear) && afterClear.Index() == 1 &&
                                afterClear.View() == StringView("post-clear"));
        HARDEN_CHECK(stats, afterClear != preClearHandle &&
                                afterClear.TableGeneration() != preClearHandle.TableGeneration());
        StringName emptyBeforeRelease;
        HARDEN_CHECK(stats, t.TryIntern(StringView(), emptyBeforeRelease));
        HARDEN_CHECK(stats, emptyBeforeRelease.Hash() == (Fnv1a64(nullptr, 0) ^ StringInternTable::kDefaultSeed));
        t.Release();
        HARDEN_CHECK(stats, t.Count() == 0 && t.BucketCount() == 0 && oomAlloc.ActiveCount() == 0 &&
                                oomAlloc.ActiveBytes() == 0);
        HARDEN_CHECK(stats, afterClear.View().IsEmpty() && afterClear.Hash() == 0);
        HARDEN_CHECK(stats, emptyBeforeRelease.View().IsEmpty() && emptyBeforeRelease.Hash() == 0);
        t.Release(); // idempotent

        // Fail GrowEntries (2nd alloc after GrowBuckets succeeds) on empty post-Release table:
        // outName must remain untouched and Count()==0; retry succeeds cleanly with distinct handle.
        oomAlloc.FailAfterN(1);
        StringName afterRelease = emptyBeforeRelease;
        HARDEN_CHECK(stats, !t.TryIntern(StringView("post-release"), afterRelease) &&
                                afterRelease == emptyBeforeRelease && t.Count() == 0);
        oomAlloc.AllowAll();
        HARDEN_CHECK(stats, !t.Find(StringView("post-release")).IsValid());
        HARDEN_CHECK(stats, t.TryIntern(StringView("post-release"), afterRelease) && afterRelease.Index() == 1 &&
                                afterRelease.View() == StringView("post-release") &&
                                afterRelease != emptyBeforeRelease && t.BucketCount() == 8);
        fp.MixView(afterRelease.View());
    }
    HARDEN_CHECK(stats, oomAlloc.ActiveCount() == 0 && oomAlloc.ActiveBytes() == 0 &&
                            oomAlloc.InvalidDeallocs() == 0 && oomAlloc.CrossDeallocs() == 0);
    totals.Absorb(oomAlloc);

    // 5. Same-address placement-new ABA defense + custom seed isolation.
    HeapAllocator abaHeap;
    {
        alignas(StringInternTable) uint8_t rawStorage[sizeof(StringInternTable)];
        StringName nameFromFirst;
        const StringInternTable* addrFirst = nullptr;
        {
            StringInternTable* firstTable =
                ::new (static_cast<void*>(rawStorage)) StringInternTable(abaHeap.Context(), nullptr, nullptr, 111);
            addrFirst = firstTable;
            HARDEN_CHECK(stats, firstTable->TryIntern(StringView("aba_token"), nameFromFirst));
            HARDEN_CHECK(stats, nameFromFirst.IsValid() && nameFromFirst.Index() == 1 &&
                                    nameFromFirst.Table() == addrFirst);
            firstTable->~StringInternTable();
        }
        HARDEN_CHECK(stats, abaHeap.ActiveCount() == 0 && abaHeap.ActiveBytes() == 0);
        // Dangling table safety while storage is dead: View() and Hash() MUST NOT dereference dead table.
        HARDEN_CHECK(stats, nameFromFirst.View().IsEmpty() && nameFromFirst.Hash() == 0);

        StringName nameFromSecond;
        {
            StringInternTable* secondTable =
                ::new (static_cast<void*>(rawStorage)) StringInternTable(abaHeap.Context(), nullptr, nullptr, 222);
            HARDEN_CHECK(stats, secondTable == addrFirst); // exact same memory address reused!
            HARDEN_CHECK(stats, secondTable->TryIntern(StringView("aba_token"), nameFromSecond));
            HARDEN_CHECK(stats, nameFromSecond.IsValid() && nameFromSecond.Index() == 1 &&
                                    nameFromSecond.Table() == addrFirst);
            // Same Table() pointer AND same Index() == 1, yet MUST NOT compare equal!
            HARDEN_CHECK(stats, nameFromFirst.Table() == nameFromSecond.Table());
            HARDEN_CHECK(stats, nameFromFirst.Index() == nameFromSecond.Index());
            HARDEN_CHECK(stats, nameFromFirst.TableInstanceId() != nameFromSecond.TableInstanceId());
            HARDEN_CHECK(stats, nameFromFirst != nameFromSecond);
            HARDEN_CHECK(stats, nameFromFirst.View().IsEmpty() && nameFromFirst.Hash() == 0);
            HARDEN_CHECK(stats, nameFromSecond.View() == StringView("aba_token"));
            // FlatHashMap<StringName, uint64_t> hash key support.
            using NameU64Map = FlatHashMap<StringName, uint64_t>;
            NameU64Map nameMap(abaHeap.Context());
            HARDEN_CHECK(stats, nameMap.TryInsert(nameFromSecond, UINT64_C(777)) == NameU64Map::MapStatus::Ok);
            const uint64_t* foundVal = nameMap.Find(nameFromSecond);
            HARDEN_CHECK(stats, foundVal != nullptr && *foundVal == UINT64_C(777));
            HARDEN_CHECK(stats, nameMap.Find(nameFromFirst) == nullptr);
            // Different seeds produce different hashes for identical text.
            HARDEN_CHECK(stats, secondTable->EntryHash(1) == (Fnv1a64(StringView("aba_token")) ^ UINT64_C(222)));
            fp.MixU64(secondTable->EntryHash(1));
            secondTable->~StringInternTable();
        }
        HARDEN_CHECK(stats, nameFromSecond.View().IsEmpty() && nameFromSecond.Hash() == 0);

        // Heap-allocated StringInternTable destroyed & freed: ASan proves zero UAF on View()/Hash().
        StringName heapDangling;
        void* heapTableMem = malloc(sizeof(StringInternTable));
        HARDEN_CHECK(stats, heapTableMem != nullptr);
        if (heapTableMem != nullptr) {
            StringInternTable* heapTable = ::new (heapTableMem) StringInternTable(abaHeap.Context());
            HARDEN_CHECK(stats, heapTable->TryIntern(StringView("heap_uaf_guard"), heapDangling));
            HARDEN_CHECK(stats, heapDangling.View() == StringView("heap_uaf_guard") && heapDangling.Hash() != 0);
            heapTable->~StringInternTable();
            free(heapTableMem);
        }
        HARDEN_CHECK(stats, heapDangling.View().IsEmpty() && heapDangling.Hash() == 0 && HashKey(heapDangling) == 0);
    }
    HARDEN_CHECK(stats, abaHeap.ActiveCount() == 0 && abaHeap.ActiveBytes() == 0 &&
                            abaHeap.InvalidDeallocationCount() == 0 && abaHeap.CrossContextDeallocationCount() == 0);
    totals.AbsorbHeap(abaHeap);

    return fp.state;
}

// ---------------------------------------------------------------------------
// Suite 6: Deterministic shadow-model property fuzzing across String,
//          StringView, Utf8, and StringInternTable
// ---------------------------------------------------------------------------
struct ShadowBytes {
    char data[2048] = {};
    size_t size = 0;

    bool ContainsNul() const noexcept {
        for (size_t i = 0; i < size; ++i) {
            if (data[i] == '\0') {
                return true;
            }
        }
        return false;
    }

    StringView View() const noexcept { return StringView(data, size); }
};

struct ShadowInternSlot {
    char data[64] = {};
    size_t size = 0;
    StringName handle{};
};

void GeneratePayload(Pcg32& rng, char outBuf[64], size_t& outLen) noexcept {
    const uint32_t kind = rng.NextU32() % 5u;
    outLen = 0;
    if (kind == 0) {
        // Empty payload
        return;
    }
    if (kind == 1) {
        // Valid ASCII
        const size_t n = 1u + (rng.NextU32() % 20u);
        for (size_t i = 0; i < n; ++i) {
            outBuf[i] = static_cast<char>(0x20u + (rng.NextU32() % 95u));
        }
        outLen = n;
        return;
    }
    if (kind == 2) {
        // Valid multi-byte UTF-8 (1..4 byte scalars, no NUL)
        const uint32_t cps = 1u + (rng.NextU32() % 10u);
        for (uint32_t k = 0; k < cps && outLen + 4 <= 60; ++k) {
            const uint32_t r = rng.NextU32() % 4u;
            uint32_t cp = 0x41u;
            if (r == 0) {
                cp = 1u + (rng.NextU32() % 0x7Eu);
            } else if (r == 1) {
                cp = 0x80u + (rng.NextU32() % 0x700u);
            } else if (r == 2) {
                cp = 0x4E00u + (rng.NextU32() % 0x1000u);
            } else {
                cp = 0x1F300u + (rng.NextU32() % 0x400u);
            }
            uint8_t tmp[4] = {};
            const uint32_t n = EncodeUtf8(cp, tmp);
            memcpy(outBuf + outLen, tmp, n);
            outLen += n;
        }
        return;
    }
    if (kind == 3) {
        // Bytes with at least one embedded NUL
        const size_t n = 1u + (rng.NextU32() % 16u);
        for (size_t i = 0; i < n; ++i) {
            outBuf[i] = static_cast<char>('a' + (rng.NextU32() % 26u));
        }
        outBuf[rng.NextU32() % n] = '\0';
        if ((rng.NextU32() & 1u) != 0u) {
            outBuf[rng.NextU32() % n] = '\0';
        }
        outLen = n;
        return;
    }
    // Arbitrary raw bytes (frequently malformed UTF-8 + possible NULs)
    const size_t n = 1u + (rng.NextU32() % 24u);
    for (size_t i = 0; i < n; ++i) {
        outBuf[i] = static_cast<char>(rng.NextU32() & 0xFFu);
    }
    outLen = n;
}

uint64_t RunSuitePropertyFuzz(RunnerStats& stats, AllocTotals& totals, uint64_t seed, uint32_t steps) noexcept {
    stats.currentSuite = "PROPERTY_FUZZ";
    Fingerprint fp;
    Pcg32 rng(seed ^ UINT64_C(0x50524F5046555A5A), 6);

    FaultInjectAllocator alloc;
    {
        String live(alloc.Context());
        ShadowBytes shadow;
        StringInternTable intern(alloc.Context());
        constexpr size_t kMaxShadowIntern = 128;
        ShadowInternSlot shadowIntern[kMaxShadowIntern];
        size_t shadowInternCount = 0;

        for (uint32_t step = 0; step < steps; ++step) {
            char payload[64] = {};
            size_t payloadLen = 0;
            GeneratePayload(rng, payload, payloadLen);
            const StringView pView(payload, payloadLen);

            const uint32_t op = rng.NextU32() % 10u;
            const bool injectOom = ((rng.NextU32() % 19u) == 0u);

            if (op == 0) {
                // TryAssign (with optional single-shot OOM)
                const size_t oldCap = live.Capacity();
                const uint64_t oldGen = live.StorageGeneration();
                if (injectOom) {
                    alloc.FailNext();
                }
                const bool ok = live.TryAssign(pView);
                alloc.AllowAll();
                if (ok) {
                    if (payloadLen > 0) {
                        memcpy(shadow.data, payload, payloadLen);
                    }
                    shadow.size = payloadLen;
                    if (payloadLen <= oldCap) {
                        HARDEN_CHECK(stats, live.StorageGeneration() == oldGen);
                    }
                } else {
                    HARDEN_CHECK(stats, injectOom && payloadLen > oldCap);
                    HARDEN_CHECK(stats, live.StorageGeneration() == oldGen);
                }
            } else if (op == 1) {
                // TryAppend (cap total shadow size to 2000 bytes)
                if (shadow.size + payloadLen <= 2000) {
                    const size_t oldCap = live.Capacity();
                    const uint64_t oldGen = live.StorageGeneration();
                    if (injectOom) {
                        alloc.FailNext();
                    }
                    const bool ok = live.TryAppend(pView);
                    alloc.AllowAll();
                    if (ok) {
                        if (payloadLen > 0) {
                            memcpy(shadow.data + shadow.size, payload, payloadLen);
                        }
                        shadow.size += payloadLen;
                    } else {
                        HARDEN_CHECK(stats, injectOom && shadow.size + payloadLen > oldCap);
                        HARDEN_CHECK(stats, live.StorageGeneration() == oldGen);
                    }
                }
            } else if (op == 2) {
                // TryAssignCString
                const bool hasNul = pView.ContainsEmbeddedNul();
                const bool ok = live.TryAssignCString(pView);
                if (hasNul) {
                    HARDEN_CHECK(stats, !ok);
                } else {
                    HARDEN_CHECK(stats, ok);
                    if (payloadLen > 0) {
                        memcpy(shadow.data, payload, payloadLen);
                    }
                    shadow.size = payloadLen;
                }
            } else if (op == 3) {
                // TryAppendCString
                if (shadow.size + payloadLen <= 2000) {
                    const bool hasNul = pView.ContainsEmbeddedNul();
                    const bool ok = live.TryAppendCString(pView);
                    if (hasNul) {
                        HARDEN_CHECK(stats, !ok);
                    } else {
                        HARDEN_CHECK(stats, ok);
                        if (payloadLen > 0) {
                            memcpy(shadow.data + shadow.size, payload, payloadLen);
                        }
                        shadow.size += payloadLen;
                    }
                }
            } else if (op == 4) {
                // Clear
                const size_t oldCap = live.Capacity();
                live.Clear();
                shadow.size = 0;
                HARDEN_CHECK(stats, live.Capacity() == oldCap);
            } else if (op == 5) {
                // Release
                live.Release();
                shadow.size = 0;
                HARDEN_CHECK(stats, live.Capacity() == 0 && live.StorageGeneration() == 0);
            } else if (op == 6) {
                // Copy into a temporary String and move back
                String copy(alloc.Context());
                HARDEN_CHECK(stats, copy.TryCopyFrom(live));
                HARDEN_CHECK(stats, copy.View() == shadow.View());
                live = std::move(copy);
                HARDEN_CHECK(stats, copy.IsEmpty());
            } else if (op == 7) {
                // StringView slicing invariants on current live string
                const StringView v = live.View();
                const size_t off = rng.NextU32() % (v.Size() + 4u);
                const size_t cnt = rng.NextU32() % (v.Size() + 4u);
                StringView slice("unchanged");
                const bool ok = v.TrySubstr(off, cnt, slice);
                const bool expectedOk = (off <= v.Size() && cnt <= v.Size() - off);
                HARDEN_CHECK(stats, ok == expectedOk);
                if (ok) {
                    HARDEN_CHECK(stats, slice.Size() == cnt);
                    if (cnt > 0) {
                        HARDEN_CHECK(stats, memcmp(slice.Data(), shadow.data + off, cnt) == 0);
                    }
                } else {
                    HARDEN_CHECK(stats, slice == StringView("unchanged"));
                }
            } else if (op == 8) {
                // Intern payload (or re-intern an existing shadow key)
                StringView target = pView;
                if (shadowInternCount > 0 && (rng.NextU32() & 1u) != 0u) {
                    const size_t pick = rng.NextU32() % shadowInternCount;
                    target = StringView(shadowIntern[pick].data, shadowIntern[pick].size);
                }
                // Find in shadow table
                size_t existingIdx = kMaxShadowIntern;
                for (size_t i = 0; i < shadowInternCount; ++i) {
                    if (StringView(shadowIntern[i].data, shadowIntern[i].size) == target) {
                        existingIdx = i;
                        break;
                    }
                }
                if (existingIdx != kMaxShadowIntern) {
                    StringName dup;
                    HARDEN_CHECK(stats, intern.TryIntern(target, dup));
                    HARDEN_CHECK(stats, dup == shadowIntern[existingIdx].handle);
                    HARDEN_CHECK(stats, intern.Find(target) == dup);
                } else if (shadowInternCount < kMaxShadowIntern) {
                    if (injectOom) {
                        alloc.FailNext();
                    }
                    StringName inserted;
                    const bool ok = intern.TryIntern(target, inserted);
                    alloc.AllowAll();
                    if (ok) {
                        HARDEN_CHECK(stats, inserted.IsValid() && inserted.View() == target);
                        ShadowInternSlot& slot = shadowIntern[shadowInternCount++];
                        if (target.Size() > 0) {
                            memcpy(slot.data, target.Data(), target.Size());
                        }
                        slot.size = target.Size();
                        slot.handle = inserted;
                        HARDEN_CHECK(stats, intern.Count() == shadowInternCount);
                    } else {
                        HARDEN_CHECK(stats, injectOom && !inserted.IsValid() && intern.Count() == shadowInternCount);
                    }
                }
            } else {
                // Periodic Clear/Release of intern table when full or randomly
                if (shadowInternCount >= kMaxShadowIntern || (rng.NextU32() % 16u) == 0u) {
                    if ((rng.NextU32() & 1u) != 0u) {
                        intern.Clear();
                    } else {
                        intern.Release();
                    }
                    shadowInternCount = 0;
                    HARDEN_CHECK(stats, intern.Count() == 0);
                }
            }

            // Full invariant verification against shadow model on EVERY step.
            HARDEN_CHECK(stats, live.Size() == shadow.size);
            HARDEN_CHECK(stats, live.View() == shadow.View());
            HARDEN_CHECK(stats, live.Data()[live.Size()] == '\0');
            const bool shadowHasNul = shadow.ContainsNul();
            HARDEN_CHECK(stats, live.ContainsEmbeddedNul() == shadowHasNul);
            const char* cstr = live.TryCStr();
            if (shadowHasNul) {
                HARDEN_CHECK(stats, cstr == nullptr);
            } else {
                HARDEN_CHECK(stats, cstr != nullptr && strlen(cstr) == shadow.size);
                if (shadow.size > 0) {
                    HARDEN_CHECK(stats, memcmp(cstr, shadow.data, shadow.size) == 0);
                }
            }
            const Utf8Validation liveUtf8 = live.CheckUtf8();
            const OracleResult refUtf8 =
                ReferenceValidateUtf8(reinterpret_cast<const uint8_t*>(shadow.data), shadow.size);
            HARDEN_CHECK(stats, liveUtf8.error == refUtf8.error && liveUtf8.errorOffset == refUtf8.errorOffset &&
                                    liveUtf8.codePointCount == refUtf8.codePointCount &&
                                    liveUtf8.byteCount == shadow.size);

            fp.MixU64(static_cast<uint64_t>(live.Size()));
            fp.MixU64(shadowHasNul ? 1u : 0u);
            fp.MixU64(static_cast<uint64_t>(liveUtf8.error));
            fp.MixU64(static_cast<uint64_t>(liveUtf8.errorOffset));
            fp.MixU64(static_cast<uint64_t>(intern.Count()));
        }

        // Verify all remaining shadow intern entries are still retrievable.
        for (size_t i = 0; i < shadowInternCount; ++i) {
            const StringView kv(shadowIntern[i].data, shadowIntern[i].size);
            const StringName found = intern.Find(kv);
            HARDEN_CHECK(stats, found == shadowIntern[i].handle && found.View() == kv);
            fp.MixU64(found.Index());
            fp.MixU64(found.Hash());
        }
    }
    HARDEN_CHECK(stats, alloc.ActiveCount() == 0 && alloc.ActiveBytes() == 0 && alloc.InvalidDeallocs() == 0 &&
                            alloc.CrossDeallocs() == 0);
    totals.Absorb(alloc);

    return fp.state;
}

uint64_t ParseSeedArg(const char* text) noexcept {
    if (text == nullptr) {
        return UINT64_C(0x2026121553545203);
    }
    return static_cast<uint64_t>(strtoull(text, nullptr, 0));
}

} // namespace

int main(int argc, char** argv) {
    uint64_t seed = UINT64_C(0x2026121553545203);
    uint32_t steps = 2000;
    for (int i = 1; i + 1 < argc; ++i) {
        if (strcmp(argv[i], "--seed") == 0) {
            seed = ParseSeedArg(argv[++i]);
        } else if (strcmp(argv[i], "--steps") == 0) {
            const unsigned long parsed = strtoul(argv[++i], nullptr, 10);
            if (parsed > 0 && parsed <= 1000000ul) {
                steps = static_cast<uint32_t>(parsed);
            }
        }
    }

    RunnerStats stats;
    AllocTotals totals;

    const char* versionTag = FoundationVersionTag();
    HARDEN_CHECK(stats, versionTag != nullptr && versionTag[0] != '\0');

    const uint64_t c0 = stats.checks;
    const uint64_t hUtf8Exh = RunSuiteUtf8Exhaustive(stats);
    const uint64_t c1 = stats.checks;
    printf("SUITE_UTF8_EXHAUSTIVE checks=%llu hash=%016llx\n", static_cast<unsigned long long>(c1 - c0),
           static_cast<unsigned long long>(hUtf8Exh));

    const uint64_t hUtf8Off = RunSuiteUtf8Offsets(stats, seed);
    const uint64_t c2 = stats.checks;
    printf("SUITE_UTF8_OFFSETS checks=%llu hash=%016llx\n", static_cast<unsigned long long>(c2 - c1),
           static_cast<unsigned long long>(hUtf8Off));

    const uint64_t hView = RunSuiteStringView(stats);
    const uint64_t c3 = stats.checks;
    printf("SUITE_STRING_VIEW checks=%llu hash=%016llx\n", static_cast<unsigned long long>(c3 - c2),
           static_cast<unsigned long long>(hView));

    const uint64_t hString = RunSuiteStringOwning(stats, totals);
    const uint64_t c4 = stats.checks;
    printf("SUITE_STRING_OWNING checks=%llu hash=%016llx\n", static_cast<unsigned long long>(c4 - c3),
           static_cast<unsigned long long>(hString));

    const uint64_t hIntern = RunSuiteStringIntern(stats, totals);
    const uint64_t c5 = stats.checks;
    printf("SUITE_STRING_INTERN checks=%llu hash=%016llx\n", static_cast<unsigned long long>(c5 - c4),
           static_cast<unsigned long long>(hIntern));

    const uint64_t hFuzz = RunSuitePropertyFuzz(stats, totals, seed, steps);
    const uint64_t c6 = stats.checks;
    printf("SUITE_PROPERTY_FUZZ checks=%llu steps=%u hash=%016llx\n", static_cast<unsigned long long>(c6 - c5),
           steps, static_cast<unsigned long long>(hFuzz));

    Fingerprint overall;
    overall.MixU64(hUtf8Exh);
    overall.MixU64(hUtf8Off);
    overall.MixU64(hView);
    overall.MixU64(hString);
    overall.MixU64(hIntern);
    overall.MixU64(hFuzz);

    const bool allocBalanced = (totals.totalAllocs == totals.totalFrees && totals.totalAllocs > 0 &&
                                totals.activeCount == 0 && totals.activeBytes == 0 && totals.invalidDeallocs == 0 &&
                                totals.crossDeallocs == 0);
    HARDEN_CHECK(stats, allocBalanced);

    printf("ALLOC_DETAIL total_allocs=%llu total_frees=%llu active_count=%llu active_bytes=%llu "
           "invalid_deallocs=%llu cross_deallocs=%llu\n",
           static_cast<unsigned long long>(totals.totalAllocs), static_cast<unsigned long long>(totals.totalFrees),
           static_cast<unsigned long long>(totals.activeCount), static_cast<unsigned long long>(totals.activeBytes),
           static_cast<unsigned long long>(totals.invalidDeallocs),
           static_cast<unsigned long long>(totals.crossDeallocs));

    printf("NOVA_HARDEN_STRINGS_PASS checks=%llu failures=%llu leaks=%llu alloc_balanced=%d "
           "active_count=%llu active_bytes=%llu invalid_deallocs=%llu cross_deallocs=%llu overall_hash=%016llx\n",
           static_cast<unsigned long long>(stats.checks), static_cast<unsigned long long>(stats.failures),
           static_cast<unsigned long long>(totals.activeCount), allocBalanced ? 1 : 0,
           static_cast<unsigned long long>(totals.activeCount), static_cast<unsigned long long>(totals.activeBytes),
           static_cast<unsigned long long>(totals.invalidDeallocs),
           static_cast<unsigned long long>(totals.crossDeallocs), static_cast<unsigned long long>(overall.state));

    return (stats.failures == 0 && allocBalanced) ? 0 : 1;
}

#pragma once

#include <stddef.h>
#include <stdint.h>
#include <type_traits>

#include "memory/allocator.hpp"
#include "sequence/error.hpp"
#include "text/string.hpp"
#include "text/string_view.hpp"
#include "text/utf8.hpp"

namespace nova::stress_unicode {

// Isolated translation-unit facade for nova_reflection (Variant, ClassDB, PtrCall, VariantCall).
// Keeps engine/reflection/value/value_types.hpp separate from engine/scene/world/entity.hpp
// (known RFC-0005 EntityHandle/EntityRef header collision) while linking real nova_reflection
// directly into the same executable with zero mocks.
struct ReflectionPipelineHost;

inline constexpr size_t kReflectionVariantExpectedSize = 32u;
inline constexpr size_t kReflectionVariantExpectedAlign = 8u;
inline constexpr size_t kMaxReflectionBannerBytes = 65536u;
inline constexpr size_t kMaxReflectionLocaleTagBytes = 64u;

static_assert(kReflectionVariantExpectedSize == 32u && kReflectionVariantExpectedAlign == 8u,
              "Reflection Variant ABI invariant mismatch");
static_assert(kMaxReflectionBannerBytes >= 4096u && kMaxReflectionLocaleTagBytes >= 16u,
              "Reflection Unicode banner/locale bounds invalid");

// Honesty invariant: complex-script shaping / BiDi certification flags MUST NEVER be spoofed
// to true on uncertified pipelines (docs/localization.md §6.1).
[[nodiscard]] constexpr bool IsHonestUncertifiedCapability(bool certifiedFlag) noexcept {
    return !certifiedFlag;
}
static_assert(IsHonestUncertifiedCapability(false), "Uncertified capability must pass honesty check");
static_assert(!IsHonestUncertifiedCapability(true), "Spoofed certified flag must fail honesty check");

// Allocator must remain valid for the entire lifetime of the returned host.
// Returns nullptr on invalid allocator or allocation/registration failure (zero leaks).
[[nodiscard]] ReflectionPipelineHost* CreateReflectionPipelineHost(AllocatorContext allocator) noexcept;
// Null-safe; releases all host allocations back to its originating allocator.
void DestroyReflectionPipelineHost(ReflectionPipelineHost* host) noexcept;

// Non-copyable RAII owner for ReflectionPipelineHost to guarantee zero leaks on early exits.
class ScopedReflectionPipelineHost final {
public:
    ScopedReflectionPipelineHost() noexcept = default;
    explicit ScopedReflectionPipelineHost(ReflectionPipelineHost* host) noexcept : m_host(host) {}
    ~ScopedReflectionPipelineHost() noexcept { Reset(); }

    ScopedReflectionPipelineHost(const ScopedReflectionPipelineHost&) = delete;
    ScopedReflectionPipelineHost& operator=(const ScopedReflectionPipelineHost&) = delete;

    ScopedReflectionPipelineHost(ScopedReflectionPipelineHost&& other) noexcept : m_host(other.m_host) {
        other.m_host = nullptr;
    }

    ScopedReflectionPipelineHost& operator=(ScopedReflectionPipelineHost&& other) noexcept {
        if (this != &other) {
            Reset();
            m_host = other.m_host;
            other.m_host = nullptr;
        }
        return *this;
    }

    void Reset(ReflectionPipelineHost* next = nullptr) noexcept {
        if (m_host != nullptr) {
            DestroyReflectionPipelineHost(m_host);
        }
        m_host = next;
    }

    [[nodiscard]] ReflectionPipelineHost* Get() const noexcept { return m_host; }
    [[nodiscard]] bool IsValid() const noexcept { return m_host != nullptr; }
    [[nodiscard]] ReflectionPipelineHost* Release() noexcept {
        ReflectionPipelineHost* out = m_host;
        m_host = nullptr;
        return out;
    }

private:
    ReflectionPipelineHost* m_host = nullptr;
};

// Wraps localizedText + localeTag into COW nova::Variant::TryFromString, validates
// Variant layout & refcount transitions (1 -> 3 -> 1), dispatches via ClassDB::CallVariantByName
// on registered UnicodeLabelComponent, and returns the exact Variant UTF-8 bytes in outReflected.
[[nodiscard]] Result<void> DispatchReflectionBanner(ReflectionPipelineHost* host, StringView localizedText,
                                                    StringView localeTag, int64_t sequence, String& outReflected,
                                                    uint64_t& outChecksAdded) noexcept;

[[nodiscard]] int64_t GetReflectionHostUpdateCount(const ReflectionPipelineHost* host) noexcept;
[[nodiscard]] uint64_t GetReflectionHostDigest(const ReflectionPipelineHost* host) noexcept;

// Zero-STL, zero-allocation UTF-8, bounds/overflow, NFC/combining-mark, and RTL/BiDi inspection helpers.
struct Utf8BannerInspection {
    bool validUtf8 = false;
    bool withinBounds = false;
    bool hasCombiningMarks = false;
    bool hasRtlOrBidi = false;
    size_t codePointCount = 0u;
};

[[nodiscard]] inline bool IsValidLocaleTagAscii(StringView localeTag) noexcept {
    if (localeTag.Data() == nullptr || localeTag.IsEmpty() || localeTag.Size() > kMaxReflectionLocaleTagBytes) {
        return false;
    }
    for (size_t i = 0u; i < localeTag.Size(); ++i) {
        const unsigned char c = static_cast<unsigned char>(localeTag[i]);
        const bool isAlpha = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z');
        const bool isDigit = (c >= '0' && c <= '9');
        const bool isSep = (c == '-' || c == '_');
        if (!isAlpha && !isDigit && !isSep) {
            return false;
        }
    }
    return true;
}

[[nodiscard]] inline Utf8BannerInspection InspectUtf8Banner(StringView text) noexcept {
    Utf8BannerInspection report{};
    if (text.Size() > kMaxReflectionBannerBytes) {
        return report;
    }
    if (text.Size() > 0u && text.Data() == nullptr) {
        return report;
    }
    report.withinBounds = true;

    const Utf8Validation validation = text.CheckUtf8();
    if (!validation.IsValid()) {
        return report;
    }
    const uint8_t* raw = reinterpret_cast<const uint8_t*>(text.Data());
    size_t offset = 0u;
    size_t decodedCount = 0u;
    while (offset < text.Size()) {
        const Utf8Decoded dec = DecodeUtf8(raw, text.Size(), offset);
        if (dec.error != Utf8Error::Ok || dec.byteLength == 0u || dec.byteLength > text.Size() - offset) {
            return report;
        }
        const uint32_t cp = dec.codePoint;
        if ((cp >= 0x0300u && cp <= 0x036Fu) || (cp >= 0x0591u && cp <= 0x05C7u) ||
            (cp >= 0x064Bu && cp <= 0x065Fu) || (cp >= 0x3099u && cp <= 0x309Au) ||
            (cp >= 0xFE00u && cp <= 0xFE0Fu)) {
            report.hasCombiningMarks = true;
        }
        if ((cp >= 0x0590u && cp <= 0x08FFu) || (cp == 0x200Eu) || (cp == 0x200Fu) ||
            (cp >= 0x2066u && cp <= 0x2069u)) {
            report.hasRtlOrBidi = true;
        }
        offset += dec.byteLength;
        ++decodedCount;
    }
    if (decodedCount != validation.codePointCount) {
        return report;
    }
    report.validUtf8 = true;
    report.codePointCount = decodedCount;
    return report;
}

[[nodiscard]] inline bool ValidateReflectionBannerInputs(StringView localizedText, StringView localeTag) noexcept {
    if (!IsValidLocaleTagAscii(localeTag)) {
        return false;
    }
    const Utf8BannerInspection insp = InspectUtf8Banner(localizedText);
    return insp.withinBounds && insp.validUtf8;
}

// Executes Suite 3 (REFLECTION_VARIANT_COW_UNICODE_STRESS) directly against nova_reflection.
struct ReflectionSuiteResult {
    uint64_t checks = 0u;
    uint64_t failures = 0u;
    uint64_t allocs = 0u;
    uint64_t deallocs = 0u;
    uint64_t leaks = 0u;
    uint64_t fingerprint = 0u;
    bool passed = false;

    [[nodiscard]] constexpr bool IsLeakFree() const noexcept { return leaks == 0u && allocs == deallocs; }
    [[nodiscard]] constexpr bool IsCleanPass() const noexcept {
        return passed && failures == 0u && checks > 0u && IsLeakFree();
    }
};

static_assert(std::is_standard_layout_v<ReflectionSuiteResult>, "ReflectionSuiteResult must be standard-layout");
static_assert(std::is_trivially_copyable_v<ReflectionSuiteResult>, "ReflectionSuiteResult must be trivially copyable");
static_assert(sizeof(ReflectionSuiteResult) == 56u && alignof(ReflectionSuiteResult) == 8u,
              "ReflectionSuiteResult ABI layout mismatch");
static_assert(offsetof(ReflectionSuiteResult, checks) == 0u);
static_assert(offsetof(ReflectionSuiteResult, failures) == 8u);
static_assert(offsetof(ReflectionSuiteResult, allocs) == 16u);
static_assert(offsetof(ReflectionSuiteResult, deallocs) == 24u);
static_assert(offsetof(ReflectionSuiteResult, leaks) == 32u);
static_assert(offsetof(ReflectionSuiteResult, fingerprint) == 40u);
static_assert(offsetof(ReflectionSuiteResult, passed) == 48u);
static_assert(!ReflectionSuiteResult{}.IsCleanPass(), "Default ReflectionSuiteResult must not report clean pass");
static_assert(!(ReflectionSuiteResult{10u, 0u, 5u, 4u, 1u, 1u, true}).IsCleanPass(),
              "Leaky ReflectionSuiteResult must not report clean pass");
static_assert((ReflectionSuiteResult{10u, 0u, 5u, 5u, 0u, 1u, true}).IsCleanPass(),
              "Clean zero-leak ReflectionSuiteResult must report clean pass");

[[nodiscard]] ReflectionSuiteResult RunReflectionVariantCowUnicodeSuite() noexcept;

} // namespace nova::stress_unicode

#pragma once

// Pure Foundation header for the C20-01 Static Nano AOT 16-field contract probe.
// Zero daScript headers, zero STL containers/strings, zero exceptions (ADR-0012).

#include <stddef.h>
#include <stdint.h>

#include "runtime2d_types.hpp"

#if defined(_LIBCPP_VECTOR) || defined(_LIBCPP_STRING) || defined(_LIBCPP_MAP) || defined(_LIBCPP_UNORDERED_MAP) || \
    defined(_GLIBCXX_VECTOR) || defined(_GLIBCXX_STRING) || defined(_GLIBCXX_MAP) || defined(_VECTOR_) ||            \
    defined(_STRING_)
#error "nano_contract_bridge.hpp must not pull in STL container or string headers (ADR-0012)"
#endif

#if defined(DAS_VERSION)
#error "nano_contract_bridge.hpp must not pull in vendor daScript headers (ADR-0012)"
#endif

namespace nova::c20_nano {

inline constexpr uint32_t kNanoMaxScriptFields = nova::runtime2d::kMaxScriptFields;
inline constexpr uint32_t kNanoOverflowSentinelCount = kNanoMaxScriptFields + 1u;
inline constexpr size_t kNanoMaxFieldPayloadBytes =
    sizeof(nova::runtime2d::ScriptFieldKV) * static_cast<size_t>(kNanoMaxScriptFields);
inline constexpr size_t kNanoStatusBufferBytes = sizeof(nova::runtime2d::ScriptTickOutput::statusUtf8);
inline constexpr float kNanoMinSpeedMultiplier = 0.0f;
inline constexpr float kNanoMaxSpeedMultiplier = 10.0f;
inline constexpr float kNanoDefaultSpeedMultiplier = 1.0f;
inline constexpr uint32_t kNanoStaticProgramVersion = 1u;

static_assert(kNanoMaxScriptFields == 16u, "C20-01 Nano contract freezes max script fields at 16");
static_assert(kNanoOverflowSentinelCount == 17u, "C20-01 Nano overflow sentinel must be 17");
static_assert(sizeof(nova::runtime2d::ScriptFieldKV) == 16u, "ScriptFieldKV layout must stay 16 bytes");
static_assert(alignof(nova::runtime2d::ScriptFieldKV) == alignof(uint64_t), "ScriptFieldKV alignment must stay 8 bytes");
static_assert(kNanoMaxFieldPayloadBytes == 256u, "C20-01 Nano field payload must stay 256 bytes");
static_assert(kNanoStatusBufferBytes == 64u, "ScriptTickOutput::statusUtf8 must stay 64 bytes");

[[nodiscard]] constexpr bool IsValidFieldCount(uint32_t count) noexcept {
    return count <= kNanoMaxScriptFields;
}

[[nodiscard]] constexpr bool IsOverflowFieldCount(uint32_t count) noexcept {
    return count > kNanoMaxScriptFields;
}

[[nodiscard]] constexpr bool IsValidFieldIndex(uint32_t index, uint32_t count) noexcept {
    return IsValidFieldCount(count) && index < count;
}

[[nodiscard]] constexpr bool TryCheckedFieldPayloadBytes(uint32_t fieldCount, size_t& outBytes) noexcept {
    if (!IsValidFieldCount(fieldCount)) {
        outBytes = 0u;
        return false;
    }
    outBytes = static_cast<size_t>(fieldCount) * sizeof(nova::runtime2d::ScriptFieldKV);
    return true;
}

[[nodiscard]] constexpr bool HasExportBufferCapacity(const nova::runtime2d::ScriptFieldKV* outData,
                                                     size_t outCapacity, uint32_t requiredCount) noexcept {
    if (!IsValidFieldCount(requiredCount)) {
        return false;
    }
    if (outCapacity < static_cast<size_t>(requiredCount)) {
        return false;
    }
    return requiredCount == 0u || outData != nullptr;
}

[[nodiscard]] constexpr bool HasExportBufferCapacity(nova::Span<nova::runtime2d::ScriptFieldKV> outFields,
                                                     uint32_t requiredCount) noexcept {
    return HasExportBufferCapacity(outFields.Data(), outFields.Size(), requiredCount);
}

[[nodiscard]] constexpr nova::ErrorCode ValidateImportFieldBuffer(
    const nova::runtime2d::ScriptFieldKV* data, size_t count) noexcept {
    if (count > static_cast<size_t>(kNanoMaxScriptFields)) {
        return nova::ErrorCode::OutOfCapacity;
    }
    if (count > 0u && data == nullptr) {
        return nova::ErrorCode::InvalidArgument;
    }
    for (size_t i = 0u; i < count; ++i) {
        for (size_t j = 0u; j < i; ++j) {
            if (data[j].fieldId == data[i].fieldId) {
                return nova::ErrorCode::AlreadyExists;
            }
        }
    }
    return nova::ErrorCode::Ok;
}

[[nodiscard]] constexpr nova::ErrorCode ValidateImportFieldSpan(
    nova::Span<const nova::runtime2d::ScriptFieldKV> fields) noexcept {
    return ValidateImportFieldBuffer(fields.Data(), fields.Size());
}

[[nodiscard]] constexpr float SanitizeNanoSpeedMultiplier(float speed) noexcept {
    return (speed > kNanoMinSpeedMultiplier && speed <= kNanoMaxSpeedMultiplier) ? speed : kNanoDefaultSpeedMultiplier;
}

[[nodiscard]] constexpr bool TryCheckedNextVersion(uint32_t currentVersion, uint32_t& outNextVersion) noexcept {
    if (currentVersion == 0u || currentVersion == UINT32_MAX) {
        outNextVersion = 0u;
        return false;
    }
    outNextVersion = currentVersion + 1u;
    return true;
}

[[nodiscard]] constexpr bool TryCheckedNextFailureCount(uint32_t currentCount, uint32_t& outNextCount) noexcept {
    if (currentCount == UINT32_MAX) {
        outNextCount = currentCount;
        return false;
    }
    outNextCount = currentCount + 1u;
    return true;
}

// Stale-handle / lifecycle version token captured from an initialized NanoContractHost2D.
// Invalidated whenever the host shuts down (activeVersion == 0) or changes program version.
struct NanoVersionToken {
    uint32_t version = 0u;

    [[nodiscard]] constexpr bool IsValid() const noexcept { return version != 0u; }
    [[nodiscard]] constexpr bool MatchesActive(uint32_t activeVersion) const noexcept {
        return version != 0u && activeVersion != 0u && version == activeVersion;
    }
};

struct NanoContractHostImpl;

class NanoContractHost2D final : public nova::runtime2d::IScriptHost2D {
public:
    NanoContractHost2D() noexcept = default;
    ~NanoContractHost2D() override;
    NanoContractHost2D(const NanoContractHost2D&) = delete;
    NanoContractHost2D& operator=(const NanoContractHost2D&) = delete;
    NanoContractHost2D(NanoContractHost2D&&) = delete;
    NanoContractHost2D& operator=(NanoContractHost2D&&) = delete;

    [[nodiscard]] nova::Result<void> Initialize(nova::AllocatorContext allocator) noexcept;
    void Shutdown() noexcept;
    [[nodiscard]] bool IsInitialized() const noexcept;

    [[nodiscard]] nova::Result<void> LoadSource(nova::StringView moduleName, nova::StringView dasSource) noexcept override;
    [[nodiscard]] nova::Result<void> TryReload(nova::StringView moduleName, nova::StringView dasSource) noexcept override;
    [[nodiscard]] nova::Result<void> Step(const nova::runtime2d::ScriptTickInput& input,
                                          nova::runtime2d::ScriptTickOutput& out) noexcept override;
    [[nodiscard]] nova::Result<void> ExportState(nova::Span<nova::runtime2d::ScriptFieldKV> outFields,
                                                 uint32_t& outCount) const noexcept override;
    [[nodiscard]] nova::Result<void> ImportState(nova::Span<const nova::runtime2d::ScriptFieldKV> fields) noexcept override;
    [[nodiscard]] nova::Result<void> Reset() noexcept override;
    // Test helper to pass levelId to on_reset for overflow/REC-02 negative probes.
    [[nodiscard]] nova::Result<void> ResetWithLevel(uint32_t levelId) noexcept;
    [[nodiscard]] uint32_t CurrentVersion() const noexcept override;
    [[nodiscard]] uint32_t BindingFailureCount() const noexcept override;
    [[nodiscard]] nova::StringView LastDiagnostic() const noexcept override;

    [[nodiscard]] NanoVersionToken CaptureVersionToken() const noexcept {
        return NanoVersionToken{IsInitialized() ? CurrentVersion() : 0u};
    }
    [[nodiscard]] bool IsVersionTokenCurrent(NanoVersionToken token) const noexcept {
        return IsInitialized() && token.MatchesActive(CurrentVersion());
    }

private:
    nova::AllocatorContext m_allocator{};
    NanoContractHostImpl* m_impl = nullptr;
};

namespace detail {

template <typename T>
inline constexpr bool kIsCopyConstructible = requires(const T& other) { T(other); };

template <typename T>
inline constexpr bool kIsCopyAssignable = requires(T& dst, const T& src) { dst = src; };

template <typename T>
inline constexpr bool kIsMoveConstructible = requires(T&& other) { T(static_cast<T&&>(other)); };

template <typename T>
inline constexpr bool kIsMoveAssignable = requires(T& dst, T&& src) { dst = static_cast<T&&>(src); };

} // namespace detail

static_assert(!detail::kIsCopyConstructible<NanoContractHost2D>,
              "NanoContractHost2D must not be copy-constructible");
static_assert(!detail::kIsCopyAssignable<NanoContractHost2D>,
              "NanoContractHost2D must not be copy-assignable");
static_assert(!detail::kIsMoveConstructible<NanoContractHost2D>,
              "NanoContractHost2D must not be move-constructible");
static_assert(!detail::kIsMoveAssignable<NanoContractHost2D>,
              "NanoContractHost2D must not be move-assignable");

static_assert(IsValidFieldCount(0u) && IsValidFieldCount(16u) && !IsValidFieldCount(17u));
static_assert(!IsOverflowFieldCount(16u) && IsOverflowFieldCount(17u) && IsOverflowFieldCount(UINT32_MAX));
static_assert(IsValidFieldIndex(0u, 16u) && IsValidFieldIndex(15u, 16u) && !IsValidFieldIndex(16u, 16u));
static_assert(!IsValidFieldIndex(0u, 0u) && !IsValidFieldIndex(0u, 17u));
static_assert(!HasExportBufferCapacity(nullptr, 16u, 1u) && HasExportBufferCapacity(nullptr, 0u, 0u));
static_assert(ValidateImportFieldBuffer(nullptr, 0u) == nova::ErrorCode::Ok);
static_assert(ValidateImportFieldBuffer(nullptr, 1u) == nova::ErrorCode::InvalidArgument);
static_assert(ValidateImportFieldBuffer(nullptr, 17u) == nova::ErrorCode::OutOfCapacity);
static_assert(SanitizeNanoSpeedMultiplier(1.5f) == 1.5f && SanitizeNanoSpeedMultiplier(10.0f) == 10.0f);
static_assert(SanitizeNanoSpeedMultiplier(0.0f) == 1.0f && SanitizeNanoSpeedMultiplier(-2.0f) == 1.0f &&
              SanitizeNanoSpeedMultiplier(10.5f) == 1.0f);
static_assert(!NanoVersionToken{0u}.IsValid() && !NanoVersionToken{0u}.MatchesActive(1u));
static_assert(NanoVersionToken{1u}.IsValid() && NanoVersionToken{1u}.MatchesActive(1u) &&
              !NanoVersionToken{1u}.MatchesActive(0u) && !NanoVersionToken{1u}.MatchesActive(2u));

} // namespace nova::c20_nano

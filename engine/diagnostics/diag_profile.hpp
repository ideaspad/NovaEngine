#pragma once

#include <stddef.h>
#include <stdint.h>

#include "sequence/error.hpp"
#include "text/string_view.hpp"

// Compile-time build profile definitions (DIAG-01).
#define NOVA_DIAG_PROFILE_DEBUG 0
#define NOVA_DIAG_PROFILE_DEVELOPMENT 1
#define NOVA_DIAG_PROFILE_SHIPPING 2

#if (defined(NOVA_DIAG_SHIPPING) && (NOVA_DIAG_SHIPPING != 0)) || (defined(NOVA_SHIPPING) && (NOVA_SHIPPING != 0))
#    undef NOVA_DIAG_PROFILE
#    define NOVA_DIAG_PROFILE NOVA_DIAG_PROFILE_SHIPPING
#elif defined(NOVA_DIAG_DEBUG) && (NOVA_DIAG_DEBUG != 0)
#    undef NOVA_DIAG_PROFILE
#    define NOVA_DIAG_PROFILE NOVA_DIAG_PROFILE_DEBUG
#elif !defined(NOVA_DIAG_PROFILE)
#    define NOVA_DIAG_PROFILE NOVA_DIAG_PROFILE_DEVELOPMENT
#endif

#if NOVA_DIAG_PROFILE == NOVA_DIAG_PROFILE_DEBUG
#    define NOVA_DIAG_IS_DEBUG 1
#    define NOVA_DIAG_IS_DEVELOPMENT 0
#    define NOVA_DIAG_IS_SHIPPING 0
#    define NOVA_DIAG_ENABLE_DEBUG_DRAW 1
#    define NOVA_DIAG_ENABLE_HEAVY_TRACE 1
#elif NOVA_DIAG_PROFILE == NOVA_DIAG_PROFILE_DEVELOPMENT
#    define NOVA_DIAG_IS_DEBUG 0
#    define NOVA_DIAG_IS_DEVELOPMENT 1
#    define NOVA_DIAG_IS_SHIPPING 0
#    define NOVA_DIAG_ENABLE_DEBUG_DRAW 1
#    define NOVA_DIAG_ENABLE_HEAVY_TRACE 1
#elif NOVA_DIAG_PROFILE == NOVA_DIAG_PROFILE_SHIPPING
#    define NOVA_DIAG_IS_DEBUG 0
#    define NOVA_DIAG_IS_DEVELOPMENT 0
#    define NOVA_DIAG_IS_SHIPPING 1
#    define NOVA_DIAG_ENABLE_DEBUG_DRAW 0
#    define NOVA_DIAG_ENABLE_HEAVY_TRACE 0
#else
#    error "Invalid NOVA_DIAG_PROFILE value"
#endif

namespace nova::diag {

enum class BuildProfile : uint8_t {
    Debug = 0,
    Development = 1,
    Shipping = 2,
};

[[nodiscard]] constexpr BuildProfile CurrentBuildProfile() noexcept {
#if NOVA_DIAG_IS_DEBUG
    return BuildProfile::Debug;
#elif NOVA_DIAG_IS_DEVELOPMENT
    return BuildProfile::Development;
#else
    return BuildProfile::Shipping;
#endif
}

[[nodiscard]] constexpr const char* BuildProfileName(BuildProfile profile) noexcept {
    switch (profile) {
        case BuildProfile::Debug:
            return "Debug";
        case BuildProfile::Development:
            return "Development";
        case BuildProfile::Shipping:
            return "Shipping";
    }
    return "Unknown";
}

// Explicit availability status: missing or unsupported metrics MUST report
// MetricState::Unavailable instead of silently returning 0.
enum class MetricState : uint8_t {
    Available = 0,
    Unavailable = 1,
};

enum class UnavailableReason : uint8_t {
    None = 0,
    MissingMetric = 1,
    UnsupportedBackend = 2,
    GpuDisjoint = 3,
    DeviceLost = 4,
    NoSamples = 5,
    Dropped = 6,
};

[[nodiscard]] constexpr const char* MetricStateName(MetricState state) noexcept {
    return state == MetricState::Available ? "Available" : "Unavailable";
}

[[nodiscard]] constexpr const char* UnavailableReasonName(UnavailableReason reason) noexcept {
    switch (reason) {
        case UnavailableReason::None:
            return "None";
        case UnavailableReason::MissingMetric:
            return "MissingMetric";
        case UnavailableReason::UnsupportedBackend:
            return "UnsupportedBackend";
        case UnavailableReason::GpuDisjoint:
            return "GpuDisjoint";
        case UnavailableReason::DeviceLost:
            return "DeviceLost";
        case UnavailableReason::NoSamples:
            return "NoSamples";
        case UnavailableReason::Dropped:
            return "Dropped";
    }
    return "Unknown";
}

// Session & build identity validation helpers (docs/diagnostics.md §6).
// BuildId / GameId: non-empty, <= 63 bytes, no embedded NUL or CR/LF (never truncated, never falls back to gameId).
// SessionId: non-zero 64-bit launch identifier; split into two uint32 values for lossless JS/WASM transport.
inline constexpr size_t kMaxIdentifierLength = 63u;

struct SessionIdParts {
    uint32_t low = 0u;
    uint32_t high = 0u;
};

[[nodiscard]] constexpr bool IsValidSessionId(uint64_t sessionId) noexcept { return sessionId != 0u; }

[[nodiscard]] constexpr SessionIdParts SplitSessionId64(uint64_t sessionId) noexcept {
    return SessionIdParts{
            static_cast<uint32_t>(sessionId & UINT64_C(0xFFFFFFFF)),
            static_cast<uint32_t>((sessionId >> 32u) & UINT64_C(0xFFFFFFFF)),
    };
}

[[nodiscard]] constexpr uint64_t CombineSessionId64(uint32_t low, uint32_t high) noexcept {
    return (static_cast<uint64_t>(high) << 32u) | static_cast<uint64_t>(low);
}

[[nodiscard]] bool IsValidIdentifier(StringView id, size_t maxBytes = kMaxIdentifierLength) noexcept;
[[nodiscard]] inline bool IsValidBuildId(StringView buildId) noexcept {
    return IsValidIdentifier(buildId, kMaxIdentifierLength);
}
[[nodiscard]] inline bool IsValidGameId(StringView gameId) noexcept {
    return IsValidIdentifier(gameId, kMaxIdentifierLength);
}

struct SessionIdentity {
    StringView gameId{};
    StringView buildId{};
    uint64_t sessionId = 0u;
};

[[nodiscard]] ErrorCode ValidateSessionIdentity(const SessionIdentity& identity) noexcept;

struct DiagContext {
    uint64_t frameId = 0;
    uint64_t simTick = 0;
    uint64_t worldKey = 0;
    uint64_t traceId = 0;
    uint32_t threadId = 0;
    StringView buildId{};
};

struct ColorRGBA8 {
    uint8_t r = 255;
    uint8_t g = 255;
    uint8_t b = 255;
    uint8_t a = 255;

    constexpr ColorRGBA8() noexcept = default;
    constexpr ColorRGBA8(uint8_t rv, uint8_t gv, uint8_t bv, uint8_t av = 255) noexcept
        : r(rv), g(gv), b(bv), a(av) {}
};

// Assertion tiers (DIAG-01):
// - DebugAssert: active only in Debug; stripped in Development & Shipping.
// - Assert: active in Debug & Development; redacted/degraded in Shipping.
// - Verify: expression side effects ALWAYS preserved in all profiles; returns ErrorCode.
enum class AssertTier : uint8_t {
    DebugAssert = 0,
    Assert = 1,
    Verify = 2,
};

enum class AssertAction : uint8_t {
    Continue = 0,
    Break = 1,
    Degrade = 2,
};

struct AssertEvent {
    AssertTier tier = AssertTier::Assert;
    ErrorCode errorCode = ErrorCode::InternalError;
    const char* expression = nullptr;
    const char* file = nullptr;
    uint32_t line = 0;
    const char* message = nullptr;
    bool redacted = false;
};

struct AssertStats {
    uint64_t debugAssertFailures = 0;
    uint64_t assertFailures = 0;
    uint64_t verifyFailures = 0;
    uint64_t breakRequests = 0;
    uint64_t degradeEvents = 0;
};

using AssertHandlerFn = AssertAction (*)(void* userData, const AssertEvent& event) noexcept;

void SetAssertHandler(AssertHandlerFn handler, void* userData) noexcept;
void ResetAssertStats() noexcept;
[[nodiscard]] AssertStats GetAssertStats() noexcept;
[[nodiscard]] AssertAction ReportAssertFailure(const AssertEvent& event) noexcept;

[[nodiscard]] const char* DiagnosticsVersionTag() noexcept;

namespace detail {

inline void HandleAssert(AssertTier tier, bool condition, const char* expr, const char* file, uint32_t line,
                         const char* message) noexcept {
    if (condition) {
        return;
    }
    AssertEvent event{};
    event.tier = tier;
    event.errorCode = ErrorCode::InternalError;
    event.expression = expr;
    event.file = file;
    event.line = line;
    event.message = message;
    event.redacted = false;
    (void)ReportAssertFailure(event);
}

inline void HandleAssertShipping(bool condition) noexcept {
    if (condition) {
        return;
    }
    AssertEvent event{};
    event.tier = AssertTier::Assert;
    event.errorCode = ErrorCode::InternalError;
    event.expression = nullptr;
    event.file = nullptr;
    event.line = 0;
    event.message = nullptr;
    event.redacted = true;
    (void)ReportAssertFailure(event);
}

[[nodiscard]] inline ErrorCode HandleVerify(bool condition, ErrorCode errCode, const char* expr, const char* file,
                                            uint32_t line, const char* message) noexcept {
    if (condition) {
        return ErrorCode::Ok;
    }
    const ErrorCode effectiveCode = (errCode == ErrorCode::Ok) ? ErrorCode::InternalError : errCode;
    AssertEvent event{};
    event.tier = AssertTier::Verify;
    event.errorCode = effectiveCode;
    event.expression = expr;
    event.file = file;
    event.line = line;
    event.message = message;
    event.redacted = false;
    (void)ReportAssertFailure(event);
    return effectiveCode;
}

[[nodiscard]] inline ErrorCode HandleVerifyShipping(bool condition, ErrorCode errCode) noexcept {
    if (condition) {
        return ErrorCode::Ok;
    }
    const ErrorCode effectiveCode = (errCode == ErrorCode::Ok) ? ErrorCode::InternalError : errCode;
    AssertEvent event{};
    event.tier = AssertTier::Verify;
    event.errorCode = effectiveCode;
    event.expression = nullptr;
    event.file = nullptr;
    event.line = 0;
    event.message = nullptr;
    event.redacted = true;
    (void)ReportAssertFailure(event);
    return effectiveCode;
}

[[nodiscard]] constexpr ErrorCode PassThroughVerify(ErrorCode code) noexcept { return code; }

} // namespace detail

} // namespace nova::diag

#if NOVA_DIAG_IS_DEBUG
#    define NOVA_DEBUG_ASSERT(expr, msg)                                                                               \
        (static_cast<bool>(expr)                                                                                       \
                 ? ((void)0)                                                                                           \
                 : ::nova::diag::detail::HandleAssert(::nova::diag::AssertTier::DebugAssert, false, #expr, __FILE__,   \
                                                      static_cast<uint32_t>(__LINE__), (msg)))
#else
#    define NOVA_DEBUG_ASSERT(expr, msg) ((void)0)
#endif

#if NOVA_DIAG_IS_SHIPPING
#    define NOVA_ASSERT(expr, msg)                                                                                     \
        (static_cast<bool>(expr) ? ((void)0) : ::nova::diag::detail::HandleAssertShipping(false))
#    define NOVA_VERIFY(expr, errCode, msg)                                                                            \
        ::nova::diag::detail::PassThroughVerify(                                                                       \
                static_cast<bool>(expr) ? ::nova::ErrorCode::Ok                                                        \
                                        : ::nova::diag::detail::HandleVerifyShipping(false, (errCode)))
#else
#    define NOVA_ASSERT(expr, msg)                                                                                     \
        (static_cast<bool>(expr)                                                                                       \
                 ? ((void)0)                                                                                           \
                 : ::nova::diag::detail::HandleAssert(::nova::diag::AssertTier::Assert, false, #expr, __FILE__,        \
                                                      static_cast<uint32_t>(__LINE__), (msg)))
#    define NOVA_VERIFY(expr, errCode, msg)                                                                            \
        ::nova::diag::detail::PassThroughVerify(                                                                       \
                static_cast<bool>(expr) ? ::nova::ErrorCode::Ok                                                        \
                                        : ::nova::diag::detail::HandleVerify(false, (errCode), #expr, __FILE__,        \
                                                                             static_cast<uint32_t>(__LINE__), (msg)))
#endif

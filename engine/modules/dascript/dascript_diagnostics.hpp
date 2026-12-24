#pragma once

// Pure Foundation structured diagnostics and dev-only watch/inspection contracts
// for NovaEngine's daScript bridges (dascript_language, dascript_reload, script_bridge_das).
//
// ADR-0012 / CPP_STYLE.md guarantees:
// - Zero daScript headers, zero OS headers, zero STL, zero exceptions.
// - Standalone compilable with only Foundation include paths.
// - All dev watch/inspection types and entry points are strictly compiled out when
//   NOVA_SHIPPING=1 or NOVA_DIAG_SHIPPING=1 so zero symbols leak into Shipping builds.

#include <stddef.h>
#include <stdint.h>

#include <foundation.hpp>

#if !defined(NOVA_DASCRIPT_DEV_INSPECT)
#if (defined(NOVA_SHIPPING) && NOVA_SHIPPING) || (defined(NOVA_DIAG_SHIPPING) && NOVA_DIAG_SHIPPING)
#define NOVA_DASCRIPT_DEV_INSPECT 0
#else
#define NOVA_DASCRIPT_DEV_INSPECT 1
#endif
#endif

namespace nova::runtime2d {
class DasScriptHost2D;
}

namespace nova::reload {
class ReloadSession;
}

namespace nova::dascript {

// High-level failure classification for IDE/CLI/runtime error routing.
enum class DiagnosticCategory : uint8_t {
    None = 0u,
    InputValidation = 1u,
    Syntax = 2u,
    Compile = 3u,
    Policy = 4u,
    LinkSimulate = 5u,
    Binding = 6u,
    Schema = 7u,
    Migration = 8u,
    RuntimeException = 9u,
    RuntimeContract = 10u,
    Capacity = 11u,
    Internal = 12u,
};

[[nodiscard]] inline const char* DiagnosticCategoryName(DiagnosticCategory category) noexcept {
    switch (category) {
        case DiagnosticCategory::None: return "None";
        case DiagnosticCategory::InputValidation: return "InputValidation";
        case DiagnosticCategory::Syntax: return "Syntax";
        case DiagnosticCategory::Compile: return "Compile";
        case DiagnosticCategory::Policy: return "Policy";
        case DiagnosticCategory::LinkSimulate: return "LinkSimulate";
        case DiagnosticCategory::Binding: return "Binding";
        case DiagnosticCategory::Schema: return "Schema";
        case DiagnosticCategory::Migration: return "Migration";
        case DiagnosticCategory::RuntimeException: return "RuntimeException";
        case DiagnosticCategory::RuntimeContract: return "RuntimeContract";
        case DiagnosticCategory::Capacity: return "Capacity";
        case DiagnosticCategory::Internal: return "Internal";
    }
    return "Unknown";
}

// Self-contained structured diagnostic record copied at bridge boundaries.
// Owns its UTF-8 buffers so callers may inspect it safely after candidate disposal.
inline constexpr uint32_t kMaxValidDiagnosticLine = 0x7FFFFFFFu;
inline constexpr uint32_t kMaxValidDiagnosticColumn = 0x7FFFFFFFu;

struct StructuredScriptDiagnostic {
    ErrorCode code = ErrorCode::Ok;
    DiagnosticCategory category = DiagnosticCategory::None;
    uint32_t line = 0u;
    uint32_t column = 0u;
    uint32_t programId = 0u;
    uint64_t fieldId = 0u;
    uint64_t lastKnownGoodGeneration = 0u;
    uint64_t attemptedGeneration = 0u;
    char sourceFile[128]{};
    char message[320]{};

    [[nodiscard]] constexpr bool IsOk() const noexcept { return code == ErrorCode::Ok; }
    [[nodiscard]] constexpr bool HasLocation() const noexcept {
        return sourceFile[0] != '\0' && line != 0u && line <= kMaxValidDiagnosticLine;
    }
};

namespace detail {

[[nodiscard]] constexpr uint32_t SanitizeLine(uint32_t line) noexcept {
    return (line == 0u || line > kMaxValidDiagnosticLine) ? 0u : line;
}

[[nodiscard]] constexpr uint32_t SanitizeColumn(uint32_t sanitizedLine, uint32_t column) noexcept {
    return (sanitizedLine == 0u || column == 0u || column > kMaxValidDiagnosticColumn) ? 0u : column;
}

inline void SanitizeDiagnosticLocation(uint32_t& line, uint32_t& column) noexcept {
    line = SanitizeLine(line);
    column = SanitizeColumn(line, column);
}

inline size_t AppendBounded(char* dst, size_t cap, size_t at, const char* src, size_t maxSrcLen,
                            bool singleLine = false) noexcept {
    if (dst == nullptr || cap == 0u) {
        return 0u;
    }
    if (at >= cap) {
        dst[cap - 1u] = '\0';
        return cap - 1u;
    }
    if (src == nullptr || maxSrcLen == 0u) {
        dst[at] = '\0';
        return at;
    }
    const size_t avail = (cap - 1u) - at;
    const size_t scanLimit = maxSrcLen < (avail + 1u) ? maxSrcLen : (avail + 1u);
    size_t srcLen = 0u;
    while (srcLen < scanLimit && src[srcLen] != '\0') {
        ++srcLen;
    }
    size_t copyLen = srcLen < avail ? srcLen : avail;
    if (copyLen < srcLen) {
        while (copyLen > 0u && (static_cast<unsigned char>(src[copyLen]) & 0xC0u) == 0x80u) {
            --copyLen;
        }
    }
    for (size_t i = 0u; i < copyLen; ++i) {
        char c = src[i];
        if (singleLine && (c == '\r' || c == '\n')) {
            c = ' ';
        }
        dst[at++] = c;
    }
    dst[at] = '\0';
    return at;
}

inline size_t AppendLiteral(char* dst, size_t cap, size_t at, const char* text) noexcept {
    if (dst == nullptr || cap == 0u) {
        return 0u;
    }
    if (at >= cap) {
        dst[cap - 1u] = '\0';
        return cap - 1u;
    }
    if (text == nullptr) {
        dst[at] = '\0';
        return at;
    }
    return AppendBounded(dst, cap, at, text, cap, false);
}

inline size_t AppendUint(char* dst, size_t cap, size_t at, uint64_t value) noexcept {
    if (dst == nullptr || cap == 0u) {
        return 0u;
    }
    if (at >= cap) {
        dst[cap - 1u] = '\0';
        return cap - 1u;
    }
    char digits[24]{};
    size_t count = 0u;
    do {
        digits[count++] = static_cast<char>('0' + (value % 10u));
        value /= 10u;
    } while (value != 0u);
    while (count > 0u && at + 1u < cap) {
        dst[at++] = digits[--count];
    }
    dst[at] = '\0';
    return at;
}

inline void CopyUtf8Bounded(char* dst, size_t cap, const char* src) noexcept {
    if (dst == nullptr || cap == 0u) {
        return;
    }
    if (src == nullptr) {
        dst[0] = '\0';
        return;
    }
    (void)AppendBounded(dst, cap, 0u, src, cap, false);
}

inline void CopyViewBounded(char* dst, size_t cap, StringView src) noexcept {
    if (dst == nullptr || cap == 0u) {
        return;
    }
    if (src.Data() == nullptr || src.Size() == 0u) {
        dst[0] = '\0';
        return;
    }
    (void)AppendBounded(dst, cap, 0u, src.Data(), src.Size(), false);
}

inline void SanitizeDiagnostic(StructuredScriptDiagnostic& diag) noexcept {
    SanitizeDiagnosticLocation(diag.line, diag.column);
    diag.sourceFile[sizeof(diag.sourceFile) - 1u] = '\0';
    diag.message[sizeof(diag.message) - 1u] = '\0';
}

inline bool ContainsAsciiInsensitive(const char* haystack, const char* needle) noexcept {
    if (haystack == nullptr || needle == nullptr || needle[0] == '\0') {
        return false;
    }
    for (size_t i = 0u; haystack[i] != '\0'; ++i) {
        size_t j = 0u;
        while (needle[j] != '\0' && haystack[i + j] != '\0') {
            unsigned char a = static_cast<unsigned char>(haystack[i + j]);
            unsigned char b = static_cast<unsigned char>(needle[j]);
            if (a >= 'A' && a <= 'Z') {
                a = static_cast<unsigned char>(a - 'A' + 'a');
            }
            if (b >= 'A' && b <= 'Z') {
                b = static_cast<unsigned char>(b - 'A' + 'a');
            }
            if (a != b) {
                break;
            }
            ++j;
        }
        if (needle[j] == '\0') {
            return true;
        }
    }
    return false;
}

inline DiagnosticCategory ClassifyCompileMessage(const char* message) noexcept {
    if (ContainsAsciiInsensitive(message, "syntax error") ||
        ContainsAsciiInsensitive(message, "unexpected") ||
        ContainsAsciiInsensitive(message, "unterminated") ||
        ContainsAsciiInsensitive(message, "parse error")) {
        return DiagnosticCategory::Syntax;
    }
    return DiagnosticCategory::Compile;
}

} // namespace detail

// Formats a structured diagnostic as a single IDE/CLI-parseable line:
//   "<file>:<line>:<col> [<Category>] (lkg_gen=<G>): <message>"
// Returns bytes written excluding the NUL terminator.
[[nodiscard]] inline size_t FormatStructuredDiagnostic(const StructuredScriptDiagnostic& diag,
                                                       char* outBuf, size_t outCap) noexcept {
    if (outBuf == nullptr || outCap == 0u) {
        return 0u;
    }
    outBuf[0] = '\0';
    size_t at = 0u;
    const uint32_t safeLine = detail::SanitizeLine(diag.line);
    const uint32_t safeColumn = detail::SanitizeColumn(safeLine, diag.column);
    if (diag.sourceFile[0] != '\0') {
        at = detail::AppendBounded(outBuf, outCap, at, diag.sourceFile, sizeof(diag.sourceFile), true);
        if (safeLine != 0u) {
            at = detail::AppendLiteral(outBuf, outCap, at, ":");
            at = detail::AppendUint(outBuf, outCap, at, safeLine);
            if (safeColumn != 0u) {
                at = detail::AppendLiteral(outBuf, outCap, at, ":");
                at = detail::AppendUint(outBuf, outCap, at, safeColumn);
            }
        }
        at = detail::AppendLiteral(outBuf, outCap, at, " ");
    }
    at = detail::AppendLiteral(outBuf, outCap, at, "[");
    at = detail::AppendLiteral(outBuf, outCap, at, DiagnosticCategoryName(diag.category));
    at = detail::AppendLiteral(outBuf, outCap, at, "] (lkg_gen=");
    at = detail::AppendUint(outBuf, outCap, at, diag.lastKnownGoodGeneration);
    if (diag.fieldId != 0u) {
        at = detail::AppendLiteral(outBuf, outCap, at, ", field=");
        at = detail::AppendUint(outBuf, outCap, at, diag.fieldId);
    }
    at = detail::AppendLiteral(outBuf, outCap, at, "): ");
    if (diag.message[0] != '\0') {
        at = detail::AppendBounded(outBuf, outCap, at, diag.message, sizeof(diag.message), true);
    } else {
        at = detail::AppendLiteral(outBuf, outCap, at, diag.IsOk() ? "ok" : "error");
    }
    return at;
}

// Structured diagnostic queries (always available in Dev and Shipping builds).
// Defined in engine/runtime_2d/script_bridge_das.cpp.
[[nodiscard]] bool QueryHostDiagnostic(const nova::runtime2d::DasScriptHost2D& host,
                                       StructuredScriptDiagnostic& out) noexcept;
// Defined in engine/modules/dascript/reload/dascript_reload.cpp.
[[nodiscard]] bool QueryReloadSessionDiagnostic(const nova::reload::ReloadSession& session,
                                                StructuredScriptDiagnostic& out) noexcept;

#if NOVA_DASCRIPT_DEV_INSPECT

inline constexpr uint32_t kMaxDevBoundFields = 64u;
inline constexpr uint32_t kMaxDevErrorHistory = 16u;

enum class DevFieldValueKind : uint8_t {
    Int64 = 0u,
    Float64 = 1u,
    Bool = 2u,
};

struct DevBoundFieldInfo {
    uint64_t stableFieldId = 0u;
    uint64_t exactTypeGuid = 0u;
    int64_t intValue = 0;
    int64_t defaultIntValue = 0;
    double floatValue = 0.0;
    double defaultFloatValue = 0.0;
    uint32_t flags = 0u;
    DevFieldValueKind valueKind = DevFieldValueKind::Int64;
    bool hasLiveValue = false;
    bool readOnly = false;
};

enum class DevWatchEventKind : uint8_t {
    Load = 1u,
    ReloadPrepared = 2u,
    ReloadCommitted = 3u,
    ReloadRejected = 4u,
    ReloadCanceled = 5u,
    StepCompleted = 6u,
    StepFailed = 7u,
    RuntimeError = 8u,
};

struct DevWatchEvent {
    DevWatchEventKind kind = DevWatchEventKind::Load;
    uint32_t programId = 0u;
    uint64_t generation = 0u;
    uint64_t durationNs = 0u;
    uint32_t preservedFields = 0u;
    uint32_t addedFields = 0u;
    uint32_t droppedFields = 0u;
    StructuredScriptDiagnostic diagnostic{};
};

using DevWatchCallback = void (*)(void* userData, const DevWatchEvent& event) noexcept;
using DevMonotonicClockFn = uint64_t (*)(void* userData) noexcept;

struct DevScriptInspectSnapshot {
    uint32_t programId = 0u;
    uint32_t currentVersion = 0u;
    uint64_t activeGeneration = 0u;
    uint64_t boundTypeGuid = 0u;
    char activeSourceFile[128]{};

    uint64_t lastReloadDurationNs = 0u;
    uint64_t lastReloadGeneration = 0u;
    uint32_t reloadSuccessCount = 0u;
    uint32_t reloadFailureCount = 0u;
    uint32_t lastPreservedFieldCount = 0u;
    uint32_t lastAddedFieldCount = 0u;
    uint32_t lastDroppedFieldCount = 0u;

    uint64_t stepCount = 0u;
    uint64_t lastStepDurationNs = 0u;
    uint64_t maxStepDurationNs = 0u;
    uint64_t totalStepDurationNs = 0u;

    uint32_t errorHistoryCount = 0u;
    uint32_t totalErrorCount = 0u;

    uint32_t boundFieldCount = 0u;
    DevBoundFieldInfo boundFields[kMaxDevBoundFields]{};
};

// Dev-only inspection & watch hooks for DasScriptHost2D (script_bridge_das.cpp).
// Completely compiled out under NOVA_SHIPPING=1 / NOVA_DIAG_SHIPPING=1.
[[nodiscard]] bool InspectHostDevSnapshot(const nova::runtime2d::DasScriptHost2D& host,
                                          DevScriptInspectSnapshot& out) noexcept;
[[nodiscard]] bool QueryHostDevErrorHistory(const nova::runtime2d::DasScriptHost2D& host,
                                            Span<StructuredScriptDiagnostic> outEntries,
                                            uint32_t& outCount) noexcept;
void ResetHostDevErrorHistory(const nova::runtime2d::DasScriptHost2D& host) noexcept;
[[nodiscard]] bool RegisterHostDevWatch(const nova::runtime2d::DasScriptHost2D& host,
                                        DevWatchCallback callback, void* userData) noexcept;
void UnregisterHostDevWatch(const nova::runtime2d::DasScriptHost2D& host) noexcept;
[[nodiscard]] bool SetHostDevClock(const nova::runtime2d::DasScriptHost2D& host,
                                   DevMonotonicClockFn clockFn, void* userData) noexcept;

// Dev-only inspection & watch hooks for ReloadSession daScript programs (dascript_reload.cpp).
// Completely compiled out under NOVA_SHIPPING=1 / NOVA_DIAG_SHIPPING=1.
[[nodiscard]] bool InspectReloadDevSnapshot(const nova::reload::ReloadSession& session,
                                            uint32_t programId,
                                            DevScriptInspectSnapshot& out) noexcept;
[[nodiscard]] bool QueryReloadDevErrorHistory(const nova::reload::ReloadSession& session,
                                              Span<StructuredScriptDiagnostic> outEntries,
                                              uint32_t& outCount) noexcept;
void ResetReloadDevErrorHistory(const nova::reload::ReloadSession& session) noexcept;
[[nodiscard]] bool RegisterReloadDevWatch(const nova::reload::ReloadSession& session,
                                          DevWatchCallback callback, void* userData) noexcept;
void UnregisterReloadDevWatch(const nova::reload::ReloadSession& session) noexcept;
[[nodiscard]] bool SetReloadDevClock(const nova::reload::ReloadSession& session,
                                     DevMonotonicClockFn clockFn, void* userData) noexcept;

#endif // NOVA_DASCRIPT_DEV_INSPECT

} // namespace nova::dascript

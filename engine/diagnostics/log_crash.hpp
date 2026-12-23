#pragma once

#include <stddef.h>
#include <stdint.h>
#include <atomic>

#include "diag_profile.hpp"
#include "sequence/error.hpp"
#include "sequence/optional.hpp"
#include "sequence/span.hpp"
#include "text/string_view.hpp"

namespace nova::diag {

enum class LogLevel : uint8_t {
    Trace = 0,
    Debug = 1,
    Info = 2,
    Warn = 3,
    Error = 4,
    Fatal = 5,
};

[[nodiscard]] const char* LogLevelName(LogLevel level) noexcept;

struct RedactionStats {
    uint32_t tokensRedacted = 0;
    uint32_t passwordsRedacted = 0;
    uint32_t paymentsRedacted = 0;
    uint32_t chatsRedacted = 0;
    uint32_t pathsRedacted = 0;
    uint32_t sensitiveFieldsRedacted = 0;

    [[nodiscard]] constexpr uint32_t Total() const noexcept {
        return tokensRedacted + passwordsRedacted + paymentsRedacted + chatsRedacted + pathsRedacted +
               sensitiveFieldsRedacted;
    }
};

// Zero-allocation, async-signal-safe deterministic redaction filter (DIAG-05).
// Strips auth tokens (Bearer ..., token=...), passwords (password=..., passwd=...),
// payment credentials (card=..., cvv=...), player chat payloads (chat=...),
// and personal local paths (C:\Users\..., /Users/..., /home/...).
// Returns bytes written (excluding NUL terminator). Always NUL-terminates when outCapacity > 0.
[[nodiscard]] size_t RedactText(StringView input, char* outBuf, size_t outCapacity,
                                RedactionStats* outStats = nullptr) noexcept;

[[nodiscard]] bool IsSensitiveFieldKey(StringView key) noexcept;

struct LogField {
    StringView key{};
    StringView value{};
    bool sensitive = false;
};

struct RateLimitConfig {
    uint64_t windowMs = 1000;
    uint32_t maxDuplicatesPerWindow = 3;
};

struct LogRecord {
    LogLevel level = LogLevel::Info;
    ErrorCode errorCode = ErrorCode::Ok;
    uint64_t timestampMs = 0;
    uint64_t frameId = 0;
    uint64_t simTick = 0;
    uint64_t worldKey = 0;
    uint32_t suppressedSinceLastEmit = 0;
    char category[32]{};
    char localizationKey[48]{};
    char redactedMessage[256]{};
    char serializedLine[512]{};
};

// Invoked after the logger lock is released with a value-copied, already-redacted LogRecord.
using LogSinkFn = void (*)(void* userData, const LogRecord& record) noexcept;

#if !NOVA_DIAG_IS_SHIPPING
// Development/Debug Web dev-console sink (writes redacted records to stderr / console on Emscripten).
// Completely compiled out in Shipping builds.
void WebDevConsoleLogSink(void* userData, const LogRecord& record) noexcept;
#endif

// Fixed-storage structured logger with deterministic duplicate-message rate limiting
// and mandatory privacy redaction (DIAG-05). Zero dynamic allocation during Log().
class StructuredLogger {
public:
    static constexpr size_t kMaxRecords = 32;
    static constexpr size_t kRateLimitSlots = 32;

    StructuredLogger() noexcept = default;
    StructuredLogger(const StructuredLogger&) = delete;
    StructuredLogger& operator=(const StructuredLogger&) = delete;
    StructuredLogger(StructuredLogger&&) = delete;
    StructuredLogger& operator=(StructuredLogger&&) = delete;

    void Reset() noexcept;
    void ConfigureRateLimit(const RateLimitConfig& config) noexcept;
    [[nodiscard]] RateLimitConfig GetRateLimitConfig() const noexcept;

    // Optional observer sink invoked outside the internal lock for each emitted (non-suppressed) record.
    void SetSink(LogSinkFn sink, void* userData) noexcept;
    // Controls the built-in Web dev-console sink (Debug/Development only; always disabled/stripped in Shipping).
    void SetWebConsoleSinkEnabled(bool enabled) noexcept;
    [[nodiscard]] bool IsWebConsoleSinkEnabled() const noexcept;

    // Returns true if emitted, false if rate-limited/suppressed.
    // timestampMs MUST be monotonic milliseconds (NOT derived from simTick * 16).
    bool Log(LogLevel level, StringView category, ErrorCode errorCode, StringView localizationKey,
             StringView msgTemplate, Span<const LogField> fields, uint64_t timestampMs, uint64_t frameId = 0,
             uint64_t simTick = 0, uint64_t worldKey = 0) noexcept;

    [[nodiscard]] size_t RecordCount() const noexcept;
    // Thread-safe snapshot copy by value (never returns an unlocked pointer into internal ring storage).
    [[nodiscard]] Optional<LogRecord> RecordAt(size_t index) const noexcept;
    [[nodiscard]] bool CopyRecordAt(size_t index, LogRecord& outRecord) const noexcept;
    [[nodiscard]] uint64_t TotalEmitted() const noexcept;
    [[nodiscard]] uint64_t TotalSuppressedDuplicates() const noexcept;
    [[nodiscard]] uint64_t OverwrittenRecordCount() const noexcept;
    [[nodiscard]] RedactionStats CumulativeRedactions() const noexcept;

private:
    struct RateLimitEntry {
        uint64_t keyHash = 0;
        uint64_t windowStartMs = 0;
        uint32_t emittedInWindow = 0;
        uint32_t suppressedSinceEmit = 0;
        bool used = false;
    };

    mutable std::atomic<uint32_t> m_lock{0};
    RateLimitConfig m_rateLimit{};
    RateLimitEntry m_rateSlots[kRateLimitSlots]{};
    size_t m_rateNextEvict = 0;
    LogRecord m_records[kMaxRecords]{};
    size_t m_recordHead = 0;
    size_t m_recordCount = 0;
    uint64_t m_totalEmitted = 0;
    uint64_t m_totalSuppressedDuplicates = 0;
    uint64_t m_overwrittenRecords = 0;
    RedactionStats m_redactions{};
    LogSinkFn m_sink = nullptr;
    void* m_sinkUserData = nullptr;
#if !NOVA_DIAG_IS_SHIPPING
#    if defined(__EMSCRIPTEN__)
    bool m_webConsoleSinkEnabled = true;
#    else
    bool m_webConsoleSinkEnabled = false;
#    endif
#endif
};

struct FailureCaptureInput {
    ErrorCode errorCode = ErrorCode::InternalError;
    int32_t signalOrExceptionCode = 0;
    uint64_t frameId = 0;
    uint64_t simTick = 0;
    uint64_t worldKey = 0;
    uint64_t memoryHighWaterBytes = 0;
    uint64_t diagnosticsSelfBytes = 0;
    StringView buildId{};
    StringView rawMessage{};
    // False means no current, validated global sample. The peak may be historical.
    bool memoryTrusted = false;
};

// Pre-allocated fixed-size signal-safe failure capture buffer (DIAG-05).
// Uses ONLY atomic state transitions and fixed inline storage: ZERO malloc,
// ZERO locks, ZERO snprintf/stdio inside CaptureSignalSafe().
// Latches the FIRST error code and redacts all sensitive tokens/paths before
// writing serializedSummary.
class FailureCaptureBuffer {
public:
    static constexpr size_t kBuildIdCapacity = 64;
    static constexpr size_t kRedactedMessageCapacity = 512;
    static constexpr size_t kSerializedSummaryCapacity = 1536;

    FailureCaptureBuffer() noexcept = default;

    void Reset() noexcept;

    // Async-signal-safe capture. Returns true if this call latched the first failure;
    // subsequent calls do not overwrite the first failure and return false while
    // atomically incrementing SubsequentAttemptCount().
    bool CaptureSignalSafe(const FailureCaptureInput& input) noexcept;

    [[nodiscard]] bool HasCapturedFailure() const noexcept {
        return m_state.load(std::memory_order_acquire) == 2u;
    }
    [[nodiscard]] ErrorCode FirstErrorCode() const noexcept {
        return HasCapturedFailure() ? m_firstErrorCode : ErrorCode::Ok;
    }
    [[nodiscard]] int32_t SignalOrExceptionCode() const noexcept {
        return HasCapturedFailure() ? m_signalOrExceptionCode : 0;
    }
    [[nodiscard]] uint64_t FrameId() const noexcept { return HasCapturedFailure() ? m_frameId : 0u; }
    [[nodiscard]] uint64_t SimTick() const noexcept { return HasCapturedFailure() ? m_simTick : 0u; }
    [[nodiscard]] uint64_t WorldKey() const noexcept { return HasCapturedFailure() ? m_worldKey : 0u; }
    [[nodiscard]] uint64_t MemoryHighWaterBytes() const noexcept {
        return HasCapturedFailure() ? m_memoryHighWaterBytes : 0u;
    }
    [[nodiscard]] bool MemoryTrusted() const noexcept { return HasCapturedFailure() && m_memoryTrusted; }
    [[nodiscard]] uint64_t DiagnosticsSelfBytes() const noexcept {
        return HasCapturedFailure() ? m_diagnosticsSelfBytes : 0u;
    }
    [[nodiscard]] uint64_t SubsequentAttemptCount() const noexcept {
        return m_subsequentAttempts.load(std::memory_order_acquire);
    }
    [[nodiscard]] RedactionStats LastRedactionStats() const noexcept {
        return HasCapturedFailure() ? m_redactionStats : RedactionStats{};
    }
    [[nodiscard]] StringView BuildId() const noexcept {
        return HasCapturedFailure() ? StringView(m_buildId) : StringView();
    }
    [[nodiscard]] StringView RedactedMessage() const noexcept {
        return HasCapturedFailure() ? StringView(m_redactedMessage) : StringView();
    }
    [[nodiscard]] StringView SerializedSummary() const noexcept {
        return HasCapturedFailure() ? StringView(m_serializedSummary, m_serializedLength) : StringView();
    }

private:
    // 0 = Empty, 1 = Capturing, 2 = Ready
    std::atomic<uint32_t> m_state{0};
    std::atomic<uint64_t> m_subsequentAttempts{0};
    ErrorCode m_firstErrorCode = ErrorCode::Ok;
    int32_t m_signalOrExceptionCode = 0;
    uint64_t m_frameId = 0;
    uint64_t m_simTick = 0;
    uint64_t m_worldKey = 0;
    uint64_t m_memoryHighWaterBytes = 0;
    bool m_memoryTrusted = false;
    uint64_t m_diagnosticsSelfBytes = 0;
    RedactionStats m_redactionStats{};
    char m_buildId[kBuildIdCapacity]{};
    char m_redactedMessage[kRedactedMessageCapacity]{};
    char m_serializedSummary[kSerializedSummaryCapacity]{};
    size_t m_serializedLength = 0;
};

// Residual crash_marker state machine (DIAG-05, docs/diagnostics.md §4).
// Explicitly distinguishes ConfirmedCrash, OsMemoryTermination, UserClosed,
// and UnknownInterrupt; NEVER misattributes a residual marker alone to OOM or crash.
enum class CrashMarkerOutcome : uint8_t {
    CleanSession = 0,
    ConfirmedCrash = 1,
    OsMemoryTermination = 2,
    UserClosed = 3,
    UnknownInterrupt = 4,
};

[[nodiscard]] const char* CrashMarkerOutcomeName(CrashMarkerOutcome outcome) noexcept;

struct CrashMarkerRecord {
    static constexpr uint32_t kMagic = 0x4E434D4Bu; // "NCMK"
    static constexpr uint32_t kVersion = 1u;

    uint32_t magic = 0;
    uint32_t version = 0;
    uint64_t sessionId = 0;
    char buildId[64]{};
    uint8_t active = 0;
    uint8_t cleanShutdown = 0;
    uint8_t confirmedCrashFlag = 0;
    uint8_t userCloseSignalFlag = 0;
    ErrorCode firstErrorCode = ErrorCode::Ok;
    uint64_t lastTick = 0;
    uint64_t checksum = 0;
};

struct PlatformExitEvidence {
    bool hasNativeCrashReport = false;
    bool hasWasmTrap = false;
    bool osReportedOomKill = false;
    bool userInitiatedClose = false;
};

enum class CrashMarkerIntegrityStatus : uint8_t {
    Valid = 0,
    InvalidMagic = 1,
    UnsupportedVersion = 2,
    InvalidSessionId = 3,
    InvalidBuildId = 4,
    InvalidFlags = 5,
    ChecksumMismatch = 6,
};

[[nodiscard]] const char* CrashMarkerIntegrityStatusName(CrashMarkerIntegrityStatus status) noexcept;

class CrashMarkerStateMachine {
public:
    // Validates sessionId != 0 and buildId (1..63 bytes, no NUL/CR/LF, never truncated).
    // On failure, zeros `record` (VerifyIntegrity == false) and returns ErrorCode::InvalidArgument.
    [[nodiscard]] static ErrorCode TryBeginSession(CrashMarkerRecord& record, uint64_t sessionId,
                                                   StringView buildId) noexcept;
    // Compatibility wrapper over TryBeginSession (invalid inputs leave record zeroed/invalid).
    static void BeginSession(CrashMarkerRecord& record, uint64_t sessionId, StringView buildId) noexcept;
    static void MarkConfirmedCrash(CrashMarkerRecord& record, ErrorCode firstError, uint64_t tick) noexcept;
    static void MarkUserCloseRequested(CrashMarkerRecord& record, uint64_t tick) noexcept;
    static void EndSessionCleanly(CrashMarkerRecord& record, uint64_t tick) noexcept;
    [[nodiscard]] static uint64_t ComputeChecksum(const CrashMarkerRecord& record) noexcept;
    [[nodiscard]] static CrashMarkerIntegrityStatus InspectIntegrity(const CrashMarkerRecord& record) noexcept;
    [[nodiscard]] static bool VerifyIntegrity(const CrashMarkerRecord& record) noexcept;
    [[nodiscard]] static CrashMarkerOutcome ClassifyResidualMarker(const CrashMarkerRecord& previous,
                                                                   const PlatformExitEvidence& evidence) noexcept;
};

} // namespace nova::diag

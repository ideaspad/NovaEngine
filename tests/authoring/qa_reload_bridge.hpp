#pragma once

#include <atomic>
#include <stddef.h>
#include <stdint.h>
#include <type_traits>

#include <foundation.hpp>

namespace nova::qa {

inline constexpr size_t kMaxQaScriptBytes = 4096u;
inline constexpr size_t kMaxQaVirtualPathBytes = 127u;
inline constexpr size_t kMaxQaDiagnosticBytes = 383u;
inline constexpr uint64_t kExpectedQaReloadVersionAfterGood = 2u;
inline constexpr uint32_t kDefaultMaxOomProbes = 256u;

enum class QaScriptStatus : uint8_t {
    Ok = 0,
    NullPointer = 1,
    Empty = 2,
    Oversized = 3,
    EmbeddedNul = 4,
    InvalidPath = 5,
};

struct QaReloadResult {
    bool ok = false;
    int64_t scoreBeforeReload = 0;
    int64_t scoreAfterMigrate = 0;
    int64_t comboDefault = 0;
    int64_t scoreAfterGoodHit = 0;
    uint32_t preservedFields = 0u;
    uint32_t addedFields = 0u;
    bool badBatchRolledBack = false;
    uint64_t versionAfterBad = 0u;
    int64_t scoreAfterPostRollbackHit = 0;
};

struct QaReloadSnapshot {
    uint64_t version = 0u;
    uint64_t bundleDigest = 0u;
    uint64_t sessionGeneration = 0u;
    int64_t score = 0;
    int64_t combo = 0;
    bool valid = false;

    [[nodiscard]] constexpr bool operator==(const QaReloadSnapshot& other) const noexcept = default;
};

struct QaReloadDiagnostic {
    uint64_t attemptGeneration = 0u;
    uint64_t programVersion = 0u;
    uint64_t bundleDigest = 0u;
    uint32_t line = 0u;
    uint32_t column = 0u;
    ErrorCode code = ErrorCode::Ok;
    QaScriptStatus scriptStatus = QaScriptStatus::Ok;
    bool stale = false;
    char file[kMaxQaVirtualPathBytes + 1u]{};
    char message[kMaxQaDiagnosticBytes + 1u]{};
};

struct QaOomRollbackReport {
    bool ok = false;
    bool invalidAllocatorRejected = false;
    uint32_t baselineAllocations = 0u;
    uint32_t probesRun = 0u;
    uint32_t oomEarlyFailures = 0u;
    uint32_t oomBadBatchPreserved = 0u;
    uint32_t invalidPartialSuccesses = 0u;
    uint64_t totalLeaks = 0u;
    uint32_t firstFailStep = 0u;
};

struct QaReloadAuditResult {
    QaReloadResult flow{};
    QaOomRollbackReport oom{};
    bool bridgeGuardOk = false;
    bool ok = false;
};

[[nodiscard]] bool RunReloadPurityCheck(AllocatorContext alloc) noexcept;
[[nodiscard]] QaReloadResult RunReloadQa02Flow(AllocatorContext alloc) noexcept;

[[nodiscard]] inline constexpr const char* QaScriptStatusName(QaScriptStatus status) noexcept {
    switch (status) {
        case QaScriptStatus::Ok:
            return "ok";
        case QaScriptStatus::NullPointer:
            return "null_pointer";
        case QaScriptStatus::Empty:
            return "empty_script";
        case QaScriptStatus::Oversized:
            return "oversized_script";
        case QaScriptStatus::EmbeddedNul:
            return "embedded_nul";
        case QaScriptStatus::InvalidPath:
            return "invalid_path";
        default:
            return "unknown";
    }
}

[[nodiscard]] inline constexpr bool IsBoundedNulTerminated(const char* buffer, size_t capacity) noexcept {
    if (buffer == nullptr || capacity == 0u) {
        return false;
    }
    for (size_t i = 0u; i < capacity; ++i) {
        if (buffer[i] == '\0') {
            return true;
        }
    }
    return false;
}

[[nodiscard]] inline constexpr bool BoundedCopyNul(char* dst, size_t dstCap, StringView src, size_t& outWritten,
                                                   bool rejectEmbeddedNul = true) noexcept {
    outWritten = 0u;
    if (dst == nullptr || dstCap == 0u) {
        return false;
    }
    for (size_t i = 0u; i < dstCap; ++i) {
        dst[i] = '\0';
    }
    if (src.Size() > 0u && src.Data() == nullptr) {
        return false;
    }
    if (src.Size() >= dstCap) {
        return false;
    }
    if (rejectEmbeddedNul) {
        for (size_t i = 0u; i < src.Size(); ++i) {
            if (src[i] == '\0') {
                return false;
            }
        }
    }
    for (size_t i = 0u; i < src.Size(); ++i) {
        dst[i] = src[i];
    }
    dst[src.Size()] = '\0';
    outWritten = src.Size();
    return true;
}

[[nodiscard]] inline constexpr QaScriptStatus ValidateQaScriptText(const char* text, size_t length,
                                                                   size_t maxBytes = kMaxQaScriptBytes) noexcept {
    if (text == nullptr) {
        return QaScriptStatus::NullPointer;
    }
    if (length == 0u) {
        return QaScriptStatus::Empty;
    }
    if (length > maxBytes) {
        return QaScriptStatus::Oversized;
    }
    for (size_t i = 0u; i < length; ++i) {
        if (text[i] == '\0') {
            return QaScriptStatus::EmbeddedNul;
        }
    }
    return QaScriptStatus::Ok;
}

// Bounded C-string validation: never reads past maxBytes + 1 bytes on oversized input.
[[nodiscard]] inline constexpr QaScriptStatus ValidateQaScriptCString(const char* text,
                                                                      size_t maxBytes = kMaxQaScriptBytes) noexcept {
    if (text == nullptr) {
        return QaScriptStatus::NullPointer;
    }
    size_t len = 0u;
    while (len <= maxBytes && text[len] != '\0') {
        ++len;
    }
    if (len == 0u) {
        return QaScriptStatus::Empty;
    }
    if (len > maxBytes) {
        return QaScriptStatus::Oversized;
    }
    return QaScriptStatus::Ok;
}

[[nodiscard]] inline constexpr StringView BoundedScriptView(const char* text,
                                                            size_t maxBytes = kMaxQaScriptBytes) noexcept {
    if (text == nullptr) {
        return StringView{};
    }
    size_t len = 0u;
    while (len <= maxBytes && text[len] != '\0') {
        ++len;
    }
    return StringView(text, len);
}

[[nodiscard]] inline constexpr QaScriptStatus ValidateQaScriptView(StringView text,
                                                                   size_t maxBytes = kMaxQaScriptBytes) noexcept {
    return ValidateQaScriptText(text.Data(), text.Size(), maxBytes);
}

[[nodiscard]] inline constexpr QaScriptStatus ValidateQaVirtualPath(StringView virtualPath) noexcept {
    if (virtualPath.Data() == nullptr) {
        return QaScriptStatus::InvalidPath;
    }
    const size_t n = virtualPath.Size();
    if (n == 0u || n > kMaxQaVirtualPathBytes) {
        return QaScriptStatus::InvalidPath;
    }
    for (size_t i = 0u; i < n; ++i) {
        const unsigned char c = static_cast<unsigned char>(virtualPath[i]);
        if (c < 0x20u || c == 0x7Fu || c == '\\') {
            return QaScriptStatus::InvalidPath;
        }
        if (c == '.' && i + 1u < n && virtualPath[i + 1u] == '.') {
            const bool startBoundary = (i == 0u || virtualPath[i - 1u] == '/');
            const bool endBoundary = (i + 2u == n || virtualPath[i + 2u] == '/');
            if (startBoundary && endBoundary) {
                return QaScriptStatus::InvalidPath;
            }
        }
    }
    return QaScriptStatus::Ok;
}

[[nodiscard]] inline constexpr QaScriptStatus ValidateQaPatchEntry(StringView virtualPath, StringView content,
                                                                   size_t maxBytes = kMaxQaScriptBytes) noexcept {
    const QaScriptStatus pathStatus = ValidateQaVirtualPath(virtualPath);
    if (pathStatus != QaScriptStatus::Ok) {
        return pathStatus;
    }
    return ValidateQaScriptView(content, maxBytes);
}

inline constexpr void ClearQaReloadDiagnostic(QaReloadDiagnostic& diag) noexcept {
    diag.attemptGeneration = 0u;
    diag.programVersion = 0u;
    diag.bundleDigest = 0u;
    diag.line = 0u;
    diag.column = 0u;
    diag.code = ErrorCode::Ok;
    diag.scriptStatus = QaScriptStatus::Ok;
    diag.stale = false;
    for (size_t i = 0u; i < sizeof(diag.file); ++i) {
        diag.file[i] = '\0';
    }
    for (size_t i = 0u; i < sizeof(diag.message); ++i) {
        diag.message[i] = '\0';
    }
}

inline constexpr void MarkQaReloadDiagnosticStale(QaReloadDiagnostic& diag) noexcept {
    diag.stale = true;
}

[[nodiscard]] inline constexpr bool RecordQaReloadDiagnostic(QaReloadDiagnostic& diag, uint64_t attemptGeneration,
                                                             uint64_t programVersion, uint64_t bundleDigest,
                                                             ErrorCode code, QaScriptStatus scriptStatus,
                                                             StringView file, uint32_t line, uint32_t column,
                                                             StringView message) noexcept {
    ClearQaReloadDiagnostic(diag);
    diag.attemptGeneration = attemptGeneration;
    diag.programVersion = programVersion;
    diag.bundleDigest = bundleDigest;
    diag.line = line;
    diag.column = column;
    diag.code = code;
    diag.scriptStatus = scriptStatus;
    diag.stale = false;

    size_t fileWritten = 0u;
    size_t msgWritten = 0u;
    const bool fileOk = (file.Data() == nullptr && file.Size() == 0u) ||
                        BoundedCopyNul(diag.file, sizeof(diag.file), file, fileWritten, true);
    const bool msgOk = (message.Data() == nullptr && message.Size() == 0u) ||
                       BoundedCopyNul(diag.message, sizeof(diag.message), message, msgWritten, true);
    return fileOk && msgOk;
}

[[nodiscard]] inline constexpr bool IsQaDiagnosticFresh(const QaReloadDiagnostic& diag,
                                                        uint64_t expectedAttemptGeneration,
                                                        uint64_t expectedProgramVersion,
                                                        uint64_t expectedBundleDigest) noexcept {
    if (diag.stale || expectedAttemptGeneration == 0u) {
        return false;
    }
    if (diag.attemptGeneration != expectedAttemptGeneration || diag.programVersion != expectedProgramVersion ||
        diag.bundleDigest != expectedBundleDigest) {
        return false;
    }
    if (!IsBoundedNulTerminated(diag.file, sizeof(diag.file)) ||
        !IsBoundedNulTerminated(diag.message, sizeof(diag.message))) {
        return false;
    }
    return diag.code != ErrorCode::Ok || diag.scriptStatus != QaScriptStatus::Ok;
}

[[nodiscard]] inline constexpr bool VerifyGoodReloadTransition(const QaReloadSnapshot& before,
                                                               const QaReloadSnapshot& after) noexcept {
    if (!before.valid || !after.valid) {
        return false;
    }
    if (after.version <= before.version) {
        return false;
    }
    if (after.sessionGeneration != before.sessionGeneration) {
        return false;
    }
    if (after.bundleDigest == 0u || after.bundleDigest == before.bundleDigest) {
        return false;
    }
    if (after.score != before.score) {
        return false;
    }
    return true;
}

[[nodiscard]] inline constexpr bool VerifyFailedReloadPreservation(const QaReloadSnapshot& before,
                                                                   const QaReloadSnapshot& after,
                                                                   uint64_t attemptedVersion) noexcept {
    if (!before.valid || !after.valid) {
        return false;
    }
    if (attemptedVersion <= before.version) {
        return false;
    }
    if (after.version != before.version || after.version == attemptedVersion) {
        return false;
    }
    return after == before;
}

[[nodiscard]] inline constexpr bool ValidateQaReloadResult(const QaReloadResult& r) noexcept {
    return r.ok && r.scoreBeforeReload == 10 && r.scoreAfterMigrate == r.scoreBeforeReload && r.comboDefault == 1 &&
           r.scoreAfterGoodHit == 30 && r.preservedFields >= 1u && r.addedFields == 1u && r.badBatchRolledBack &&
           r.versionAfterBad == kExpectedQaReloadVersionAfterGood && r.scoreAfterPostRollbackHit == 50;
}

// Header-only transactional guard for QA reload attempts: enforces script input
// bounds, monotonic version progression, stale diagnostic invalidation, and
// live snapshot preservation on every rejection/abort path.
class QaReloadBridgeGuard {
public:
    constexpr QaReloadBridgeGuard() noexcept = default;

    [[nodiscard]] constexpr bool Initialize(const QaReloadSnapshot& initial) noexcept {
        if (!initial.valid || initial.version == 0u || initial.bundleDigest == 0u) {
            return false;
        }
        m_live = initial;
        m_attemptGeneration = 0u;
        m_candidateVersion = 0u;
        m_inTransaction = false;
        ClearQaReloadDiagnostic(m_diagnostic);
        return true;
    }

    [[nodiscard]] constexpr bool BeginAttempt(StringView virtualPath, StringView scriptContent,
                                              uint64_t candidateVersion) noexcept {
        if (!m_live.valid || m_inTransaction) {
            return false;
        }
        MarkQaReloadDiagnosticStale(m_diagnostic);
        ++m_attemptGeneration;

        if (candidateVersion <= m_live.version) {
            (void)RecordQaReloadDiagnostic(m_diagnostic, m_attemptGeneration, m_live.version, m_live.bundleDigest,
                                           ErrorCode::VersionMismatch, QaScriptStatus::Ok, virtualPath, 1u, 1u,
                                           StringView("non-monotonic candidate version", 31u));
            return false;
        }

        const QaScriptStatus status = ValidateQaPatchEntry(virtualPath, scriptContent);
        if (status != QaScriptStatus::Ok) {
            const ErrorCode code = (status == QaScriptStatus::Oversized)     ? ErrorCode::QuotaExceeded
                                   : (status == QaScriptStatus::EmbeddedNul) ? ErrorCode::InvalidEncoding
                                                                             : ErrorCode::InvalidArgument;
            const StringView safeFile =
                (ValidateQaVirtualPath(virtualPath) == QaScriptStatus::Ok) ? virtualPath : StringView("<invalid>", 9u);
            const char* statusName = QaScriptStatusName(status);
            size_t statusLen = 0u;
            while (statusName[statusLen] != '\0') {
                ++statusLen;
            }
            (void)RecordQaReloadDiagnostic(m_diagnostic, m_attemptGeneration, m_live.version, m_live.bundleDigest, code,
                                           status, safeFile, 1u, 1u, StringView(statusName, statusLen));
            return false;
        }

        m_inTransaction = true;
        m_candidateVersion = candidateVersion;
        return true;
    }

    [[nodiscard]] constexpr bool CommitAttempt(const QaReloadSnapshot& candidate) noexcept {
        if (!m_inTransaction) {
            return false;
        }
        m_inTransaction = false;
        const uint64_t expectedVersion = m_candidateVersion;
        m_candidateVersion = 0u;

        if (candidate.version != expectedVersion || !VerifyGoodReloadTransition(m_live, candidate)) {
            (void)RecordQaReloadDiagnostic(m_diagnostic, m_attemptGeneration, m_live.version, m_live.bundleDigest,
                                           ErrorCode::InvalidState, QaScriptStatus::Ok, StringView("<commit>", 8u), 1u,
                                           1u, StringView("reload transition invariant violation", 37u));
            return false;
        }

        m_live = candidate;
        MarkQaReloadDiagnosticStale(m_diagnostic);
        return true;
    }

    constexpr void AbortAttempt(ErrorCode code, StringView file, uint32_t line, uint32_t column,
                                StringView message) noexcept {
        if (!m_inTransaction) {
            return;
        }
        m_inTransaction = false;
        m_candidateVersion = 0u;
        const StringView safeFile =
            (ValidateQaVirtualPath(file) == QaScriptStatus::Ok) ? file : StringView("<abort>", 7u);
        (void)RecordQaReloadDiagnostic(m_diagnostic, m_attemptGeneration, m_live.version, m_live.bundleDigest,
                                       code == ErrorCode::Ok ? ErrorCode::InvalidState : code, QaScriptStatus::Ok,
                                       safeFile, line, column, message);
    }

    [[nodiscard]] constexpr const QaReloadSnapshot& LiveSnapshot() const noexcept { return m_live; }
    [[nodiscard]] constexpr const QaReloadDiagnostic& LastDiagnostic() const noexcept { return m_diagnostic; }
    [[nodiscard]] constexpr uint64_t AttemptGeneration() const noexcept { return m_attemptGeneration; }
    [[nodiscard]] constexpr bool InTransaction() const noexcept { return m_inTransaction; }

    [[nodiscard]] constexpr bool HasFreshDiagnostic() const noexcept {
        return IsQaDiagnosticFresh(m_diagnostic, m_attemptGeneration, m_live.version, m_live.bundleDigest);
    }

private:
    QaReloadSnapshot m_live{};
    QaReloadDiagnostic m_diagnostic{};
    uint64_t m_attemptGeneration = 0u;
    uint64_t m_candidateVersion = 0u;
    bool m_inTransaction = false;
};

// Zero-STL bounded failing allocator for deterministic OOM rollback verification.
class QaFailingAllocator final : public IAllocator {
public:
    explicit QaFailingAllocator(uint32_t failFromAllocation = 0u, bool stickyFailure = true) noexcept
        : m_failFromAllocation(failFromAllocation), m_stickyFailure(stickyFailure) {}
    ~QaFailingAllocator() override = default;

    QaFailingAllocator(const QaFailingAllocator&) = delete;
    QaFailingAllocator& operator=(const QaFailingAllocator&) = delete;

    [[nodiscard]] uint64_t InstanceId() const noexcept override { return m_inner.InstanceId(); }
    [[nodiscard]] AllocatorContext Context() noexcept { return MakeAllocatorContext(*this); }

    [[nodiscard]] void* Allocate(size_t sizeBytes, size_t alignment) noexcept override {
        const uint64_t attempt = m_attempts.fetch_add(1u, std::memory_order_relaxed) + 1u;
        if (m_failFromAllocation != 0u) {
            const bool shouldFail = m_stickyFailure ? (attempt >= static_cast<uint64_t>(m_failFromAllocation))
                                                    : (attempt == static_cast<uint64_t>(m_failFromAllocation));
            if (shouldFail) {
                m_injectedFailures.fetch_add(1u, std::memory_order_relaxed);
                return nullptr;
            }
        }
        return m_inner.Allocate(sizeBytes, alignment);
    }

    [[nodiscard]] bool Deallocate(void* ptr, size_t sizeBytes, size_t alignment) noexcept override {
        return m_inner.Deallocate(ptr, sizeBytes, alignment);
    }

    [[nodiscard]] uint64_t Attempts() const noexcept { return m_attempts.load(std::memory_order_relaxed); }
    [[nodiscard]] uint64_t InjectedFailures() const noexcept {
        return m_injectedFailures.load(std::memory_order_relaxed);
    }
    [[nodiscard]] uint64_t TotalLeaks() const noexcept {
        return m_inner.ActiveCount() + m_inner.ActiveBytes() + m_inner.InvalidDeallocationCount() +
               m_inner.CrossContextDeallocationCount();
    }

private:
    HeapAllocator m_inner;
    uint32_t m_failFromAllocation = 0u;
    bool m_stickyFailure = true;
    std::atomic<uint64_t> m_attempts{0u};
    std::atomic<uint64_t> m_injectedFailures{0u};
};

// Hardened wrapper that fails closed on invalid AllocatorContext before delegating.
[[nodiscard]] inline bool RunReloadPurityCheckHardened(AllocatorContext alloc) noexcept {
    if (!alloc.IsValid()) {
        return false;
    }
    return RunReloadPurityCheck(alloc);
}

[[nodiscard]] inline constexpr bool RunReloadBridgeGuardSelfTest() noexcept {
    QaReloadBridgeGuard guard;
    const QaReloadSnapshot v1{1u, UINT64_C(0x1111222233334444), 1u, 10, 0, true};
    if (!guard.Initialize(v1) || guard.HasFreshDiagnostic()) {
        return false;
    }

    // Reject null, empty, oversized, embedded-NUL, traversal path, and stale/non-monotonic version.
    if (guard.BeginAttempt(StringView("res://patch/game.das", 20u), StringView{}, 2u) || !guard.HasFreshDiagnostic() ||
        guard.LastDiagnostic().scriptStatus != QaScriptStatus::NullPointer || guard.LiveSnapshot() != v1) {
        return false;
    }
    const uint64_t nullAttemptGen = guard.AttemptGeneration();
    const QaReloadDiagnostic staleNullDiag = guard.LastDiagnostic();

    if (guard.BeginAttempt(StringView("res://patch/game.das", 20u), StringView("", 0u), 2u) ||
        !guard.HasFreshDiagnostic() || guard.LastDiagnostic().scriptStatus != QaScriptStatus::Empty ||
        guard.LiveSnapshot() != v1) {
        return false;
    }
    // Prior attempt diagnostic must be treated as stale on the newer attempt generation.
    if (IsQaDiagnosticFresh(staleNullDiag, guard.AttemptGeneration(), v1.version, v1.bundleDigest) ||
        guard.AttemptGeneration() <= nullAttemptGen) {
        return false;
    }

    constexpr char kEmbeddedNul[4] = {'a', '\0', 'b', 'c'};
    if (guard.BeginAttempt(StringView("res://patch/game.das", 20u), StringView(kEmbeddedNul, 4u), 2u) ||
        guard.LastDiagnostic().scriptStatus != QaScriptStatus::EmbeddedNul || guard.LiveSnapshot() != v1) {
        return false;
    }

    if (guard.BeginAttempt(StringView("res://patch/../escape.das", 25u), StringView("ok", 2u), 2u) ||
        guard.LastDiagnostic().scriptStatus != QaScriptStatus::InvalidPath || guard.LiveSnapshot() != v1) {
        return false;
    }

    if (guard.BeginAttempt(StringView("res://patch/game.das", 20u), StringView("ok", 2u), 1u) ||
        guard.LastDiagnostic().code != ErrorCode::VersionMismatch || guard.LiveSnapshot() != v1) {
        return false;
    }

    // Good reload v1 -> v2 preserves score and invalidates old failure diagnostics.
    if (!guard.BeginAttempt(StringView("res://patch/game.das", 20u), StringView("valid_v2", 8u), 2u) ||
        !guard.InTransaction()) {
        return false;
    }
    const QaReloadSnapshot v2{2u, UINT64_C(0x5555666677778888), 1u, 10, 1, true};
    if (!guard.CommitAttempt(v2) || guard.InTransaction() || guard.LiveSnapshot() != v2 || guard.HasFreshDiagnostic()) {
        return false;
    }

    // Failed reload attempt v2 -> v3 aborts cleanly and preserves v2 snapshot & version.
    if (!guard.BeginAttempt(StringView("res://patch/game.das", 20u), StringView("bad_bind_v3", 11u), 3u)) {
        return false;
    }
    guard.AbortAttempt(ErrorCode::InvalidHandle, StringView("res://patch/hud.rml", 19u), 1u, 1u,
                       StringView("hud binding failed", 18u));
    if (guard.InTransaction() || !guard.HasFreshDiagnostic() ||
        !VerifyFailedReloadPreservation(v2, guard.LiveSnapshot(), 3u)) {
        return false;
    }

    // Stale diagnostic from v2 must not validate against a mutated version or digest.
    if (IsQaDiagnosticFresh(guard.LastDiagnostic(), guard.AttemptGeneration(), 3u, v2.bundleDigest) ||
        IsQaDiagnosticFresh(guard.LastDiagnostic(), guard.AttemptGeneration(), v2.version, v1.bundleDigest)) {
        return false;
    }
    return true;
}

// Deterministically injects sticky OOM across every allocation point of RunReloadQa02Flow
// and asserts zero leaked blocks/bytes/invalid frees and state-preserving rollback.
[[nodiscard]] inline QaOomRollbackReport VerifyReloadOomRollback(uint32_t maxProbes = kDefaultMaxOomProbes) noexcept {
    QaOomRollbackReport report{};

    // 1. Invalid AllocatorContext MUST fail closed on both hardened purity check and flow.
    const bool invalidPurityRejected = !RunReloadPurityCheckHardened(AllocatorContext{});
    const QaReloadResult invalidFlow = RunReloadQa02Flow(AllocatorContext{});
    report.invalidAllocatorRejected = invalidPurityRejected && !invalidFlow.ok;
    if (!report.invalidAllocatorRejected) {
        return report;
    }

    // 2. Measure baseline allocation count with unlimited failing-wrapper allocator.
    uint64_t baselineAllocs = 0u;
    {
        QaFailingAllocator baselineAlloc(0u, true);
        {
            const QaReloadResult baseline = RunReloadQa02Flow(baselineAlloc.Context());
            if (!ValidateQaReloadResult(baseline)) {
                return report;
            }
        }
        baselineAllocs = baselineAlloc.Attempts();
        const uint64_t baseLeaks = baselineAlloc.TotalLeaks();
        report.totalLeaks += baseLeaks;
        if (baseLeaks != 0u || baselineAllocs == 0u) {
            return report;
        }
    }
    report.baselineAllocations =
        baselineAllocs > UINT32_MAX ? UINT32_MAX : static_cast<uint32_t>(baselineAllocs);

    // 3. Sweep every allocation point (bounded by maxProbes) with sticky OOM injection.
    const uint32_t probeLimit =
        (report.baselineAllocations < maxProbes) ? report.baselineAllocations : maxProbes;
    bool allClean = true;

    // Also verify RunReloadPurityCheckHardened under immediate OOM (failAt = 1).
    {
        QaFailingAllocator purityOom(1u, true);
        (void)RunReloadPurityCheckHardened(purityOom.Context());
        const uint64_t leaks = purityOom.TotalLeaks();
        report.totalLeaks += leaks;
        if (leaks != 0u) {
            allClean = false;
        }
    }

    for (uint32_t failAt = 1u; failAt <= probeLimit; ++failAt) {
        QaFailingAllocator oomAlloc(failAt, true);
        QaReloadResult res{};
        {
            res = RunReloadQa02Flow(oomAlloc.Context());
        }
        ++report.probesRun;
        const uint64_t leaks = oomAlloc.TotalLeaks();
        report.totalLeaks += leaks;
        const bool oomTriggered = (oomAlloc.InjectedFailures() >= 1u);

        if (!res.ok) {
            ++report.oomEarlyFailures;
        } else if (ValidateQaReloadResult(res)) {
            // Sticky OOM can land inside the expected-failure bad-reload batch, in which case
            // rollback preserved v2 state and live session remained playable with score=50.
            ++report.oomBadBatchPreserved;
        } else {
            ++report.invalidPartialSuccesses;
            allClean = false;
            if (report.firstFailStep == 0u) {
                report.firstFailStep = failAt;
            }
        }

        if (!oomTriggered || leaks != 0u || (failAt == 1u && res.ok)) {
            allClean = false;
            if (report.firstFailStep == 0u) {
                report.firstFailStep = failAt;
            }
        }
    }

    report.ok = allClean && report.invalidAllocatorRejected && report.probesRun > 0u &&
                report.oomEarlyFailures > 0u && report.invalidPartialSuccesses == 0u && report.totalLeaks == 0u;
    return report;
}

[[nodiscard]] inline QaReloadAuditResult RunReloadQa02FlowHardened(AllocatorContext alloc) noexcept {
    QaReloadAuditResult audit{};
    if (!alloc.IsValid()) {
        return audit;
    }
    audit.flow = RunReloadQa02Flow(alloc);
    audit.bridgeGuardOk = RunReloadBridgeGuardSelfTest();
    audit.oom = VerifyReloadOomRollback();
    audit.ok = ValidateQaReloadResult(audit.flow) && audit.bridgeGuardOk && audit.oom.ok;
    return audit;
}

// Compile-time ABI and hardening self-checks.
static_assert(std::is_standard_layout_v<QaReloadResult>, "QaReloadResult must have standard layout");
static_assert(std::is_trivially_copyable_v<QaReloadResult>, "QaReloadResult must be trivially copyable");
static_assert(std::is_standard_layout_v<QaReloadSnapshot>, "QaReloadSnapshot must have standard layout");
static_assert(std::is_trivially_copyable_v<QaReloadSnapshot>, "QaReloadSnapshot must be trivially copyable");
static_assert(std::is_standard_layout_v<QaReloadDiagnostic>, "QaReloadDiagnostic must have standard layout");
static_assert(std::is_trivially_copyable_v<QaReloadDiagnostic>, "QaReloadDiagnostic must be trivially copyable");
static_assert(std::is_standard_layout_v<QaOomRollbackReport>, "QaOomRollbackReport must have standard layout");
static_assert(std::is_trivially_copyable_v<QaOomRollbackReport>, "QaOomRollbackReport must be trivially copyable");
static_assert(std::is_enum_v<QaScriptStatus> && sizeof(QaScriptStatus) == 1u, "QaScriptStatus must be 1-byte enum");

static_assert(ValidateQaScriptText(nullptr, 0u) == QaScriptStatus::NullPointer);
static_assert(ValidateQaScriptText(nullptr, 10u) == QaScriptStatus::NullPointer);
static_assert(ValidateQaScriptText("", 0u) == QaScriptStatus::Empty);
static_assert(ValidateQaScriptText("abc", 3u, 3u) == QaScriptStatus::Ok);
static_assert(ValidateQaScriptText("abcd", 4u, 3u) == QaScriptStatus::Oversized);
static_assert(ValidateQaScriptCString(nullptr) == QaScriptStatus::NullPointer);
static_assert(ValidateQaScriptCString("") == QaScriptStatus::Empty);
static_assert(ValidateQaScriptCString("abc", 3u) == QaScriptStatus::Ok);
static_assert(ValidateQaScriptCString("abcd", 3u) == QaScriptStatus::Oversized);
static_assert(ValidateQaVirtualPath(StringView("res://patch/game.das", 20u)) == QaScriptStatus::Ok);
static_assert(ValidateQaVirtualPath(StringView("res://patch/../bad.das", 22u)) == QaScriptStatus::InvalidPath);
static_assert(ValidateQaVirtualPath(StringView("res://patch\\bad.das", 19u)) == QaScriptStatus::InvalidPath);
static_assert(RunReloadBridgeGuardSelfTest(), "QaReloadBridgeGuard constexpr self-test must pass");

} // namespace nova::qa

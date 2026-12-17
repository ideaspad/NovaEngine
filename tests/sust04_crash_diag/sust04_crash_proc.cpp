#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "accounting/memory_accounting.hpp"
#include "diagnostics.hpp"
#include "sust04_common.hpp"

namespace {

using namespace nova;
using namespace nova::diag;
using namespace nova::sust04;

bool AtomicReplaceFile(const char* tmpPath, const char* dstPath) noexcept {
    return rename(tmpPath, dstPath) == 0;
}

bool AtomicWriteBytes(const char* dstPath, const void* data, size_t size) noexcept {
    char tmpPath[600]{};
    const int n = snprintf(tmpPath, sizeof(tmpPath), "%s.tmp", dstPath);
    if (n <= 0 || static_cast<size_t>(n) >= sizeof(tmpPath)) {
        return false;
    }
    FILE* f = fopen(tmpPath, "wb");
    if (f == nullptr) {
        return false;
    }
    const bool wrote = (size == 0u) || (fwrite(data, 1u, size, f) == size);
    const bool flushed = (fflush(f) == 0);
    const bool closed = (fclose(f) == 0);
    if (!wrote || !flushed || !closed) {
        (void)remove(tmpPath);
        return false;
    }
    return AtomicReplaceFile(tmpPath, dstPath);
}

enum class ReadFileStatus : uint8_t {
    NotFound = 0,
    Ok = 1,
    ReadError = 2,
};

ReadFileStatus ReadAllBytesBounded(const char* path, uint8_t* outBuf, size_t maxCap, size_t& outSize) noexcept {
    outSize = 0u;
    FILE* f = fopen(path, "rb");
    if (f == nullptr) {
        return ReadFileStatus::NotFound;
    }
    const size_t n = fread(outBuf, 1u, maxCap, f);
    const bool eofOrErr = (feof(f) != 0);
    const bool hasExtra = (!eofOrErr && fgetc(f) != EOF);
    const bool err = (ferror(f) != 0);
    (void)fclose(f);
    if (err || hasExtra) {
        return ReadFileStatus::ReadError;
    }
    outSize = n;
    return ReadFileStatus::Ok;
}

bool FormatPath(char* out, size_t cap, const char* dir, const char* fileName) noexcept {
    const int n = snprintf(out, cap, "%s/%s", dir, fileName);
    return n > 0 && static_cast<size_t>(n) < cap;
}

bool LedgerContainsKey(const char* ledgerPath, const char* keyLine) noexcept {
    uint8_t buf[8192]{};
    size_t len = 0u;
    if (ReadAllBytesBounded(ledgerPath, buf, sizeof(buf) - 1u, len) != ReadFileStatus::Ok) {
        return false;
    }
    buf[len] = '\0';
    return ContainsSubstring(StringView(reinterpret_cast<const char*>(buf), len), keyLine);
}

bool AppendLedgerKeyAtomic(const char* ledgerPath, const char* keyLine) noexcept {
    uint8_t existing[8192]{};
    size_t existingLen = 0u;
    const ReadFileStatus st = ReadAllBytesBounded(ledgerPath, existing, sizeof(existing) - 256u, existingLen);
    if (st == ReadFileStatus::ReadError) {
        return false;
    }
    const size_t keyLen = strlen(keyLine);
    if (existingLen + keyLen + 2u >= sizeof(existing)) {
        return false;
    }
    memcpy(existing + existingLen, keyLine, keyLen);
    existingLen += keyLen;
    existing[existingLen++] = '\n';
    return AtomicWriteBytes(ledgerPath, existing, existingLen);
}

bool PersistMarker(const char* markerPath, const CrashMarkerRecord& rec) noexcept {
    uint8_t wire[kCrashMarkerWireSize]{};
    EncodeCrashMarkerWire(rec, wire);
    return AtomicWriteBytes(markerPath, wire, sizeof(wire));
}

bool ParseU64(const char* str, uint64_t& out) noexcept {
    if (str == nullptr || str[0] == '\0') {
        return false;
    }
    char* end = nullptr;
    const unsigned long long v = strtoull(str, &end, 10);
    if (end == str || *end != '\0') {
        return false;
    }
    out = static_cast<uint64_t>(v);
    return true;
}

} // namespace

int main(int argc, char** argv) {
    const char* stateDir = nullptr;
    const char* mode = nullptr;
    const char* buildId = "nova-sust04-0.9.0-rc1";
    uint64_t sessionId = 1001u;
    uint64_t worldKey = 100u;

    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--state-dir") == 0 && i + 1 < argc) {
            stateDir = argv[++i];
        } else if (strcmp(argv[i], "--mode") == 0 && i + 1 < argc) {
            mode = argv[++i];
        } else if (strcmp(argv[i], "--build-id") == 0 && i + 1 < argc) {
            buildId = argv[++i];
        } else if (strcmp(argv[i], "--session-id") == 0 && i + 1 < argc) {
            if (!ParseU64(argv[++i], sessionId)) {
                fprintf(stderr, "invalid --session-id\n");
                return 2;
            }
        } else if (strcmp(argv[i], "--world-key") == 0 && i + 1 < argc) {
            if (!ParseU64(argv[++i], worldKey)) {
                fprintf(stderr, "invalid --world-key\n");
                return 2;
            }
        }
    }

    if (stateDir == nullptr || mode == nullptr) {
        fprintf(stderr, "usage: nova_sust04_crash_proc --state-dir <dir> --mode <crash_confirmed|crash_unclean|restart_clean> [--session-id N] [--build-id S]\n");
        return 2;
    }
    if (!IsValidSessionId(sessionId) || !IsValidBuildId(StringView(buildId))) {
        fprintf(stderr, "invalid diagnostic identity (sessionId must be non-zero; buildId 1..63 bytes without NUL/CR/LF)\n");
        return 2;
    }

    char markerPath[512]{};
    char summaryPath[512]{};
    char ledgerPath[512]{};
    if (!FormatPath(markerPath, sizeof(markerPath), stateDir, "crash_marker.bin") ||
        !FormatPath(summaryPath, sizeof(summaryPath), stateDir, "failure_summary.txt") ||
        !FormatPath(ledgerPath, sizeof(ledgerPath), stateDir, "reported_ledger.txt")) {
        fprintf(stderr, "path overflow\n");
        return 2;
    }

    // Use static pre-allocated storage for signal-safe failure capture & accounting (zero heap leaks on _Exit).
    static MemoryAccounting accounting;
    static FailureCaptureBuffer failureCapture;
    static StructuredLogger logger;
    accounting = MemoryAccounting{};
    failureCapture.Reset();
    logger.Reset();

    const MemoryDomainId domRoot = accounting.CreateDomain("Root");
    const MemoryDomainId domScene = accounting.CreateDomain("Scene", domRoot);

    if (strcmp(mode, "crash_confirmed") == 0 || strcmp(mode, "crash_unclean") == 0) {
        const bool isConfirmed = (strcmp(mode, "crash_confirmed") == 0);
        CrashMarkerRecord activeMarker{};
        if (CrashMarkerStateMachine::TryBeginSession(activeMarker, sessionId, StringView(buildId)) != ErrorCode::Ok) {
            fprintf(stderr, "TryBeginSession rejected invalid identity\n");
            return 2;
        }
        if (!PersistMarker(markerPath, activeMarker)) {
            fprintf(stderr, "failed to persist initial crash marker\n");
            return 3;
        }

        // Simulate active frames with correlated MemoryAccounting & StructuredLogger.
        (void)accounting.OnAllocate(domScene, 65536u, 65536u);
        for (uint64_t f = 1u; f <= 12u; ++f) {
            (void)logger.Log(LogLevel::Info, "Sim", ErrorCode::Ok, "loc.sim.step", "frame step ok",
                             Span<const LogField>{}, f * 16u, f, f * 20u);
        }

        if (isConfirmed) {
            // Latch first error in pre-allocated signal-safe buffer with full privacy redaction.
            FailureCaptureInput fault{};
            fault.errorCode = ErrorCode::DeviceLost;
            fault.signalOrExceptionCode = 11;
            fault.frameId = 12u;
            fault.simTick = 240u;
            fault.worldKey = worldKey;
            fault.memoryHighWaterBytes = accounting.Global().peakActiveBytes;
            fault.diagnosticsSelfBytes = 0u;
            fault.buildId = StringView(buildId);
            fault.rawMessage = kCompactSensitiveMessage;

            if (!failureCapture.CaptureSignalSafe(fault)) {
                fprintf(stderr, "failed to latch first error\n");
                return 4;
            }
            // Secondary error must NOT overwrite first error.
            FailureCaptureInput second = fault;
            second.errorCode = ErrorCode::OutOfMemory;
            second.simTick = 241u;
            if (failureCapture.CaptureSignalSafe(second)) {
                fprintf(stderr, "second error unexpectedly overwrote first error\n");
                return 4;
            }

            const StringView redactedSummary = failureCapture.SerializedSummary();
            if (!VerifyZeroSecretsPresent(redactedSummary)) {
                fprintf(stderr, "redaction violation before crash persistence\n");
                return 5;
            }

            // Persist redacted failure summary alongside session_id correlation header.
            char persistedSummary[2048]{};
            const int sLen = snprintf(persistedSummary, sizeof(persistedSummary), "session_id=%llu\n%.*s",
                                      static_cast<unsigned long long>(sessionId),
                                      static_cast<int>(redactedSummary.Size()), redactedSummary.Data());
            if (sLen <= 0 || static_cast<size_t>(sLen) >= sizeof(persistedSummary) ||
                !AtomicWriteBytes(summaryPath, persistedSummary, static_cast<size_t>(sLen))) {
                fprintf(stderr, "failed to persist failure summary\n");
                return 6;
            }

            // Update CrashMarker with ConfirmedCrash + firstErrorCode, persist, and exit abruptly WITHOUT EndSessionCleanly!
            CrashMarkerStateMachine::MarkConfirmedCrash(activeMarker, failureCapture.FirstErrorCode(), 240u);
            if (!PersistMarker(markerPath, activeMarker)) {
                fprintf(stderr, "failed to persist confirmed crash marker\n");
                return 7;
            }

            printf("SUST04_CRASH_PROC mode=crash_confirmed session_id=%llu build_id=%s first_error=%u "
                   "tick=240 redacted_clean=1 abrupt_exit=77\n",
                   static_cast<unsigned long long>(sessionId), buildId,
                   static_cast<unsigned>(failureCapture.FirstErrorCode()));
            fflush(stdout);
            _Exit(77);
        } else {
            // Unclean exit: residual active marker ONLY (no MarkConfirmedCrash, no EndSessionCleanly).
            printf("SUST04_CRASH_PROC mode=crash_unclean session_id=%llu build_id=%s abrupt_exit=88\n",
                   static_cast<unsigned long long>(sessionId), buildId);
            fflush(stdout);
            _Exit(88);
        }
    }

    if (strcmp(mode, "restart_clean") != 0) {
        fprintf(stderr, "unknown mode: %s\n", mode);
        return 2;
    }

    // Cold restart path: inspect any residual crash marker on disk, classify safely,
    // attribute AT MOST ONCE (deduplicated via atomic archive + ledger), then start & cleanly finish new session.
    uint8_t rawMarker[256]{};
    size_t rawMarkerLen = 0u;
    const ReadFileStatus markerRead = ReadAllBytesBounded(markerPath, rawMarker, sizeof(rawMarker), rawMarkerLen);

    const char* outcomeName = "None";
    const char* integrityName = "None";
    uint64_t prevSessionId = 0u;
    char prevBuildId[64] = "none";
    uint32_t prevFirstError = 0u;
    uint64_t prevLastTick = 0u;
    uint32_t reportedCount = 0u;
    uint32_t corruptedMarker = 0u;
    uint32_t duplicateSuppressed = 0u;
    uint32_t summaryCorrelated = 0u;
    uint32_t summarySecretsClean = 1u;

    if (markerRead == ReadFileStatus::Ok || markerRead == ReadFileStatus::ReadError) {
        CrashMarkerRecord prev{};
        const bool wireOk = (markerRead == ReadFileStatus::Ok) && DecodeCrashMarkerWire(rawMarker, rawMarkerLen, prev);
        const CrashMarkerIntegrityStatus integrityStatus =
                wireOk ? CrashMarkerStateMachine::InspectIntegrity(prev) : CrashMarkerIntegrityStatus::InvalidMagic;
        const bool integrityOk = wireOk && (integrityStatus == CrashMarkerIntegrityStatus::Valid);
        integrityName = wireOk ? CrashMarkerIntegrityStatusName(integrityStatus) : "WireInvalid";

        if (!integrityOk) {
            corruptedMarker = 1u;
            // Verify CrashMarkerStateMachine classifies invalid/corrupted records safely as UnknownInterrupt.
            const CrashMarkerOutcome outcome =
                    CrashMarkerStateMachine::ClassifyResidualMarker(prev, PlatformExitEvidence{});
            outcomeName = CrashMarkerOutcomeName(outcome);
            // Quarantine corrupted marker file so subsequent restarts never re-hit or re-report it.
            char quarantinePath[512]{};
            char qName[64]{};
            snprintf(qName, sizeof(qName), "archive_corrupt_%llu.bin", static_cast<unsigned long long>(sessionId));
            if (FormatPath(quarantinePath, sizeof(quarantinePath), stateDir, qName)) {
                (void)AtomicReplaceFile(markerPath, quarantinePath);
            } else {
                (void)remove(markerPath);
            }
            char ledgerKey[160]{};
            snprintf(ledgerKey, sizeof(ledgerKey), "corrupt|%s|%llu", buildId,
                     static_cast<unsigned long long>(sessionId));
            if (!LedgerContainsKey(ledgerPath, ledgerKey)) {
                (void)AppendLedgerKeyAtomic(ledgerPath, ledgerKey);
                reportedCount = 1u;
            }
        } else {
            const CrashMarkerOutcome outcome =
                    CrashMarkerStateMachine::ClassifyResidualMarker(prev, PlatformExitEvidence{});
            outcomeName = CrashMarkerOutcomeName(outcome);
            prevSessionId = prev.sessionId;
            if (prev.buildId[0] != '\0') {
                strncpy(prevBuildId, prev.buildId, sizeof(prevBuildId) - 1u);
                prevBuildId[sizeof(prevBuildId) - 1u] = '\0';
            }
            prevFirstError = static_cast<uint32_t>(prev.firstErrorCode);
            prevLastTick = prev.lastTick;

            if (outcome != CrashMarkerOutcome::CleanSession) {
                // Check persisted failure summary if present and verify zero secret leakage + sessionId match.
                uint8_t sumBuf[2048]{};
                size_t sumLen = 0u;
                if (ReadAllBytesBounded(summaryPath, sumBuf, sizeof(sumBuf) - 1u, sumLen) == ReadFileStatus::Ok) {
                    sumBuf[sumLen] = '\0';
                    const StringView sumView(reinterpret_cast<const char*>(sumBuf), sumLen);
                    char expectedSid[64]{};
                    snprintf(expectedSid, sizeof(expectedSid), "session_id=%llu",
                             static_cast<unsigned long long>(prev.sessionId));
                    if (ContainsSubstring(sumView, expectedSid)) {
                        summaryCorrelated = 1u;
                    }
                    if (!VerifyZeroSecretsPresent(sumView)) {
                        summarySecretsClean = 0u;
                    }
                    // Archive consumed failure summary.
                    char arcSumPath[512]{};
                    char arcSumName[64]{};
                    snprintf(arcSumName, sizeof(arcSumName), "archive_failure_%llu.txt",
                             static_cast<unsigned long long>(prev.sessionId));
                    if (FormatPath(arcSumPath, sizeof(arcSumPath), stateDir, arcSumName)) {
                        (void)AtomicReplaceFile(summaryPath, arcSumPath);
                    } else {
                        (void)remove(summaryPath);
                    }
                }

                // Deduplicate against atomic reported ledger BEFORE emitting report.
                char ledgerKey[192]{};
                snprintf(ledgerKey, sizeof(ledgerKey), "%s|%llu|%s|%u", prevBuildId,
                         static_cast<unsigned long long>(prevSessionId), outcomeName, prevFirstError);
                if (LedgerContainsKey(ledgerPath, ledgerKey)) {
                    duplicateSuppressed = 1u;
                    reportedCount = 0u;
                } else {
                    if (!AppendLedgerKeyAtomic(ledgerPath, ledgerKey)) {
                        fprintf(stderr, "failed to update reported_ledger.txt\n");
                        return 8;
                    }
                    reportedCount = 1u;
                }

                // Atomically archive residual marker so Process 3 sees only Process 2's clean marker.
                char arcPath[512]{};
                char arcName[64]{};
                snprintf(arcName, sizeof(arcName), "archive_marker_%llu.bin",
                         static_cast<unsigned long long>(prev.sessionId));
                if (FormatPath(arcPath, sizeof(arcPath), stateDir, arcName)) {
                    (void)AtomicReplaceFile(markerPath, arcPath);
                } else {
                    (void)remove(markerPath);
                }
            }
        }
    }

    // Begin new clean session, run frames, and persist EndSessionCleanly atomically.
    CrashMarkerRecord curMarker{};
    if (CrashMarkerStateMachine::TryBeginSession(curMarker, sessionId, StringView(buildId)) != ErrorCode::Ok) {
        fprintf(stderr, "TryBeginSession rejected current session identity\n");
        return 2;
    }
    if (!PersistMarker(markerPath, curMarker)) {
        fprintf(stderr, "failed to persist new active session marker\n");
        return 9;
    }

    (void)accounting.OnAllocate(domScene, 32768u, 32768u);
    (void)accounting.OnFree(domScene, 32768u, 32768u, false);

    CrashMarkerStateMachine::EndSessionCleanly(curMarker, 300u);
    if (!PersistMarker(markerPath, curMarker)) {
        fprintf(stderr, "failed to persist clean shutdown marker\n");
        return 10;
    }

    printf("SUST04_CRASH_PROC mode=restart_clean session_id=%llu build_id=%s outcome=%s integrity=%s "
           "prev_session_id=%llu prev_build_id=%s prev_first_error=%u prev_last_tick=%llu "
           "reported_count=%u corrupted=%u dup_suppressed=%u summary_correlated=%u summary_secrets_clean=%u ok=%d\n",
           static_cast<unsigned long long>(sessionId), buildId, outcomeName, integrityName,
           static_cast<unsigned long long>(prevSessionId), prevBuildId, prevFirstError,
           static_cast<unsigned long long>(prevLastTick), reportedCount, corruptedMarker, duplicateSuppressed,
           summaryCorrelated, summarySecretsClean, summarySecretsClean == 1u ? 1 : 0);
    return summarySecretsClean == 1u ? 0 : 1;
}

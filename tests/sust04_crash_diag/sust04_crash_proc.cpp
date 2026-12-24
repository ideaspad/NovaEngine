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

constexpr size_t kPathCapacity = 512u;
constexpr size_t kTmpPathCapacity = 600u;
constexpr size_t kLedgerCapacity = 8192u;
constexpr size_t kSummaryCapacity = 2048u;

bool AtomicReplaceFile(const char* tmpPath, const char* dstPath) noexcept {
    if (tmpPath == nullptr || tmpPath[0] == '\0' || dstPath == nullptr || dstPath[0] == '\0') {
        return false;
    }
    return rename(tmpPath, dstPath) == 0;
}

bool AtomicWriteBytes(const char* dstPath, const void* data, size_t size) noexcept {
    if (dstPath == nullptr || dstPath[0] == '\0' || (size > 0u && data == nullptr)) {
        return false;
    }
    char tmpPath[kTmpPathCapacity]{};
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
    if (!AtomicReplaceFile(tmpPath, dstPath)) {
        (void)remove(tmpPath);
        return false;
    }
    return true;
}

enum class ReadFileStatus : uint8_t {
    NotFound = 0,
    Ok = 1,
    ReadError = 2,
};

ReadFileStatus ReadAllBytesBounded(const char* path, uint8_t* outBuf, size_t maxCap, size_t& outSize) noexcept {
    outSize = 0u;
    if (path == nullptr || path[0] == '\0' || outBuf == nullptr || maxCap == 0u) {
        return ReadFileStatus::ReadError;
    }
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
    if (out == nullptr || cap == 0u || dir == nullptr || dir[0] == '\0' || fileName == nullptr || fileName[0] == '\0') {
        return false;
    }
    const int n = snprintf(out, cap, "%s/%s", dir, fileName);
    return n > 0 && static_cast<size_t>(n) < cap;
}

void ArchiveOrRemoveFile(const char* srcPath, const char* stateDir, const char* archiveName) noexcept {
    if (srcPath == nullptr || srcPath[0] == '\0') {
        return;
    }
    char arcPath[kPathCapacity]{};
    if (FormatPath(arcPath, sizeof(arcPath), stateDir, archiveName) && AtomicReplaceFile(srcPath, arcPath)) {
        return;
    }
    (void)remove(srcPath);
}

bool HasLineBreaks(const char* text, size_t len) noexcept {
    for (size_t i = 0u; i < len; ++i) {
        if (text[i] == '\n' || text[i] == '\r') {
            return true;
        }
    }
    return false;
}

bool LedgerContainsKey(const char* ledgerPath, const char* keyLine) noexcept {
    if (ledgerPath == nullptr || keyLine == nullptr || keyLine[0] == '\0') {
        return false;
    }
    const size_t keyLen = strlen(keyLine);
    if (HasLineBreaks(keyLine, keyLen)) {
        return false;
    }
    uint8_t buf[kLedgerCapacity]{};
    size_t len = 0u;
    if (ReadAllBytesBounded(ledgerPath, buf, sizeof(buf) - 1u, len) != ReadFileStatus::Ok) {
        return false;
    }
    buf[len] = '\0';
    const char* data = reinterpret_cast<const char*>(buf);
    size_t pos = 0u;
    while (pos < len) {
        size_t end = pos;
        while (end < len && data[end] != '\n') {
            ++end;
        }
        size_t lineLen = end - pos;
        if (lineLen > 0u && data[pos + lineLen - 1u] == '\r') {
            --lineLen;
        }
        if (lineLen == keyLen && memcmp(data + pos, keyLine, keyLen) == 0) {
            return true;
        }
        pos = (end < len) ? (end + 1u) : len;
    }
    return false;
}

bool AppendLedgerKeyAtomic(const char* ledgerPath, const char* keyLine) noexcept {
    if (ledgerPath == nullptr || keyLine == nullptr || keyLine[0] == '\0') {
        return false;
    }
    const size_t keyLen = strlen(keyLine);
    if (HasLineBreaks(keyLine, keyLen)) {
        return false;
    }
    uint8_t existing[kLedgerCapacity]{};
    size_t existingLen = 0u;
    const ReadFileStatus st = ReadAllBytesBounded(ledgerPath, existing, sizeof(existing) - 256u, existingLen);
    if (st == ReadFileStatus::ReadError) {
        return false;
    }
    const size_t needSep = (existingLen > 0u && existing[existingLen - 1u] != '\n') ? 1u : 0u;
    if (existingLen >= sizeof(existing)) {
        return false;
    }
    const size_t remaining = sizeof(existing) - existingLen;
    if (remaining <= needSep + 1u || keyLen >= remaining - needSep - 1u) {
        return false;
    }
    if (needSep != 0u) {
        existing[existingLen++] = '\n';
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
    uint64_t acc = 0u;
    for (const char* p = str; *p != '\0'; ++p) {
        if (*p < '0' || *p > '9') {
            return false;
        }
        const uint64_t digit = static_cast<uint64_t>(*p - '0');
        if (acc > (UINT64_MAX - digit) / 10u) {
            return false;
        }
        acc = acc * 10u + digit;
    }
    out = acc;
    return true;
}

void CopyBoundedCString(char* dst, size_t dstCap, const char* src, size_t srcCap) noexcept {
    if (dst == nullptr || dstCap == 0u) {
        return;
    }
    if (src == nullptr) {
        dst[0] = '\0';
        return;
    }
    const size_t maxCopy = (dstCap - 1u < srcCap) ? (dstCap - 1u) : srcCap;
    size_t len = 0u;
    while (len < maxCopy && src[len] != '\0') {
        dst[len] = src[len];
        ++len;
    }
    dst[len] = '\0';
}

} // namespace

int main(int argc, char** argv) {
    const char* stateDir = nullptr;
    const char* mode = nullptr;
    const char* buildId = "nova-sust04-0.9.0-rc1";
    uint64_t sessionId = 1001u;
    uint64_t worldKey = 100u;

    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--state-dir") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "missing value for --state-dir\n");
                return 2;
            }
            stateDir = argv[++i];
        } else if (strcmp(argv[i], "--mode") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "missing value for --mode\n");
                return 2;
            }
            mode = argv[++i];
        } else if (strcmp(argv[i], "--build-id") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "missing value for --build-id\n");
                return 2;
            }
            buildId = argv[++i];
        } else if (strcmp(argv[i], "--session-id") == 0) {
            if (i + 1 >= argc || !ParseU64(argv[++i], sessionId)) {
                fprintf(stderr, "invalid --session-id\n");
                return 2;
            }
        } else if (strcmp(argv[i], "--world-key") == 0) {
            if (i + 1 >= argc || !ParseU64(argv[++i], worldKey)) {
                fprintf(stderr, "invalid --world-key\n");
                return 2;
            }
        } else {
            fprintf(stderr, "unknown argument: %s\n", argv[i]);
            return 2;
        }
    }

    if (stateDir == nullptr || stateDir[0] == '\0' || mode == nullptr || mode[0] == '\0') {
        fprintf(stderr, "usage: nova_sust04_crash_proc --state-dir <dir> --mode <crash_confirmed|crash_unclean|restart_clean> [--session-id N] [--build-id S]\n");
        return 2;
    }
    if (!IsValidSessionId(sessionId) || !IsValidBuildId(StringView(buildId))) {
        fprintf(stderr, "invalid diagnostic identity (sessionId must be non-zero; buildId 1..63 bytes without NUL/CR/LF)\n");
        return 2;
    }

    char markerPath[kPathCapacity]{};
    char summaryPath[kPathCapacity]{};
    char ledgerPath[kPathCapacity]{};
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
    if (domRoot == kInvalidMemoryDomain || domScene == kInvalidMemoryDomain) {
        fprintf(stderr, "failed to create memory accounting domains\n");
        return 3;
    }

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
        if (!accounting.OnAllocate(domScene, 65536u, 65536u)) {
            fprintf(stderr, "failed to record scene allocation\n");
            return 3;
        }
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
            if (redactedSummary.Data() == nullptr || redactedSummary.Size() == 0u ||
                redactedSummary.Size() >= kSummaryCapacity) {
                fprintf(stderr, "invalid or oversized failure summary\n");
                return 6;
            }
            if (!VerifyZeroSecretsPresent(redactedSummary)) {
                fprintf(stderr, "redaction violation before crash persistence\n");
                return 5;
            }

            // Persist redacted failure summary alongside session_id correlation header.
            char persistedSummary[kSummaryCapacity]{};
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
            char qName[64]{};
            const int qn = snprintf(qName, sizeof(qName), "archive_corrupt_%llu.bin",
                                    static_cast<unsigned long long>(sessionId));
            if (qn > 0 && static_cast<size_t>(qn) < sizeof(qName)) {
                ArchiveOrRemoveFile(markerPath, stateDir, qName);
            } else {
                (void)remove(markerPath);
            }
            char ledgerKey[160]{};
            const int kn = snprintf(ledgerKey, sizeof(ledgerKey), "corrupt|%s|%llu", buildId,
                                    static_cast<unsigned long long>(sessionId));
            if (kn <= 0 || static_cast<size_t>(kn) >= sizeof(ledgerKey)) {
                fprintf(stderr, "corrupt ledger key overflow\n");
                return 8;
            }
            if (LedgerContainsKey(ledgerPath, ledgerKey)) {
                duplicateSuppressed = 1u;
                reportedCount = 0u;
            } else {
                if (!AppendLedgerKeyAtomic(ledgerPath, ledgerKey)) {
                    fprintf(stderr, "failed to update reported_ledger.txt for corrupt marker\n");
                    return 8;
                }
                reportedCount = 1u;
            }
        } else {
            const CrashMarkerOutcome outcome =
                    CrashMarkerStateMachine::ClassifyResidualMarker(prev, PlatformExitEvidence{});
            outcomeName = CrashMarkerOutcomeName(outcome);
            prevSessionId = prev.sessionId;
            if (prev.buildId[0] != '\0') {
                CopyBoundedCString(prevBuildId, sizeof(prevBuildId), prev.buildId, sizeof(prev.buildId));
            }
            prevFirstError = static_cast<uint32_t>(prev.firstErrorCode);
            prevLastTick = prev.lastTick;

            if (outcome != CrashMarkerOutcome::CleanSession) {
                // Check persisted failure summary if present and verify zero secret leakage + exact sessionId header.
                uint8_t sumBuf[kSummaryCapacity]{};
                size_t sumLen = 0u;
                const ReadFileStatus sumRead = ReadAllBytesBounded(summaryPath, sumBuf, sizeof(sumBuf) - 1u, sumLen);
                if (sumRead == ReadFileStatus::Ok) {
                    sumBuf[sumLen] = '\0';
                    const StringView sumView(reinterpret_cast<const char*>(sumBuf), sumLen);
                    char expectedSidLine[64]{};
                    const int sidLen = snprintf(expectedSidLine, sizeof(expectedSidLine), "session_id=%llu\n",
                                                static_cast<unsigned long long>(prev.sessionId));
                    if (sidLen > 0 && static_cast<size_t>(sidLen) < sizeof(expectedSidLine) &&
                        sumView.StartsWith(StringView(expectedSidLine, static_cast<size_t>(sidLen)))) {
                        summaryCorrelated = 1u;
                    }
                    if (!VerifyZeroSecretsPresent(sumView)) {
                        summarySecretsClean = 0u;
                    }
                    // Archive consumed failure summary.
                    char arcSumName[64]{};
                    const int asn = snprintf(arcSumName, sizeof(arcSumName), "archive_failure_%llu.txt",
                                             static_cast<unsigned long long>(prev.sessionId));
                    if (asn > 0 && static_cast<size_t>(asn) < sizeof(arcSumName)) {
                        ArchiveOrRemoveFile(summaryPath, stateDir, arcSumName);
                    } else {
                        (void)remove(summaryPath);
                    }
                } else if (sumRead == ReadFileStatus::ReadError) {
                    summarySecretsClean = 0u;
                    char arcBadSumName[64]{};
                    const int abn = snprintf(arcBadSumName, sizeof(arcBadSumName), "archive_corrupt_failure_%llu.txt",
                                             static_cast<unsigned long long>(prev.sessionId));
                    if (abn > 0 && static_cast<size_t>(abn) < sizeof(arcBadSumName)) {
                        ArchiveOrRemoveFile(summaryPath, stateDir, arcBadSumName);
                    } else {
                        (void)remove(summaryPath);
                    }
                }

                // Deduplicate against atomic reported ledger BEFORE emitting report.
                char ledgerKey[192]{};
                const int lkn = snprintf(ledgerKey, sizeof(ledgerKey), "%s|%llu|%s|%u", prevBuildId,
                                         static_cast<unsigned long long>(prevSessionId), outcomeName, prevFirstError);
                if (lkn <= 0 || static_cast<size_t>(lkn) >= sizeof(ledgerKey)) {
                    fprintf(stderr, "ledger key overflow\n");
                    return 8;
                }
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
                char arcName[64]{};
                const int an = snprintf(arcName, sizeof(arcName), "archive_marker_%llu.bin",
                                        static_cast<unsigned long long>(prev.sessionId));
                if (an > 0 && static_cast<size_t>(an) < sizeof(arcName)) {
                    ArchiveOrRemoveFile(markerPath, stateDir, arcName);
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

    const bool allocOk = accounting.OnAllocate(domScene, 32768u, 32768u);
    const bool freeOk = allocOk && accounting.OnFree(domScene, 32768u, 32768u, false);
    const MemoryGlobalStats endAcc = accounting.Global();
    const bool memClean = allocOk && freeOk && endAcc.activeBytes == 0u && endAcc.reservedBytes == 0u &&
                          endAcc.pendingFreeBytes == 0u;

    CrashMarkerStateMachine::EndSessionCleanly(curMarker, 300u);
    if (!CrashMarkerStateMachine::VerifyIntegrity(curMarker) || !PersistMarker(markerPath, curMarker)) {
        fprintf(stderr, "failed to persist clean shutdown marker\n");
        return 10;
    }

    const bool ok = (summarySecretsClean == 1u) && memClean;
    printf("SUST04_CRASH_PROC mode=restart_clean session_id=%llu build_id=%s outcome=%s integrity=%s "
           "prev_session_id=%llu prev_build_id=%s prev_first_error=%u prev_last_tick=%llu "
           "reported_count=%u corrupted=%u dup_suppressed=%u summary_correlated=%u summary_secrets_clean=%u ok=%d\n",
           static_cast<unsigned long long>(sessionId), buildId, outcomeName, integrityName,
           static_cast<unsigned long long>(prevSessionId), prevBuildId, prevFirstError,
           static_cast<unsigned long long>(prevLastTick), reportedCount, corruptedMarker, duplicateSuppressed,
           summaryCorrelated, summarySecretsClean, ok ? 1 : 0);
    fflush(stdout);
    return ok ? 0 : 1;
}

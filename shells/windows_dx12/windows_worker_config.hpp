#pragma once

// Manifest-driven runtime.workerThreads parsing & platform resolution for Native & Web hosts.
// Supports optional JSON `"runtime": { "workerThreads": 0..8 | "auto" }` (C03 / C22 / C25).
// Strictly zero-STL (ADR-0012): uses only Foundation types and C standard headers.

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "runtime_app.hpp"
#include "sequence/error.hpp"
#include "text/string_view.hpp"

namespace nova::windows {

inline constexpr uint32_t kMinWorkerChunkSize = 1u;
inline constexpr uint32_t kMaxWorkerChunkSize = 65536u;

static_assert(runtime2d::kMinWorkerThreadPolicy == -1, "WorkerThreadPolicy::Auto must be -1");
static_assert(runtime2d::kMaxWorkerThreadCount == 8, "WorkerThreadPolicy max workers must be 8");

// Pure bounds check for worker thread policy (-1=Auto, 0=InlineZero, 1..8).
[[nodiscard]] constexpr bool IsValidWorkerPolicyValue(int32_t policy) noexcept {
    return policy >= runtime2d::kMinWorkerThreadPolicy && policy <= runtime2d::kMaxWorkerThreadCount;
}

struct ManifestWorkerThreadConfig {
    bool hasRuntimeBlock = false;
    bool hasWorkerThreads = false;
    runtime2d::WorkerThreadConfig config{};
    runtime2d::ResolvedWorkerThreadConfig resolved{};
};

struct PlatformWorkerResolution {
    int32_t requestedPolicy = 0;
    uint32_t effectiveWorkers = 0u;
    uint32_t hardwareConcurrency = 0u;
    bool clampedForPlatform = false;
    bool valid = false;
};

namespace detail {

constexpr uint32_t kMaxWorkerJsonDepth = 32u;

[[nodiscard]] inline Error MakeWorkerConfigError(ErrorCode code, const char* msg, uint32_t pos = 0u) noexcept {
    return Error{code, StringView("Runtime.WorkerConfig"), StringView(msg), pos};
}

struct WorkerJsonCursor {
    const char* data = nullptr;
    size_t size = 0u;
    size_t pos = 0u;

    explicit WorkerJsonCursor(StringView sv) noexcept : data(sv.Data()), size(sv.Size()), pos(0u) {}

    void SkipWs() noexcept {
        while (pos < size) {
            const char c = data[pos];
            if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
                ++pos;
            } else {
                break;
            }
        }
    }

    [[nodiscard]] bool Eof() const noexcept { return pos >= size; }
    [[nodiscard]] char Peek() const noexcept { return pos < size ? data[pos] : '\0'; }
};

[[nodiscard]] inline int WorkerHexDigit(char c) noexcept {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return 10 + (c - 'a');
    if (c >= 'A' && c <= 'F') return 10 + (c - 'A');
    return -1;
}

[[nodiscard]] inline bool WorkerSkipString(WorkerJsonCursor& cur) noexcept {
    if (cur.Eof() || cur.Peek() != '"') {
        return false;
    }
    ++cur.pos;
    while (!cur.Eof()) {
        const unsigned char c = static_cast<unsigned char>(cur.data[cur.pos++]);
        if (c == '"') {
            return true;
        }
        if (c < 0x20u) {
            return false;
        }
        if (c == '\\') {
            if (cur.Eof()) {
                return false;
            }
            const char esc = cur.data[cur.pos++];
            if (esc == '"' || esc == '\\' || esc == '/' || esc == 'b' || esc == 'f' || esc == 'n' ||
                esc == 'r' || esc == 't') {
                continue;
            }
            if (esc == 'u') {
                if (cur.pos + 4u > cur.size) {
                    return false;
                }
                for (size_t i = 0u; i < 4u; ++i) {
                    if (WorkerHexDigit(cur.data[cur.pos++]) < 0) {
                        return false;
                    }
                }
                continue;
            }
            return false;
        }
    }
    return false;
}

[[nodiscard]] inline bool WorkerParseStringInto(WorkerJsonCursor& cur, char* out, size_t cap,
                                                size_t& outLen) noexcept {
    outLen = 0u;
    if (out != nullptr && cap > 0u) {
        out[0] = '\0';
    }
    if (cur.Eof() || cur.Peek() != '"') {
        return false;
    }
    ++cur.pos;
    auto emit = [&](char ch) noexcept -> bool {
        if (out == nullptr || outLen + 1u >= cap) {
            return false;
        }
        out[outLen++] = ch;
        out[outLen] = '\0';
        return true;
    };
    while (!cur.Eof()) {
        const unsigned char c = static_cast<unsigned char>(cur.data[cur.pos++]);
        if (c == '"') {
            return true;
        }
        if (c < 0x20u) {
            return false;
        }
        if (c == '\\') {
            if (cur.Eof()) {
                return false;
            }
            const char esc = cur.data[cur.pos++];
            switch (esc) {
                case '"': if (!emit('"')) return false; break;
                case '\\': if (!emit('\\')) return false; break;
                case '/': if (!emit('/')) return false; break;
                case 'b': if (!emit('\b')) return false; break;
                case 'f': if (!emit('\f')) return false; break;
                case 'n': if (!emit('\n')) return false; break;
                case 'r': if (!emit('\r')) return false; break;
                case 't': if (!emit('\t')) return false; break;
                case 'u': {
                    if (cur.pos + 4u > cur.size) {
                        return false;
                    }
                    uint32_t cp = 0u;
                    for (size_t i = 0u; i < 4u; ++i) {
                        const int d = WorkerHexDigit(cur.data[cur.pos++]);
                        if (d < 0) {
                            return false;
                        }
                        cp = (cp << 4u) | static_cast<uint32_t>(d);
                    }
                    if (cp == 0u || (cp >= 0xD800u && cp <= 0xDFFFu)) {
                        return false;
                    }
                    if (cp < 0x80u) {
                        if (!emit(static_cast<char>(cp))) return false;
                    } else if (cp < 0x800u) {
                        if (!emit(static_cast<char>(0xC0u | (cp >> 6u))) ||
                            !emit(static_cast<char>(0x80u | (cp & 0x3Fu)))) {
                            return false;
                        }
                    } else {
                        if (!emit(static_cast<char>(0xE0u | (cp >> 12u))) ||
                            !emit(static_cast<char>(0x80u | ((cp >> 6u) & 0x3Fu))) ||
                            !emit(static_cast<char>(0x80u | (cp & 0x3Fu)))) {
                            return false;
                        }
                    }
                    break;
                }
                default:
                    return false;
            }
        } else {
            if (!emit(static_cast<char>(c))) {
                return false;
            }
        }
    }
    return false;
}

[[nodiscard]] inline bool WorkerSkipNumber(WorkerJsonCursor& cur) noexcept {
    if (cur.Eof()) {
        return false;
    }
    if (cur.Peek() == '-') {
        ++cur.pos;
    }
    if (cur.Eof()) {
        return false;
    }
    if (cur.Peek() == '0') {
        ++cur.pos;
    } else if (cur.Peek() >= '1' && cur.Peek() <= '9') {
        while (!cur.Eof() && cur.Peek() >= '0' && cur.Peek() <= '9') {
            ++cur.pos;
        }
    } else {
        return false;
    }
    if (!cur.Eof() && cur.Peek() == '.') {
        ++cur.pos;
        if (cur.Eof() || cur.Peek() < '0' || cur.Peek() > '9') {
            return false;
        }
        while (!cur.Eof() && cur.Peek() >= '0' && cur.Peek() <= '9') {
            ++cur.pos;
        }
    }
    if (!cur.Eof() && (cur.Peek() == 'e' || cur.Peek() == 'E')) {
        ++cur.pos;
        if (!cur.Eof() && (cur.Peek() == '+' || cur.Peek() == '-')) {
            ++cur.pos;
        }
        if (cur.Eof() || cur.Peek() < '0' || cur.Peek() > '9') {
            return false;
        }
        while (!cur.Eof() && cur.Peek() >= '0' && cur.Peek() <= '9') {
            ++cur.pos;
        }
    }
    return true;
}

[[nodiscard]] inline bool WorkerSkipValue(WorkerJsonCursor& cur, uint32_t depth) noexcept {
    if (depth > kMaxWorkerJsonDepth) {
        return false;
    }
    cur.SkipWs();
    if (cur.Eof()) {
        return false;
    }
    const char c = cur.Peek();
    if (c == '"') {
        return WorkerSkipString(cur);
    }
    if (c == '{') {
        ++cur.pos;
        cur.SkipWs();
        if (!cur.Eof() && cur.Peek() == '}') {
            ++cur.pos;
            return true;
        }
        for (;;) {
            cur.SkipWs();
            if (!WorkerSkipString(cur)) {
                return false;
            }
            cur.SkipWs();
            if (cur.Eof() || cur.Peek() != ':') {
                return false;
            }
            ++cur.pos;
            if (!WorkerSkipValue(cur, depth + 1u)) {
                return false;
            }
            cur.SkipWs();
            if (cur.Eof()) {
                return false;
            }
            if (cur.Peek() == '}') {
                ++cur.pos;
                return true;
            }
            if (cur.Peek() != ',') {
                return false;
            }
            ++cur.pos;
        }
    }
    if (c == '[') {
        ++cur.pos;
        cur.SkipWs();
        if (!cur.Eof() && cur.Peek() == ']') {
            ++cur.pos;
            return true;
        }
        for (;;) {
            if (!WorkerSkipValue(cur, depth + 1u)) {
                return false;
            }
            cur.SkipWs();
            if (cur.Eof()) {
                return false;
            }
            if (cur.Peek() == ']') {
                ++cur.pos;
                return true;
            }
            if (cur.Peek() != ',') {
                return false;
            }
            ++cur.pos;
        }
    }
    if (c == 't') {
        if (cur.pos + 4u <= cur.size && memcmp(cur.data + cur.pos, "true", 4u) == 0) {
            cur.pos += 4u;
            return true;
        }
        return false;
    }
    if (c == 'f') {
        if (cur.pos + 5u <= cur.size && memcmp(cur.data + cur.pos, "false", 5u) == 0) {
            cur.pos += 5u;
            return true;
        }
        return false;
    }
    if (c == 'n') {
        if (cur.pos + 4u <= cur.size && memcmp(cur.data + cur.pos, "null", 4u) == 0) {
            cur.pos += 4u;
            return true;
        }
        return false;
    }
    return WorkerSkipNumber(cur);
}

enum class WorkerFieldLookup : uint8_t {
    Found = 0u,
    NotFound = 1u,
    Malformed = 2u,
};

[[nodiscard]] inline WorkerFieldLookup WorkerFindObjectField(StringView objJson, StringView targetKey,
                                                             StringView& outValue) noexcept {
    outValue = StringView();
    if (objJson.Data() == nullptr || objJson.IsEmpty() || objJson.ContainsEmbeddedNul() ||
        targetKey.Data() == nullptr || targetKey.IsEmpty() || targetKey.Size() >= 128u ||
        targetKey.ContainsEmbeddedNul()) {
        return WorkerFieldLookup::Malformed;
    }
    WorkerJsonCursor cur(objJson);
    cur.SkipWs();
    if (cur.Eof() || cur.Peek() != '{') {
        return WorkerFieldLookup::Malformed;
    }
    ++cur.pos;
    cur.SkipWs();
    if (!cur.Eof() && cur.Peek() == '}') {
        ++cur.pos;
        cur.SkipWs();
        return cur.Eof() ? WorkerFieldLookup::NotFound : WorkerFieldLookup::Malformed;
    }
    bool found = false;
    char keyBuf[128]{};
    for (;;) {
        cur.SkipWs();
        size_t keyLen = 0u;
        const size_t keyStart = cur.pos;
        bool parsedKey = WorkerParseStringInto(cur, keyBuf, sizeof(keyBuf), keyLen);
        if (!parsedKey) {
            // Rewind and skip long keys that cannot match short targetKey, while still validating JSON syntax.
            cur.pos = keyStart;
            if (!WorkerSkipString(cur)) {
                return WorkerFieldLookup::Malformed;
            }
            keyLen = 0u;
        }
        cur.SkipWs();
        if (cur.Eof() || cur.Peek() != ':') {
            return WorkerFieldLookup::Malformed;
        }
        ++cur.pos;
        cur.SkipWs();
        const size_t valStart = cur.pos;
        if (!WorkerSkipValue(cur, 1u)) {
            return WorkerFieldLookup::Malformed;
        }
        const size_t valEnd = cur.pos;
        if (parsedKey && StringView(keyBuf, keyLen) == targetKey) {
            if (found) {
                return WorkerFieldLookup::Malformed;
            }
            found = true;
            outValue = StringView(cur.data + valStart, valEnd - valStart);
        }
        cur.SkipWs();
        if (cur.Eof()) {
            return WorkerFieldLookup::Malformed;
        }
        if (cur.Peek() == '}') {
            ++cur.pos;
            cur.SkipWs();
            if (!cur.Eof()) {
                return WorkerFieldLookup::Malformed;
            }
            return found ? WorkerFieldLookup::Found : WorkerFieldLookup::NotFound;
        }
        if (cur.Peek() != ',') {
            return WorkerFieldLookup::Malformed;
        }
        ++cur.pos;
    }
}

[[nodiscard]] inline bool IsJsonNullSlice(StringView slice) noexcept {
    WorkerJsonCursor cur(slice);
    cur.SkipWs();
    if (cur.pos + 4u <= cur.size && memcmp(cur.data + cur.pos, "null", 4u) == 0) {
        cur.pos += 4u;
        cur.SkipWs();
        return cur.Eof();
    }
    return false;
}

} // namespace detail

// Validates an explicit non-negative worker thread count (fail-closed on huge >8, and on 0 when !allowZero).
[[nodiscard]] inline Result<int32_t> ValidateWorkerThreadCount(uint32_t requestedThreads,
                                                               bool allowZero = true) noexcept {
    if (!allowZero && requestedThreads == 0u) {
        return Result<int32_t>::Failure(detail::MakeWorkerConfigError(
            ErrorCode::InvalidArgument, "worker thread count must be >= 1 when inline-zero is disallowed", 13u));
    }
    if (requestedThreads > static_cast<uint32_t>(runtime2d::kMaxWorkerThreadCount)) {
        return Result<int32_t>::Failure(detail::MakeWorkerConfigError(
            ErrorCode::InvalidArgument, "worker thread count exceeds maximum supported cap (8)", 14u));
    }
    return Result<int32_t>::Success(static_cast<int32_t>(requestedThreads));
}

// Validates a ProjectConfig::workerThreadCount value (0..8 or kWorkerThreadsAuto == UINT32_MAX).
// Fails closed on any out-of-range or huge value instead of relying on unchecked integer conversion.
[[nodiscard]] inline Result<int32_t> ValidateProjectWorkerThreadCount(uint32_t rawWorkerThreadCount) noexcept {
    if (rawWorkerThreadCount == runtime2d::kWorkerThreadsAuto) {
        return Result<int32_t>::Success(static_cast<int32_t>(runtime2d::WorkerThreadPolicy::Auto));
    }
    return ValidateWorkerThreadCount(rawWorkerThreadCount, true);
}

// Validates a complete WorkerThreadConfig (policy bounds + non-zero bounded chunk sizes).
[[nodiscard]] inline Result<void> ValidateWorkerThreadConfig(const runtime2d::WorkerThreadConfig& cfg) noexcept {
    if (!IsValidWorkerPolicyValue(cfg.policy)) {
        return Result<void>::Failure(detail::MakeWorkerConfigError(
            ErrorCode::InvalidArgument,
            "invalid worker thread policy (expected Auto=-1, InlineZero=0, or 1..8)", 15u));
    }
    if (cfg.visibilityChunkSize < kMinWorkerChunkSize || cfg.visibilityChunkSize > kMaxWorkerChunkSize) {
        return Result<void>::Failure(detail::MakeWorkerConfigError(
            ErrorCode::InvalidArgument, "visibilityChunkSize out of range 1..65536", 15u));
    }
    if (cfg.transformChunkSize < kMinWorkerChunkSize || cfg.transformChunkSize > kMaxWorkerChunkSize) {
        return Result<void>::Failure(detail::MakeWorkerConfigError(
            ErrorCode::InvalidArgument, "transformChunkSize out of range 1..65536", 15u));
    }
    return Result<void>::Success();
}

// Parses a standalone JSON value for runtime.workerThreads:
//   - integer 0..8 -> outPolicy = 0..8
//   - string "auto" -> outPolicy = -1 (WorkerThreadPolicy::Auto)
// Rejects booleans, floats, negative integers (including -1/-2), out-of-range integers (>8),
// non-"auto" strings, null, arrays, objects, embedded NUL, and malformed JSON tokens.
[[nodiscard]] inline Result<void> ParseWorkerThreadsJsonValue(StringView valueJson, int32_t& outPolicy) noexcept {
    outPolicy = 0;
    if (valueJson.Data() == nullptr || valueJson.IsEmpty() || valueJson.ContainsEmbeddedNul()) {
        return Result<void>::Failure(
            detail::MakeWorkerConfigError(ErrorCode::InvalidArgument, "empty or invalid runtime.workerThreads value", 1u));
    }
    detail::WorkerJsonCursor cur(valueJson);
    cur.SkipWs();
    if (cur.Eof()) {
        return Result<void>::Failure(
            detail::MakeWorkerConfigError(ErrorCode::InvalidArgument, "empty runtime.workerThreads value", 1u));
    }
    const char first = cur.Peek();
    if (first == '"') {
        char strBuf[16]{};
        size_t strLen = 0u;
        if (!detail::WorkerParseStringInto(cur, strBuf, sizeof(strBuf), strLen)) {
            return Result<void>::Failure(detail::MakeWorkerConfigError(
                ErrorCode::InvalidArgument, "runtime.workerThreads string must be \"auto\"", 2u));
        }
        cur.SkipWs();
        if (!cur.Eof() || StringView(strBuf, strLen) != StringView("auto")) {
            return Result<void>::Failure(detail::MakeWorkerConfigError(
                ErrorCode::InvalidArgument, "runtime.workerThreads string must be \"auto\"", 3u));
        }
        outPolicy = static_cast<int32_t>(runtime2d::WorkerThreadPolicy::Auto);
        return Result<void>::Success();
    }
    if (first >= '0' && first <= '9') {
        int32_t val = 0;
        if (first == '0') {
            ++cur.pos;
            if (!cur.Eof() && cur.Peek() >= '0' && cur.Peek() <= '9') {
                return Result<void>::Failure(detail::MakeWorkerConfigError(
                    ErrorCode::InvalidArgument, "runtime.workerThreads rejects leading zeros", 4u));
            }
            val = 0;
        } else {
            while (!cur.Eof() && cur.Peek() >= '0' && cur.Peek() <= '9') {
                const int32_t d = static_cast<int32_t>(cur.Peek() - '0');
                if (val > 1000) {
                    return Result<void>::Failure(detail::MakeWorkerConfigError(
                        ErrorCode::InvalidArgument, "runtime.workerThreads integer out of range 0..8", 5u));
                }
                val = val * 10 + d;
                ++cur.pos;
            }
        }
        cur.SkipWs();
        // Reject fractional/scientific numbers (e.g. 2.0, 2.5, 1e1) and trailing tokens.
        if (!cur.Eof()) {
            return Result<void>::Failure(detail::MakeWorkerConfigError(
                ErrorCode::InvalidArgument, "runtime.workerThreads must be an exact integer 0..8 or \"auto\"", 6u));
        }
        if (val < 0 || val > runtime2d::kMaxWorkerThreadCount) {
            return Result<void>::Failure(detail::MakeWorkerConfigError(
                ErrorCode::InvalidArgument, "runtime.workerThreads integer out of range 0..8", 7u));
        }
        outPolicy = val;
        return Result<void>::Success();
    }
    return Result<void>::Failure(detail::MakeWorkerConfigError(
        ErrorCode::InvalidArgument, "runtime.workerThreads must be integer 0..8 or \"auto\"", 8u));
}

// Parses optional `"runtime": { "workerThreads": 0..8 | "auto" }` from build-manifest.json,
// nova.project.json, or content/bootstrap.pak. Defaults safely to defaultPolicy when absent.
[[nodiscard]] inline Result<ManifestWorkerThreadConfig> ParseManifestWorkerThreadConfig(
    StringView manifestJson,
    int32_t defaultPolicy = static_cast<int32_t>(runtime2d::WorkerThreadPolicy::Workers2)) noexcept {
    if (!IsValidWorkerPolicyValue(defaultPolicy)) {
        return Result<ManifestWorkerThreadConfig>::Failure(detail::MakeWorkerConfigError(
            ErrorCode::InvalidArgument,
            "invalid default worker thread policy (expected Auto=-1, InlineZero=0, or 1..8)", 9u));
    }
    Result<runtime2d::ResolvedWorkerThreadConfig> defaultResolved =
        runtime2d::ResolveWorkerThreadPolicy(defaultPolicy);
    if (defaultResolved.IsErr()) {
        return defaultResolved.GetError();
    }

    if (manifestJson.Data() == nullptr || manifestJson.IsEmpty() || manifestJson.ContainsEmbeddedNul()) {
        return Result<ManifestWorkerThreadConfig>::Failure(
            detail::MakeWorkerConfigError(ErrorCode::IncompatibleContent, "malformed manifest JSON document", 10u));
    }

    StringView runtimeSlice{};
    const detail::WorkerFieldLookup rtSt =
        detail::WorkerFindObjectField(manifestJson, StringView("runtime"), runtimeSlice);
    if (rtSt == detail::WorkerFieldLookup::Malformed) {
        return Result<ManifestWorkerThreadConfig>::Failure(
            detail::MakeWorkerConfigError(ErrorCode::IncompatibleContent, "malformed manifest JSON document", 10u));
    }

    ManifestWorkerThreadConfig out{};
    out.config.policy = defaultPolicy;
    out.resolved = defaultResolved.Value();

    if (rtSt == detail::WorkerFieldLookup::NotFound || detail::IsJsonNullSlice(runtimeSlice)) {
        return Result<ManifestWorkerThreadConfig>::Success(out);
    }

    detail::WorkerJsonCursor rtCur(runtimeSlice);
    rtCur.SkipWs();
    if (rtCur.Eof() || rtCur.Peek() != '{') {
        return Result<ManifestWorkerThreadConfig>::Failure(
            detail::MakeWorkerConfigError(ErrorCode::InvalidArgument, "manifest 'runtime' must be a JSON object", 11u));
    }
    out.hasRuntimeBlock = true;

    StringView wtSlice{};
    const detail::WorkerFieldLookup wtSt =
        detail::WorkerFindObjectField(runtimeSlice, StringView("workerThreads"), wtSlice);
    if (wtSt == detail::WorkerFieldLookup::Malformed) {
        return Result<ManifestWorkerThreadConfig>::Failure(
            detail::MakeWorkerConfigError(ErrorCode::IncompatibleContent, "malformed manifest 'runtime' object", 12u));
    }
    if (wtSt == detail::WorkerFieldLookup::NotFound) {
        return Result<ManifestWorkerThreadConfig>::Success(out);
    }

    int32_t parsedPolicy = 0;
    Result<void> parsed = ParseWorkerThreadsJsonValue(wtSlice, parsedPolicy);
    if (parsed.IsErr()) {
        return parsed.GetError();
    }
    Result<runtime2d::ResolvedWorkerThreadConfig> resolved = runtime2d::ResolveWorkerThreadPolicy(parsedPolicy);
    if (resolved.IsErr()) {
        return resolved.GetError();
    }

    out.hasWorkerThreads = true;
    out.config.policy = parsedPolicy;
    out.resolved = resolved.Value();
    return Result<ManifestWorkerThreadConfig>::Success(out);
}

// Deterministic target-platform resolution helper (explicitly models native vs Emscripten/WASM clamp-to-0).
// Fails closed on invalid policy (< -1 or > 8) or invalid zero hardwareConcurrency (0).
[[nodiscard]] inline Result<PlatformWorkerResolution> ResolveWorkerPolicyForTarget(
    int32_t policy, bool isEmscriptenWasm, uint32_t hardwareConcurrency) noexcept {
    if (!IsValidWorkerPolicyValue(policy)) {
        return Result<PlatformWorkerResolution>::Failure(detail::MakeWorkerConfigError(
            ErrorCode::InvalidArgument,
            "invalid worker thread policy (expected Auto=-1, InlineZero=0, or 1..8)", 16u));
    }
    if (hardwareConcurrency == 0u) {
        return Result<PlatformWorkerResolution>::Failure(detail::MakeWorkerConfigError(
            ErrorCode::InvalidArgument,
            "invalid hardwareConcurrency (expected >= 1)", 17u));
    }
    PlatformWorkerResolution out{};
    out.requestedPolicy = policy;
    out.hardwareConcurrency = hardwareConcurrency;
    out.valid = true;
    if (isEmscriptenWasm) {
        // Emscripten/WASM explicitly clamps to InlineZero (0) while recording requested policy honestly.
        out.effectiveWorkers = 0u;
        out.clampedForPlatform = (policy != static_cast<int32_t>(runtime2d::WorkerThreadPolicy::InlineZero));
        return Result<PlatformWorkerResolution>::Success(out);
    }
    const uint32_t available = hardwareConcurrency > 1u ? (hardwareConcurrency - 1u) : 0u;
    const uint32_t maxCap = static_cast<uint32_t>(runtime2d::kMaxWorkerThreadCount);
    const uint32_t capped = available > maxCap ? maxCap : available;
    if (policy == static_cast<int32_t>(runtime2d::WorkerThreadPolicy::Auto)) {
        out.effectiveWorkers = capped;
        out.clampedForPlatform = (available > maxCap) || (hardwareConcurrency <= 1u);
    } else if (policy == static_cast<int32_t>(runtime2d::WorkerThreadPolicy::InlineZero)) {
        out.effectiveWorkers = 0u;
        out.clampedForPlatform = false;
    } else {
        const uint32_t req = static_cast<uint32_t>(policy);
        out.effectiveWorkers = req > capped ? capped : req;
        out.clampedForPlatform = (req > capped);
    }
    return Result<PlatformWorkerResolution>::Success(out);
}

[[nodiscard]] inline size_t FormatWorkerStartupDiagnostics(char* outBuf, size_t outCap, int32_t requestedPolicy,
                                                           uint32_t activeWorkers, uint32_t hardwareConcurrency,
                                                           bool fromManifest, bool clampedForPlatform) noexcept {
    if (outBuf == nullptr || outCap == 0u) {
        return 0u;
    }
    char policyBuf[32]{};
    if (requestedPolicy == static_cast<int32_t>(runtime2d::WorkerThreadPolicy::Auto)) {
        snprintf(policyBuf, sizeof(policyBuf), "auto");
    } else if (IsValidWorkerPolicyValue(requestedPolicy)) {
        snprintf(policyBuf, sizeof(policyBuf), "%d", static_cast<int>(requestedPolicy));
    } else {
        snprintf(policyBuf, sizeof(policyBuf), "invalid(%d)", static_cast<int>(requestedPolicy));
    }
    const int n = snprintf(
        outBuf, outCap,
        "workerPolicy=%s activeWorkers=%u hwConcurrency=%u source=%s clamped=%d",
        policyBuf, static_cast<unsigned>(activeWorkers), static_cast<unsigned>(hardwareConcurrency),
        fromManifest ? "manifest" : "default", clampedForPlatform ? 1 : 0);
    if (n <= 0) {
        outBuf[0] = '\0';
        return 0u;
    }
    return static_cast<size_t>(n) < outCap ? static_cast<size_t>(n) : (outCap - 1u);
}

} // namespace nova::windows

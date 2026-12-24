#pragma once

#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <type_traits>

#include "diagnostics.hpp"
#include "hash/hash.hpp"
#include "text/string_view.hpp"

namespace nova::sust04 {

inline constexpr size_t kWireOffsetMagic = 0u;
inline constexpr size_t kWireOffsetVersion = 4u;
inline constexpr size_t kWireOffsetSessionId = 8u;
inline constexpr size_t kWireOffsetBuildId = 16u;
inline constexpr size_t kWireBuildIdSize = 64u;
inline constexpr size_t kWireOffsetActive = 80u;
inline constexpr size_t kWireOffsetCleanShutdown = 81u;
inline constexpr size_t kWireOffsetConfirmedCrash = 82u;
inline constexpr size_t kWireOffsetUserClose = 83u;
inline constexpr size_t kWireOffsetFirstErrorCode = 84u;
inline constexpr size_t kWireOffsetLastTick = 86u;
inline constexpr size_t kWireOffsetChecksum = 94u;
inline constexpr size_t kWireOffsetTrailer = 102u;
inline constexpr size_t kCrashMarkerWireSize = 106u;

static_assert(sizeof(diag::CrashMarkerRecord::buildId) == kWireBuildIdSize,
              "CrashMarkerRecord::buildId size drifted from wire format");
static_assert(sizeof(std::underlying_type_t<ErrorCode>) == sizeof(uint16_t),
              "ErrorCode underlying type must fit in wire uint16_t");
static_assert(kWireOffsetTrailer + sizeof(uint32_t) == kCrashMarkerWireSize,
              "CrashMarker wire layout size mismatch");
static_assert(std::is_trivially_copyable_v<diag::CrashMarkerRecord>,
              "CrashMarkerRecord must remain trivially copyable");

inline void WriteLeU16(uint8_t* dst, uint16_t v) noexcept {
    if (dst == nullptr) {
        return;
    }
    dst[0] = static_cast<uint8_t>(v & 0xFFu);
    dst[1] = static_cast<uint8_t>((v >> 8u) & 0xFFu);
}

inline void WriteLeU32(uint8_t* dst, uint32_t v) noexcept {
    if (dst == nullptr) {
        return;
    }
    dst[0] = static_cast<uint8_t>(v & 0xFFu);
    dst[1] = static_cast<uint8_t>((v >> 8u) & 0xFFu);
    dst[2] = static_cast<uint8_t>((v >> 16u) & 0xFFu);
    dst[3] = static_cast<uint8_t>((v >> 24u) & 0xFFu);
}

inline void WriteLeU64(uint8_t* dst, uint64_t v) noexcept {
    if (dst == nullptr) {
        return;
    }
    for (size_t i = 0u; i < 8u; ++i) {
        dst[i] = static_cast<uint8_t>((v >> (i * 8u)) & UINT64_C(0xFF));
    }
}

[[nodiscard]] inline uint16_t ReadLeU16(const uint8_t* src) noexcept {
    if (src == nullptr) {
        return 0u;
    }
    return static_cast<uint16_t>(static_cast<uint32_t>(src[0]) | (static_cast<uint32_t>(src[1]) << 8u));
}

[[nodiscard]] inline uint32_t ReadLeU32(const uint8_t* src) noexcept {
    if (src == nullptr) {
        return 0u;
    }
    return static_cast<uint32_t>(src[0]) | (static_cast<uint32_t>(src[1]) << 8u) |
           (static_cast<uint32_t>(src[2]) << 16u) | (static_cast<uint32_t>(src[3]) << 24u);
}

[[nodiscard]] inline uint64_t ReadLeU64(const uint8_t* src) noexcept {
    if (src == nullptr) {
        return 0u;
    }
    uint64_t v = 0u;
    for (size_t i = 0u; i < 8u; ++i) {
        v |= (static_cast<uint64_t>(src[i]) << (i * 8u));
    }
    return v;
}

// Explicit little-endian field-by-field encoding (no raw struct padding dumps, per CPP_STYLE §5).
// Layout (106 bytes):
//   [0..3]   magic (u32)
//   [4..7]   version (u32)
//   [8..15]  sessionId (u64)
//   [16..79] buildId (64 bytes, NUL-padded)
//   [80]     active (u8)
//   [81]     cleanShutdown (u8)
//   [82]     confirmedCrashFlag (u8)
//   [83]     userCloseSignalFlag (u8)
//   [84..85] firstErrorCode (u16)
//   [86..93] lastTick (u64)
//   [94..101] checksum (u64)
//   [102..105] wireTrailerMagic (u32, 0x54303453 "S40T")
inline constexpr uint32_t kWireTrailerMagic = 0x54303453u;

inline void EncodeCrashMarkerWire(const diag::CrashMarkerRecord& rec, uint8_t (&out)[kCrashMarkerWireSize]) noexcept {
    memset(out, 0, sizeof(out));
    WriteLeU32(out + kWireOffsetMagic, rec.magic);
    WriteLeU32(out + kWireOffsetVersion, rec.version);
    WriteLeU64(out + kWireOffsetSessionId, rec.sessionId);
    memcpy(out + kWireOffsetBuildId, rec.buildId, kWireBuildIdSize);
    out[kWireOffsetActive] = rec.active;
    out[kWireOffsetCleanShutdown] = rec.cleanShutdown;
    out[kWireOffsetConfirmedCrash] = rec.confirmedCrashFlag;
    out[kWireOffsetUserClose] = rec.userCloseSignalFlag;
    WriteLeU16(out + kWireOffsetFirstErrorCode, static_cast<uint16_t>(rec.firstErrorCode));
    WriteLeU64(out + kWireOffsetLastTick, rec.lastTick);
    WriteLeU64(out + kWireOffsetChecksum, rec.checksum);
    WriteLeU32(out + kWireOffsetTrailer, kWireTrailerMagic);
}

[[nodiscard]] inline bool DecodeCrashMarkerWire(const uint8_t* data, size_t size,
                                                diag::CrashMarkerRecord& outRec) noexcept {
    outRec = diag::CrashMarkerRecord{};
    if (data == nullptr || size != kCrashMarkerWireSize) {
        return false;
    }
    if (ReadLeU32(data + kWireOffsetTrailer) != kWireTrailerMagic) {
        return false;
    }
    outRec.magic = ReadLeU32(data + kWireOffsetMagic);
    outRec.version = ReadLeU32(data + kWireOffsetVersion);
    outRec.sessionId = ReadLeU64(data + kWireOffsetSessionId);
    memcpy(outRec.buildId, data + kWireOffsetBuildId, kWireBuildIdSize);
    outRec.active = data[kWireOffsetActive];
    outRec.cleanShutdown = data[kWireOffsetCleanShutdown];
    outRec.confirmedCrashFlag = data[kWireOffsetConfirmedCrash];
    outRec.userCloseSignalFlag = data[kWireOffsetUserClose];
    outRec.firstErrorCode = static_cast<ErrorCode>(ReadLeU16(data + kWireOffsetFirstErrorCode));
    outRec.lastTick = ReadLeU64(data + kWireOffsetLastTick);
    outRec.checksum = ReadLeU64(data + kWireOffsetChecksum);
    return true;
}

[[nodiscard]] inline bool ContainsSubstring(StringView haystack, const char* needle) noexcept {
    if (needle == nullptr) {
        return false;
    }
    if (needle[0] == '\0') {
        return true;
    }
    const size_t needleLen = strlen(needle);
    if (haystack.Data() == nullptr || needleLen > haystack.Size()) {
        return false;
    }
    const size_t maxStart = haystack.Size() - needleLen;
    for (size_t i = 0u; i <= maxStart; ++i) {
        if (memcmp(haystack.Data() + i, needle, needleLen) == 0) {
            return true;
        }
        if (i == maxStart) {
            break;
        }
    }
    return false;
}

// Compact all-category sensitive payload (< 360 bytes) that fits completely inside
// FailureCaptureBuffer (512 B) so every category is genuinely redacted (not truncated).
inline constexpr char kCompactSensitiveMessage[] =
        "Cookie: sid=SUST04_COOKIE_RAW_901; a=1\n"
        "url=https://svc_user:SUST04_URL_CRED_903@cdn.nova.example/pak/v1.nvp?ok=1 "
        "jwt=eyJhbGciOiJSUzI1NiJ9.eyJ1c2VyIjoiU1VTVDA0X0JBUkVfOTA1In0.SUST04_BARESIG_9050000 "
        "p=C:\\Users\\Sust04Alice\\save.dat m=/Users/sust04_carol/tok.key l=/home/sust04_dave/c.ini "
        "safe_tag=SUST04_SAFE_OK";

static_assert(sizeof(kCompactSensitiveMessage) - 1u < 360u,
              "kCompactSensitiveMessage must remain under 360 bytes");
static_assert(sizeof(kCompactSensitiveMessage) <= diag::FailureCaptureBuffer::kRedactedMessageCapacity,
              "kCompactSensitiveMessage must fit inside FailureCaptureBuffer::kRedactedMessageCapacity");

// Comprehensive redaction test payload covering Cookie, Set-Cookie, URL credentials,
// Bearer JWT, bare JWT, Windows/macOS/Linux/JSON/file:// local paths, password, card, and chat.
inline constexpr char kSensitiveCorpusMessage[] =
        "Crash at Cookie: sid=SUST04_COOKIE_RAW_901; role=admin\n"
        "Set-Cookie: auth=SUST04_SETCOOKIE_902; HttpOnly\n"
        "endpoint=https://svc_user:SUST04_URL_CRED_903@cdn.nova.example/pak/v1.nvp?ok=1 "
        "Authorization: Bearer eyJhbGciOiJIUzI1NiIsInR5cCI6IkpXVCJ9.eyJzdWIiOiJTVVNUMDRfSldUXzkwNCJ9.SUST04_JWTSIG_9040000 "
        "bare_jwt=eyJhbGciOiJSUzI1NiJ9.eyJ1c2VyIjoiU1VTVDA0X0JBUkVfOTA1In0.SUST04_BARESIG_9050000 "
        "win_path=C:\\Users\\Sust04Alice\\AppData\\Local\\save.dat "
        "json_path=\"C:\\\\Users\\\\Sust04Bob\\\\Documents\\\\key.bin\" "
        "mac_path=/Users/sust04_carol/Library/token.txt "
        "lin_path=/home/sust04_dave/.config/cred.ini "
        "uri_path=file:///Users/sust04_eve/private.pem "
        "password=SUST04_PASS_906 card=4532-9911-2233-4455 cvv=8429 "
        "chat_message=\"SUST04_CHAT_SECRET_907\" safe_tag=SUST04_SAFE_OK";

inline constexpr const char* kForbiddenSecretSubstrings[] = {
        "SUST04_COOKIE_RAW_901",
        "SUST04_SETCOOKIE_902",
        "SUST04_URL_CRED_903",
        "svc_user",
        "SUST04_JWTSIG_9040000",
        "eyJzdWIiOiJTVVNUMDRfSldUXzkwNCJ9",
        "SUST04_BARESIG_9050000",
        "eyJ1c2VyIjoiU1VTVDA0X0JBUkVfOTA1In0",
        "Sust04Alice",
        "Sust04Bob",
        "sust04_carol",
        "sust04_dave",
        "sust04_eve",
        "SUST04_PASS_906",
        "4532-9911-2233-4455",
        "8429",
        "SUST04_CHAT_SECRET_907",
};

[[nodiscard]] inline bool VerifyZeroSecretsPresent(StringView text) noexcept {
    for (const char* secret : kForbiddenSecretSubstrings) {
        if (ContainsSubstring(text, secret)) {
            return false;
        }
    }
    return true;
}

[[nodiscard]] inline uint64_t MixDigestU64(uint64_t h, uint64_t v) noexcept {
    uint8_t buf[8]{};
    WriteLeU64(buf, v);
    const uint64_t part = Fnv1a64(buf, sizeof(buf));
    return (h ^ (part + UINT64_C(0x9E3779B97F4A7C15) + (h << 6u) + (h >> 2u)));
}

[[nodiscard]] inline uint64_t MixDigestView(uint64_t h, StringView v) noexcept {
    const uint64_t part = Fnv1a64(v);
    return MixDigestU64(h, part);
}

} // namespace nova::sust04

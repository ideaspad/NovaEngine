#pragma once

#include <stddef.h>
#include <stdint.h>
#include <type_traits>

#include "sequence/error.hpp"
#include "sequence/span.hpp"
#include "text/string_view.hpp"

namespace nova::pkg {

inline constexpr size_t kSha256Size = 32;
inline constexpr size_t kSha512Size = 64;
inline constexpr size_t kEd25519PublicKeySize = 32;
inline constexpr size_t kEd25519SignatureSize = 64;
inline constexpr size_t kSha256HexLength = kSha256Size * 2u;
inline constexpr size_t kSha256HexBufferSize = kSha256HexLength + 1u;
inline constexpr size_t kEd25519PublicKeyHexLength = kEd25519PublicKeySize * 2u;
inline constexpr size_t kEd25519SignatureHexLength = kEd25519SignatureSize * 2u;
inline constexpr size_t kMaxKeyRingKeys = 16;
inline constexpr size_t kMaxRevokedDigests = 32;

static_assert(kSha256Size == 32u, "SHA-256 digest size must be 32 bytes");
static_assert(kSha512Size == 64u, "SHA-512 digest size must be 64 bytes");
static_assert(kEd25519PublicKeySize == 32u, "Ed25519 public key size must be 32 bytes");
static_assert(kEd25519SignatureSize == 64u, "Ed25519 signature size must be 64 bytes");
static_assert(kSha256HexLength == 64u && kSha256HexBufferSize == 65u, "SHA-256 hex buffer must be 64 chars + NUL");
static_assert(kEd25519PublicKeyHexLength == 64u && kEd25519SignatureHexLength == 128u,
              "Ed25519 hex lengths must be 64 and 128 ASCII chars");
static_assert(kMaxKeyRingKeys > 0u && kMaxRevokedDigests > 0u, "Key ring and revocation capacities must be positive");

struct Digest32 {
    uint8_t bytes[kSha256Size]{};

    [[nodiscard]] bool Equals(const Digest32& other) const noexcept;
    [[nodiscard]] bool IsZero() const noexcept;
};

struct Digest64 {
    uint8_t bytes[kSha512Size]{};
};

struct PublicKey32 {
    uint8_t bytes[kEd25519PublicKeySize]{};

    [[nodiscard]] bool Equals(const PublicKey32& other) const noexcept;
    [[nodiscard]] bool IsZero() const noexcept;
};

struct Signature64 {
    uint8_t bytes[kEd25519SignatureSize]{};
};

// Streaming SHA-256 context (FIPS 180-4, zero allocation).
class Sha256Hasher {
public:
    Sha256Hasher() noexcept { Reset(); }

    void Reset() noexcept;
    void Update(const void* data, size_t size) noexcept;
    void Update(Span<const uint8_t> data) noexcept { Update(data.Data(), data.Size()); }
    void Update(StringView text) noexcept { Update(text.Data(), text.Size()); }
    [[nodiscard]] Digest32 Finalize() noexcept;

private:
    void TransformBlock(const uint8_t block[64]) noexcept;

    uint32_t m_state[8]{};
    uint64_t m_bitCount = 0;
    uint8_t m_buffer[64]{};
    size_t m_bufferLen = 0;
};

[[nodiscard]] Digest32 ComputeSha256(Span<const uint8_t> data) noexcept;
[[nodiscard]] Digest64 ComputeSha512(Span<const uint8_t> data) noexcept;

// Hex encoding / decoding for 32-byte digests and keys (lowercase hex).
void FormatDigestHex(const Digest32& digest, char outHex[65]) noexcept;
[[nodiscard]] bool ParseHexBytes(StringView hex, uint8_t* outBytes, size_t expectedByteCount) noexcept;

// Constant-time byte comparison.
[[nodiscard]] bool ConstantTimeEquals(const uint8_t* lhs, const uint8_t* rhs, size_t length) noexcept;

// RFC 8032 Ed25519 asymmetric signature verification (strict canonical S < L and canonical Y < p).
[[nodiscard]] bool Ed25519Verify(const PublicKey32& publicKey,
                                 Span<const uint8_t> message,
                                 const Signature64& signature) noexcept;

// Streaming callback sink for zero-copy, zero-large-stack Ed25519 verification.
using ByteSinkFn = bool (*)(void* sinkCtx, const uint8_t* data, size_t size) noexcept;
using ByteFeedFn = bool (*)(void* userCtx, ByteSinkFn sink, void* sinkCtx) noexcept;

[[nodiscard]] bool Ed25519VerifyFed(const PublicKey32& publicKey,
                                    const Signature64& signature,
                                    ByteFeedFn feedFn,
                                    void* userCtx) noexcept;

struct KeyRingEntry {
    uint32_t keyId = 0;
    PublicKey32 publicKey{};
    uint32_t minSecurityVersion = 0;
    bool revoked = false;
    bool active = false;
};

enum class KeyVerifyStatus : uint8_t {
    Ok = 0,
    UnknownKey,
    KeyRevoked,
    InvalidSignature,
};

// Fixed-capacity built-in public key ring supporting key rotation and revocation.
class ReleaseKeyRing {
public:
    void Reset() noexcept;

    [[nodiscard]] ErrorCode RegisterKey(uint32_t keyId,
                                        const PublicKey32& publicKey,
                                        uint32_t minSecurityVersion = 0) noexcept;
    [[nodiscard]] ErrorCode RevokeKey(uint32_t keyId) noexcept;
    [[nodiscard]] ErrorCode RevokeContentDigest(const Digest32& contentDigest) noexcept;

    [[nodiscard]] bool IsKeyRevoked(uint32_t keyId) const noexcept;
    [[nodiscard]] bool IsContentRevoked(const Digest32& contentDigest) const noexcept;
    [[nodiscard]] size_t KeyCount() const noexcept { return m_keyCount; }
    [[nodiscard]] size_t RevokedContentCount() const noexcept { return m_revokedCount; }

    [[nodiscard]] const KeyRingEntry* FindKey(uint32_t keyId) const noexcept;
    [[nodiscard]] KeyVerifyStatus VerifyDetached(uint32_t keyId,
                                                 Span<const uint8_t> message,
                                                 const Signature64& signature) const noexcept;
    [[nodiscard]] KeyVerifyStatus VerifyDetachedFed(uint32_t keyId,
                                                    const Signature64& signature,
                                                    ByteFeedFn feedFn,
                                                    void* userCtx,
                                                    uint32_t* outMinSecurityVersion = nullptr) const noexcept;

private:
    KeyRingEntry m_keys[kMaxKeyRingKeys]{};
    size_t m_keyCount = 0;
    Digest32 m_revokedDigests[kMaxRevokedDigests]{};
    size_t m_revokedCount = 0;
};

// Pure constexpr boundary and hex/key validators (zero STL, zero ABI impact).
[[nodiscard]] constexpr bool IsAsciiHexDigit(char ch) noexcept {
    return (ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f') || (ch >= 'A' && ch <= 'F');
}

[[nodiscard]] constexpr bool IsValidHexEncodedLength(size_t hexLength, size_t expectedByteCount) noexcept {
    return expectedByteCount <= (SIZE_MAX / 2u) && hexLength == expectedByteCount * 2u;
}

[[nodiscard]] constexpr bool IsValidHexBytesView(StringView hex, size_t expectedByteCount) noexcept {
    if (!IsValidHexEncodedLength(hex.Size(), expectedByteCount)) {
        return false;
    }
    if (expectedByteCount > 0u && hex.Data() == nullptr) {
        return false;
    }
    for (size_t i = 0; i < hex.Size(); ++i) {
        if (!IsAsciiHexDigit(hex[i])) {
            return false;
        }
    }
    return true;
}

[[nodiscard]] constexpr bool IsValidKeyId(uint32_t keyId) noexcept {
    return keyId != 0u;
}

[[nodiscard]] constexpr bool IsValidKeyVerifyStatus(KeyVerifyStatus status) noexcept {
    switch (status) {
        case KeyVerifyStatus::Ok:
        case KeyVerifyStatus::UnknownKey:
        case KeyVerifyStatus::KeyRevoked:
        case KeyVerifyStatus::InvalidSignature:
            return true;
    }
    return false;
}

// Layout, enum, and boundary static_asserts (ABI stability guardrails).
static_assert(sizeof(Digest32) == kSha256Size && alignof(Digest32) == 1u && offsetof(Digest32, bytes) == 0u,
              "Digest32 must be a packed 32-byte value");
static_assert(std::is_standard_layout_v<Digest32> && std::is_trivially_copyable_v<Digest32>,
              "Digest32 must remain standard-layout and trivially copyable");
static_assert(sizeof(Digest64) == kSha512Size && alignof(Digest64) == 1u && offsetof(Digest64, bytes) == 0u,
              "Digest64 must be a packed 64-byte value");
static_assert(std::is_standard_layout_v<Digest64> && std::is_trivially_copyable_v<Digest64>,
              "Digest64 must remain standard-layout and trivially copyable");
static_assert(sizeof(PublicKey32) == kEd25519PublicKeySize && alignof(PublicKey32) == 1u &&
                  offsetof(PublicKey32, bytes) == 0u,
              "PublicKey32 must be a packed 32-byte value");
static_assert(std::is_standard_layout_v<PublicKey32> && std::is_trivially_copyable_v<PublicKey32>,
              "PublicKey32 must remain standard-layout and trivially copyable");
static_assert(sizeof(Signature64) == kEd25519SignatureSize && alignof(Signature64) == 1u &&
                  offsetof(Signature64, bytes) == 0u,
              "Signature64 must be a packed 64-byte value");
static_assert(std::is_standard_layout_v<Signature64> && std::is_trivially_copyable_v<Signature64>,
              "Signature64 must remain standard-layout and trivially copyable");
static_assert(std::is_standard_layout_v<KeyRingEntry> && std::is_trivially_copyable_v<KeyRingEntry>,
              "KeyRingEntry must remain standard-layout and trivially copyable");
static_assert(sizeof(KeyVerifyStatus) == 1u &&
                  static_cast<uint8_t>(KeyVerifyStatus::Ok) == 0u &&
                  static_cast<uint8_t>(KeyVerifyStatus::UnknownKey) == 1u &&
                  static_cast<uint8_t>(KeyVerifyStatus::KeyRevoked) == 2u &&
                  static_cast<uint8_t>(KeyVerifyStatus::InvalidSignature) == 3u,
              "KeyVerifyStatus wire values must remain stable");
static_assert(IsValidHexEncodedLength(64u, kSha256Size) && !IsValidHexEncodedLength(63u, kSha256Size) &&
                  !IsValidHexEncodedLength(0u, SIZE_MAX),
              "Hex length validator must enforce exact 2*N length without overflow");
static_assert(IsValidHexBytesView(StringView("0123456789abcdefABCDEF00", 24u), 12u) &&
                  !IsValidHexBytesView(StringView("0123456789abcdeg", 16u), 8u) &&
                  IsValidHexBytesView(StringView(), 0u),
              "Hex byte view validator must accept valid hex and reject invalid digits");
static_assert(!IsValidKeyId(0u) && IsValidKeyId(1u), "Key ID 0 must be rejected");
static_assert(IsValidKeyVerifyStatus(KeyVerifyStatus::Ok) &&
                  IsValidKeyVerifyStatus(KeyVerifyStatus::InvalidSignature) &&
                  !IsValidKeyVerifyStatus(static_cast<KeyVerifyStatus>(99u)),
              "KeyVerifyStatus validator must reject out-of-range values");

} // namespace nova::pkg

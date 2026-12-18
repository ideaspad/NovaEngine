#pragma once

#include <stddef.h>
#include <stdint.h>

#include "sequence/error.hpp"
#include "sequence/span.hpp"
#include "text/string_view.hpp"

namespace nova::pkg {

inline constexpr size_t kSha256Size = 32;
inline constexpr size_t kSha512Size = 64;
inline constexpr size_t kEd25519PublicKeySize = 32;
inline constexpr size_t kEd25519SignatureSize = 64;
inline constexpr size_t kMaxKeyRingKeys = 16;
inline constexpr size_t kMaxRevokedDigests = 32;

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

} // namespace nova::pkg

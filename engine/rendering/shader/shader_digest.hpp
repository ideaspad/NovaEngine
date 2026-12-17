#pragma once

#include <stddef.h>
#include <stdint.h>

#include "sequence/span.hpp"
#include "text/string_view.hpp"

namespace nova::shader {

inline constexpr size_t kSha256Size = 32;

struct Digest32 {
    uint8_t bytes[kSha256Size]{};

    [[nodiscard]] bool Equals(const Digest32& other) const noexcept;
    [[nodiscard]] bool IsZero() const noexcept;
    [[nodiscard]] bool operator==(const Digest32& other) const noexcept { return Equals(other); }
    [[nodiscard]] bool operator!=(const Digest32& other) const noexcept { return !Equals(other); }
};

// Streaming FIPS 180-4 SHA-256 hasher (zero heap allocation, zero STL).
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
[[nodiscard]] Digest32 ComputeSha256(const void* data, size_t size) noexcept;

// Lowercase hex formatting/parsing for 32-byte SHA-256 digests.
void FormatDigestHex(const Digest32& digest, char outHex[65]) noexcept;
[[nodiscard]] bool ParseDigestHex(StringView hex, Digest32& outDigest) noexcept;

} // namespace nova::shader

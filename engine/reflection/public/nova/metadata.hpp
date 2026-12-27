#pragma once

#include <stddef.h>
#include <stdint.h>

namespace nova::metadata {

// Fixed-width values for generated native adapters. The language bridge owns
// its own transport layout. Native object storage never enters this interface.
enum class Status : uint32_t {
    Ok = 0,
    Invalid = 1,
    Stale = 2,
    Conflict = 3,
    Capacity = 4,
    Denied = 5,
    Incompatible = 6,
    Failed = 7,
    Pending = 8,
    Unsupported = 9,
    Unavailable = 10,
    Cancelled = 11,
};

enum class Mismatch : uint32_t { None = 0, Version = 1, Signature = 2, Digest = 3 };

struct Result {
    Status status = Status::Ok;
    uint64_t field = 0;
    Mismatch mismatch = Mismatch::None;
};

struct Contract {
    uint32_t version = 0;
    uint64_t signature = 0;
    uint8_t digest[32]{};
};

// Compare the caller's own descriptor before exposing any entry or decoding data.
[[nodiscard]] constexpr Result Compare(const Contract& expected, const Contract& actual) noexcept {
    if (expected.version != actual.version) {
        return {Status::Incompatible, 0, Mismatch::Version};
    }
    if (expected.signature != actual.signature) {
        return {Status::Incompatible, 0, Mismatch::Signature};
    }
    for (size_t i = 0; i < sizeof(actual.digest); ++i) {
        if (expected.digest[i] != actual.digest[i]) {
            return {Status::Incompatible, 0, Mismatch::Digest};
        }
    }
    return {};
}

} // namespace nova::metadata

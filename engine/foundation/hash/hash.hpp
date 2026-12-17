#pragma once

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "../text/string_view.hpp"

namespace nova {

// Deterministic 64-bit hashing (HASH-01 foundations). The algorithm version is
// part of the replay contract; changing the mixing constants requires a new
// version rather than silently changing persisted fingerprints.
inline constexpr uint32_t kHashAlgorithmVersion = 1;

inline constexpr uint64_t kFnvOffsetBasis64 = UINT64_C(14695981039346656037);
inline constexpr uint64_t kFnvPrime64 = UINT64_C(1099511628211);

[[nodiscard]] inline constexpr uint64_t RotateLeft64(uint64_t value, uint32_t bits) noexcept {
    return (value << bits) | (value >> ((64u - bits) & 63u));
}

[[nodiscard]] inline constexpr uint64_t Mix64(uint64_t value) noexcept {
    value ^= value >> 30;
    value *= UINT64_C(0xBF58476D1CE4E5B9);
    value ^= value >> 27;
    value *= UINT64_C(0x94D049BB133111EB);
    value ^= value >> 31;
    return value;
}

[[nodiscard]] inline uint64_t Fnv1a64(const void* data, size_t size) noexcept {
    const unsigned char* bytes = static_cast<const unsigned char*>(data);
    uint64_t hash = kFnvOffsetBasis64;
    if (bytes == nullptr) {
        return hash;
    }
    for (size_t i = 0; i < size; ++i) {
        hash ^= static_cast<uint64_t>(bytes[i]);
        hash *= kFnvPrime64;
    }
    return hash;
}

[[nodiscard]] inline uint64_t Fnv1a64(StringView view) noexcept {
    return Fnv1a64(view.Data(), view.Size());
}

namespace detail {

inline constexpr uint64_t kXxhPrime1 = UINT64_C(11400714785074694791);
inline constexpr uint64_t kXxhPrime2 = UINT64_C(14029467366897019727);
inline constexpr uint64_t kXxhPrime3 = UINT64_C(1609587929392839161);
inline constexpr uint64_t kXxhPrime4 = UINT64_C(9650029242287828579);
inline constexpr uint64_t kXxhPrime5 = UINT64_C(2870177450012600261);

[[nodiscard]] inline uint64_t ReadLe64(const unsigned char* data) noexcept {
#if (defined(__BYTE_ORDER__) && defined(__ORDER_LITTLE_ENDIAN__) && (__BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__)) || \
    defined(_WIN32) || defined(__wasm__)
    uint64_t value = 0;
    memcpy(&value, data, sizeof(value));
    return value;
#else
    uint64_t value = 0;
    for (uint32_t i = 0; i < 8; ++i) {
        value |= static_cast<uint64_t>(data[i]) << (i * 8u);
    }
    return value;
#endif
}

[[nodiscard]] inline uint32_t ReadLe32(const unsigned char* data) noexcept {
#if (defined(__BYTE_ORDER__) && defined(__ORDER_LITTLE_ENDIAN__) && (__BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__)) || \
    defined(_WIN32) || defined(__wasm__)
    uint32_t value = 0;
    memcpy(&value, data, sizeof(value));
    return value;
#else
    uint32_t value = 0;
    for (uint32_t i = 0; i < 4; ++i) {
        value |= static_cast<uint32_t>(data[i]) << (i * 8u);
    }
    return value;
#endif
}

[[nodiscard]] inline uint64_t XxhAvalanche(uint64_t hash) noexcept {
    hash ^= hash >> 37;
    hash *= UINT64_C(0x165667919E3779F9);
    hash ^= hash >> 32;
    return hash;
}

[[nodiscard]] inline uint64_t XxhStripRound(uint64_t accumulator, uint64_t input) noexcept {
    accumulator += input * kXxhPrime2;
    accumulator = RotateLeft64(accumulator, 31);
    accumulator *= kXxhPrime1;
    return accumulator;
}

} // namespace detail

// XXH3-style deterministic 64-bit hash with explicit seed. Not claimed to be
// bit-identical to upstream xxHash; versioned as nova.kHashAlgorithmVersion=1.
[[nodiscard]] inline uint64_t Hash64(const void* data, size_t size, uint64_t seed = 0) noexcept {
    const unsigned char* bytes = static_cast<const unsigned char*>(data);
    uint64_t accumulator1 = seed + detail::kXxhPrime1 + detail::kXxhPrime2;
    uint64_t accumulator2 = seed + detail::kXxhPrime2;
    uint64_t accumulator3 = seed;
    uint64_t accumulator4 = seed - detail::kXxhPrime1;
    size_t offset = 0;
    if (bytes != nullptr) {
        while (offset + 32 <= size) {
            accumulator1 = detail::XxhStripRound(accumulator1, detail::ReadLe64(bytes + offset));
            accumulator2 = detail::XxhStripRound(accumulator2, detail::ReadLe64(bytes + offset + 8));
            accumulator3 = detail::XxhStripRound(accumulator3, detail::ReadLe64(bytes + offset + 16));
            accumulator4 = detail::XxhStripRound(accumulator4, detail::ReadLe64(bytes + offset + 24));
            offset += 32;
        }
    }
    uint64_t hash = RotateLeft64(accumulator1, 1) + RotateLeft64(accumulator2, 7) +
                    RotateLeft64(accumulator3, 12) + RotateLeft64(accumulator4, 18);
    hash += static_cast<uint64_t>(size) * detail::kXxhPrime1;
    if (bytes != nullptr) {
        while (offset + 8 <= size) {
            hash ^= detail::XxhStripRound(0, detail::ReadLe64(bytes + offset));
            hash = RotateLeft64(hash, 27) * detail::kXxhPrime1 + detail::kXxhPrime4;
            offset += 8;
        }
        if (offset + 4 <= size) {
            hash ^= static_cast<uint64_t>(detail::ReadLe32(bytes + offset)) * detail::kXxhPrime1;
            hash = RotateLeft64(hash, 23) * detail::kXxhPrime2 + detail::kXxhPrime3;
            offset += 4;
        }
        while (offset < size) {
            hash ^= static_cast<uint64_t>(bytes[offset]) * detail::kXxhPrime5;
            hash = RotateLeft64(hash, 11) * detail::kXxhPrime1;
            ++offset;
        }
    }
    return detail::XxhAvalanche(hash);
}

[[nodiscard]] inline uint64_t Hash64(StringView view, uint64_t seed = 0) noexcept {
    return Hash64(view.Data(), view.Size(), seed);
}

// Key hash overloads found by ordinary lookup or ADL. Custom persistent keys
// provide a HashKey overload next to their type (or specialize the map usage).
[[nodiscard]] inline uint64_t HashKey(uint64_t key) noexcept { return Mix64(key); }
[[nodiscard]] inline uint64_t HashKey(int64_t key) noexcept { return Mix64(static_cast<uint64_t>(key)); }
[[nodiscard]] inline uint64_t HashKey(uint32_t key) noexcept { return Mix64(static_cast<uint64_t>(key)); }
[[nodiscard]] inline uint64_t HashKey(int32_t key) noexcept {
    return Mix64(static_cast<uint64_t>(static_cast<int64_t>(key)));
}
[[nodiscard]] inline uint64_t HashKey(StringView key) noexcept { return Fnv1a64(key); }

} // namespace nova

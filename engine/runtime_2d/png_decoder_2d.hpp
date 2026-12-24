#pragma once

#include <stddef.h>
#include <stdint.h>

#include "memory/allocator.hpp"
#include "sequence/array.hpp"
#include "sequence/error.hpp"
#include "sequence/span.hpp"

namespace nova::runtime2d::detail {

inline constexpr uint32_t kMaxPngDimension = 4096u;
inline constexpr size_t kMaxPngFileBytes = 32u * 1024u * 1024u;
// Permits up to 4096x4096 RGBA8 scanlines including filter bytes (non-interlaced & Adam7).
inline constexpr size_t kMaxPngInflatedBytes = 64u * 1024u * 1024u + 8192u;

struct DecodedImageRGBA8 {
    uint32_t width = 0u;
    uint32_t height = 0u;
    Array<uint8_t> rgba;

    explicit DecodedImageRGBA8(AllocatorContext alloc) noexcept : rgba(alloc) {}
};

// Zero-STL RFC 1950/1951 + PNG (IHDR/PLTE/tRNS/IDAT/IEND, filters 0..4, non-interlaced & Adam7) decoder.
// Verifies PNG signature, strict chunk ordering/CRC32, zlib header/stream boundaries/Adler32,
// trailing-data rejection, and strict dimension/bomb/overflow bounds with OOM rollback.
[[nodiscard]] Result<DecodedImageRGBA8> DecodePngRGBA8(AllocatorContext alloc,
                                                       Span<const uint8_t> pngBytes) noexcept;

// Reads a binary file from disk into an AllocatorContext-managed buffer (max 32 MiB).
[[nodiscard]] Result<Array<uint8_t>> ReadBinaryFile(AllocatorContext alloc, const char* path) noexcept;

} // namespace nova::runtime2d::detail

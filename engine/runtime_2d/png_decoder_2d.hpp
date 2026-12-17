#pragma once

#include <stdint.h>

#include "memory/allocator.hpp"
#include "sequence/array.hpp"
#include "sequence/error.hpp"
#include "sequence/span.hpp"

namespace nova::runtime2d::detail {

struct DecodedImageRGBA8 {
    uint32_t width = 0u;
    uint32_t height = 0u;
    Array<uint8_t> rgba;

    explicit DecodedImageRGBA8(AllocatorContext alloc) noexcept : rgba(alloc) {}
};

// Zero-STL RFC 1950/1951 + PNG (IHDR/PLTE/tRNS/IDAT/IEND, filters 0..4, non-interlaced & Adam7) decoder.
// Verifies PNG signature, chunk CRC32, zlib header/Adler32, and strict dimension/buffer bounds.
[[nodiscard]] Result<DecodedImageRGBA8> DecodePngRGBA8(AllocatorContext alloc,
                                                       Span<const uint8_t> pngBytes) noexcept;

// Reads a binary file from disk into an AllocatorContext-managed buffer (max 32 MiB).
[[nodiscard]] Result<Array<uint8_t>> ReadBinaryFile(AllocatorContext alloc, const char* path) noexcept;

} // namespace nova::runtime2d::detail

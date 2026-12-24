#include "detail.hpp"
#if !defined(NOVA_SHIPPING) || !NOVA_SHIPPING
#include <limits.h>

namespace nova::probe::detail {
namespace {
struct Encoder {
    Array<uint8_t> out;
    bool ok = true;
    void Byte(uint32_t value) noexcept {
        ok = ok && out.TryPushBack(static_cast<uint8_t>(value));
    }
    void Big(uint32_t v) noexcept {
        Byte(v >> 24u);
        Byte(v >> 16u);
        Byte(v >> 8u);
        Byte(v);
    }
    void Chunk(uint32_t size, const char* tag) noexcept {
        Big(size);
        for (int i = 0; i < 4; ++i) {
            Byte(static_cast<uint8_t>(tag[i]));
        }
    }
    void End(uint32_t size) noexcept {
        if (!ok || out.Size() < static_cast<size_t>(size) + 4u) {
            ok = false;
            return;
        }
        uint32_t crc = UINT32_MAX;
        for (size_t i = out.Size() - static_cast<size_t>(size) - 4u; i < out.Size(); ++i) {
            crc ^= out.Data()[i];
            for (int j = 0; j < 8; ++j) {
                crc = (crc >> 1u) ^ ((crc & 1u) ? 0xedb88320u : 0u);
            }
        }
        Big(~crc);
    }
};
} // namespace
// One zlib stream with stored blocks. Scanlines use PNG filter 0, RGBA8.
Result<Array<uint8_t>> Png(AllocatorContext alloc, const Pixels& src) {
    if (!alloc.IsValid()) {
        return Fail(ErrorCode::InvalidArgument, "allocator");
    }
    if (!src.width || !src.height || src.width > kMaxCaptureDimension || src.height > kMaxCaptureDimension ||
        src.rgba.Data() == nullptr) {
        return Fail(ErrorCode::InvalidArgument, "RGBA8 size");
    }
    const uint64_t expectedRgbaBytes =
        static_cast<uint64_t>(src.width) * static_cast<uint64_t>(src.height) * 4ull;
    if (static_cast<uint64_t>(src.rgba.Size()) != expectedRgbaBytes) {
        return Fail(ErrorCode::InvalidArgument, "RGBA8 size");
    }
    const uint64_t stride = static_cast<uint64_t>(src.width) * 4ull + 1ull;
    const uint64_t raw = stride * static_cast<uint64_t>(src.height);
    const uint64_t blocks = (raw + 65534ull) / 65535ull;
    const uint64_t length64 = 6ull + raw + 5ull * blocks;
    const uint64_t totalBytes64 = 57ull + length64;
    if (length64 > 0x7FFFFFFFull || totalBytes64 > static_cast<uint64_t>(UINT32_MAX) ||
        totalBytes64 > static_cast<uint64_t>(SIZE_MAX)) {
        return Fail(ErrorCode::OutOfCapacity, "png size overflow");
    }
    const uint32_t length = static_cast<uint32_t>(length64);
    Encoder e{Array<uint8_t>(alloc)};
    if (!e.out.Reserve(static_cast<size_t>(totalBytes64))) {
        return Fail(ErrorCode::OutOfMemory, "png");
    }
    e.Big(0x89504e47u);
    e.Big(0x0d0a1a0au);
    e.Chunk(13u, "IHDR");
    e.Big(src.width);
    e.Big(src.height);
    e.Byte(8u);
    e.Byte(6u);
    e.Byte(0u);
    e.Byte(0u);
    e.Byte(0u);
    e.End(13u);
    e.Chunk(length, "IDAT");
    e.Byte(0x78u);
    e.Byte(1u);
    uint32_t a = 1u;
    uint32_t b = 0u;
    uint64_t at = 0u;
    uint64_t col = 0u;
    size_t pixel = 0u;
    while (at < raw) {
        const uint32_t n = (raw - at) < 65535ull ? static_cast<uint32_t>(raw - at) : 65535u;
        e.Byte(at + n == raw ? 1u : 0u);
        e.Byte(n);
        e.Byte(n >> 8u);
        e.Byte(~n);
        e.Byte((~n) >> 8u);
        for (uint32_t j = 0u; j < n; ++j, ++at) {
            uint32_t v = 0u;
            if (col != 0u) {
                v = src.rgba[pixel++];
            }
            if (++col == stride) {
                col = 0u;
            }
            e.Byte(v);
            a = (a + v) % 65521u;
            b = (b + a) % 65521u;
        }
    }
    e.Big((b << 16u) | a);
    e.End(length);
    e.Chunk(0u, "IEND");
    e.End(0u);
    if (!e.ok || pixel != src.rgba.Size() || e.out.Size() != static_cast<size_t>(totalBytes64)) {
        return Fail(ErrorCode::OutOfMemory, "png bytes");
    }
    return std::move(e.out);
}
} // namespace nova::probe::detail
#endif // !NOVA_SHIPPING

#include "detail.hpp"
#if !defined(NOVA_SHIPPING) || !NOVA_SHIPPING
namespace nova::probe::detail {
namespace {
struct Encoder {
    Array<uint8_t> out;
    bool ok = true;
    void Byte(unsigned value) {
        ok = ok && out.TryPushBack(uint8_t(value));
    }
    void Big(unsigned v) {
        Byte(v >> 24);
        Byte(v >> 16);
        Byte(v >> 8);
        Byte(v);
    }
    void Chunk(unsigned size, const char* tag) {
        Big(size);
        for (int i = 0; i < 4; ++i) {
            Byte(tag[i]);
        }
    }
    void End(unsigned size) {
        if (!ok) {
            return;
        }
        uint32_t crc = UINT32_MAX;
        for (size_t i = out.Size() - size - 4; i < out.Size(); ++i) {
            crc ^= out.Data()[i];
            for (int j = 0; j < 8; ++j) {
                crc = (crc >> 1) ^ ((crc & 1) ? 0xedb88320u : 0u);
            }
        }
        Big(~crc);
    }
};
} // namespace
// One zlib stream with stored blocks. Scanlines use PNG filter 0, RGBA8.
Result<Array<uint8_t>> Png(AllocatorContext alloc, const Pixels& src) {
    if (!src.width || !src.height || src.width > 4096 || src.height > 4096 ||
        src.rgba.Size() != static_cast<size_t>(src.width) * static_cast<size_t>(src.height) * 4u) {
        return Fail(ErrorCode::InvalidArgument, "RGBA8 size");
    }
    unsigned stride = src.width * 4u + 1u, raw = stride * src.height,
             length = 6u + raw + 5u * ((raw + 65534u) / 65535u);
    Encoder e{Array<uint8_t>(alloc)};
    if (!e.out.Reserve(57 + length)) {
        return Fail(ErrorCode::OutOfMemory, "png");
    }
    e.Big(0x89504e47);
    e.Big(0x0d0a1a0a);
    e.Chunk(13, "IHDR");
    e.Big(src.width);
    e.Big(src.height);
    e.Byte(8);
    e.Byte(6);
    e.Byte(0);
    e.Byte(0);
    e.Byte(0);
    e.End(13);
    e.Chunk(length, "IDAT");
    e.Byte(0x78);
    e.Byte(1);
    uint32_t a = 1, b = 0, at = 0, pixel = 0;
    while (at < raw) {
        unsigned n = raw - at < 65535 ? raw - at : 65535;
        e.Byte(at + n == raw);
        e.Byte(n);
        e.Byte(n >> 8);
        e.Byte(~n);
        e.Byte((~n) >> 8);
        for (unsigned j = 0; j < n; ++j, ++at) {
            unsigned v = at % stride ? src.rgba[pixel++] : 0;
            e.Byte(v);
            a = (a + v) % 65521;
            b = (b + a) % 65521;
        }
    }
    e.Big((b << 16) | a);
    e.End(length);
    e.Chunk(0, "IEND");
    e.End(0);
    if (!e.ok) {
        return Fail(ErrorCode::OutOfMemory, "png bytes");
    }
    return std::move(e.out);
}
} // namespace nova::probe::detail
#endif // !NOVA_SHIPPING

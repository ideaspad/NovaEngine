#include "png.hpp"

#include <new>
#include <objbase.h>
#include <wincodec.h>

namespace surface {
namespace {
constexpr uint32_t kMiB = 1024 * 1024;
constexpr uint32_t kFileBytes = 16 * kMiB;
constexpr uint32_t kBatchBytes = 64 * kMiB;
constexpr uint32_t kUploadBytes = 32 * kMiB;

uint32_t BigEndian(const uint8_t* p) noexcept {
    return (uint32_t{p[0]} << 24) | (uint32_t{p[1]} << 16) | (uint32_t{p[2]} << 8) | p[3];
}

// WIC may tolerate incomplete or corrupt chunks. Validate the PNG envelope
// before entering the codec so a damaged save cannot replace a valid texture.
struct PngCrc {
    uint32_t table[256]{};
    constexpr PngCrc() {
        for (uint32_t i = 0; i < 256; ++i) {
            uint32_t c = i;
            for (uint32_t bit = 0; bit < 8; ++bit) {
                c = (c >> 1) ^ ((c & 1) ? 0xedb88320u : 0u);
            }
            table[i] = c;
        }
    }
    uint32_t Compute(const uint8_t* p, uint32_t bytes) const noexcept {
        uint32_t c = UINT32_MAX;
        for (uint32_t i = 0; i < bytes; ++i) {
            c = (c >> 8) ^ table[(c ^ p[i]) & 255u];
        }
        return ~c;
    }
};

Code Inspect(Source png, uint32_t& width, uint32_t& height) noexcept {
    constexpr uint8_t signature[]{137, 80, 78, 71, 13, 10, 26, 10};
    static constexpr PngCrc crc;
    if (!png.data || png.bytes < 33 || png.bytes > kFileBytes ||
        memcmp(png.data, signature, sizeof(signature)) != 0) {
        return Code::Invalid;
    }
    bool data = false;
    bool closed = false;
    uint32_t offset = sizeof(signature);
    while (png.bytes - offset >= 12) {
        const uint32_t length = BigEndian(png.data + offset);
        if (length > png.bytes - offset - 12) {
            return Code::Invalid;
        }
        const uint8_t* type = png.data + offset + 4;
        if (crc.Compute(type, length + 4) != BigEndian(type + length + 4)) {
            return Code::Invalid;
        }
        for (uint32_t i = 0; i < 4; ++i) {
            if (!((type[i] >= 'A' && type[i] <= 'Z') || (type[i] >= 'a' && type[i] <= 'z'))) {
                return Code::Invalid;
            }
        }
        if (offset == sizeof(signature)) {
            if (memcmp(type, "IHDR", 4) || length != 13) {
                return Code::Invalid;
            }
            width = BigEndian(type + 4);
            height = BigEndian(type + 8);
            if (!width || !height) {
                return Code::Invalid;
            }
            if (width > 4096 || height > 4096 || uint64_t{width} * height * 4 > kUploadBytes) {
                return Code::Capacity;
            }
        } else if (!memcmp(type, "IDAT", 4)) {
            if (closed) {
                return Code::Invalid;
            }
            data = true;
        } else if (!memcmp(type, "IEND", 4)) {
            return data && !length && offset + 12 == png.bytes ? Code::Ok : Code::Invalid;
        } else {
            if (type[0] < 'a' && memcmp(type, "PLTE", 4)) {
                return Code::Invalid;
            }
            closed = data;
        }
        offset += length + 12;
    }
    return Code::Invalid;
}

template <typename T> struct Com {
    T* value = nullptr;
    Com() = default;
    Com(const Com&) = delete;
    Com& operator=(const Com&) = delete;
    ~Com() {
        if (value) {
            value->Release();
        }
    }
};

struct Apartment {
    const HRESULT status = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    Apartment() = default;
    Apartment(const Apartment&) = delete;
    Apartment& operator=(const Apartment&) = delete;
    ~Apartment() {
        if (SUCCEEDED(status)) {
            CoUninitialize();
        }
    }
};
} // namespace

Code Parse(const uint8_t* batch, uint32_t bytes, Source (&images)[kSlots], bool initial) noexcept {
    if (!batch || bytes < kSlots * sizeof(uint32_t)) {
        return Code::Invalid;
    }
    if (bytes > kBatchBytes) {
        return Code::Capacity;
    }
    uint32_t offset = 0;
    for (Source& image : images) {
        if (bytes - offset < sizeof(uint32_t)) {
            return Code::Invalid;
        }
        uint32_t size = 0;
        memcpy(&size, batch + offset, sizeof(size)); // unaligned little-endian Windows x64
        offset += sizeof(size);
        if (size > kFileBytes) {
            return Code::Capacity;
        }
        if (size > bytes - offset || (!size && initial)) {
            return Code::Invalid;
        }
        image = {batch + offset, size};
        offset += size;
    }
    return offset == bytes ? Code::Ok : Code::Invalid;
}

Code DecodePng(Source png, Pixels& pixels) noexcept {
    uint32_t width = 0;
    uint32_t height = 0;
    const Code checked = Inspect(png, width, height);
    if (checked != Code::Ok || pixels.rgba) {
        return pixels.rgba ? Code::Invalid : checked;
    }
    Apartment apartment;
    if (FAILED(apartment.status) && apartment.status != RPC_E_CHANGED_MODE) {
        return Code::Unavailable;
    }
    // IWICStream needs writable storage. Release all codec references before
    // destroying this copy. Restrict the decoder to Windows' PNG component.
    Pixels input;
    input.rgba = new (std::nothrow) uint8_t[png.bytes];
    if (!input.rgba) {
        return Code::Capacity;
    }
    memcpy(input.rgba, png.data, png.bytes);
    Com<IWICImagingFactory> factory;
    Com<IWICStream> stream;
    Com<IWICBitmapDecoder> decoder;
    Com<IWICBitmapFrameDecode> frame;
    Com<IWICFormatConverter> converter;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                                IID_PPV_ARGS(&factory.value))) ||
        FAILED(factory.value->CreateStream(&stream.value)) ||
        FAILED(stream.value->InitializeFromMemory(input.rgba, png.bytes)) ||
        FAILED(CoCreateInstance(CLSID_WICPngDecoder, nullptr, CLSCTX_INPROC_SERVER,
                                IID_PPV_ARGS(&decoder.value))) ||
        FAILED(factory.value->CreateFormatConverter(&converter.value))) {
        return Code::Unavailable;
    }
    UINT frames = 0;
    UINT w = 0;
    UINT h = 0;
    if (FAILED(decoder.value->Initialize(stream.value, WICDecodeMetadataCacheOnDemand)) ||
        FAILED(decoder.value->GetFrameCount(&frames)) || frames != 1 ||
        FAILED(decoder.value->GetFrame(0, &frame.value)) || FAILED(frame.value->GetSize(&w, &h)) ||
        w != width || h != height ||
        FAILED(converter.value->Initialize(frame.value, GUID_WICPixelFormat32bppRGBA, WICBitmapDitherTypeNone,
                                           nullptr, 0.0, WICBitmapPaletteTypeCustom))) {
        return Code::Invalid;
    }
    const uint32_t bytes = width * height * 4;
    uint8_t* rgba = new (std::nothrow) uint8_t[bytes];
    if (!rgba) {
        return Code::Capacity;
    }
    if (FAILED(converter.value->CopyPixels(nullptr, width * 4, bytes, rgba))) {
        delete[] rgba;
        return Code::Invalid;
    }
    pixels.rgba = rgba;
    pixels.width = width;
    pixels.height = height;
    pixels.bytes = bytes;
    return Code::Ok;
}
} // namespace surface

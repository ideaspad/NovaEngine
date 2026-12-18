#include "png_decoder_2d.hpp"

#include <stdio.h>
#include <string.h>
#include <utility>

namespace nova::runtime2d::detail {
namespace {

inline constexpr uint32_t kMaxPngDimension = 4096u;
inline constexpr size_t kMaxPngFileBytes = 32u * 1024u * 1024u;
inline constexpr size_t kMaxInflatedBytes = 64u * 1024u * 1024u;

[[nodiscard]] bool ResizeBytes(Array<uint8_t>& arr, size_t newSize) noexcept {
    if (newSize <= arr.Size()) {
        while (arr.Size() > newSize) {
            arr.PopBack();
        }
        return true;
    }
    if (!arr.Reserve(newSize)) {
        return false;
    }
    while (arr.Size() < newSize) {
        if (!arr.TryPushBack(0u)) {
            return false;
        }
    }
    return true;
}

[[nodiscard]] bool AppendBytes(Array<uint8_t>& arr, const uint8_t* src, size_t n) noexcept {
    if (n == 0u) {
        return true;
    }
    const size_t needed = arr.Size() + n;
    if (needed > arr.Capacity()) {
        size_t nextCap = arr.Capacity() > 0u ? arr.Capacity() * 2u : 1024u;
        while (nextCap < needed) {
            nextCap *= 2u;
        }
        if (!arr.Reserve(nextCap)) {
            return false;
        }
    }
    for (size_t i = 0u; i < n; ++i) {
        if (!arr.TryPushBack(src[i])) {
            return false;
        }
    }
    return true;
}

[[nodiscard]] Error MakePngError(ErrorCode code, const char* msg, uint32_t pos = 0u) noexcept {
    return Error{code, StringView("Runtime2D.PngDecoder"), StringView(msg), pos};
}

[[nodiscard]] uint32_t ReadBE32(const uint8_t* p) noexcept {
    return (static_cast<uint32_t>(p[0]) << 24u) | (static_cast<uint32_t>(p[1]) << 16u) |
           (static_cast<uint32_t>(p[2]) << 8u) | static_cast<uint32_t>(p[3]);
}

[[nodiscard]] uint16_t ReadBE16(const uint8_t* p) noexcept {
    return static_cast<uint16_t>((static_cast<uint16_t>(p[0]) << 8u) | static_cast<uint16_t>(p[1]));
}

[[nodiscard]] uint32_t ComputeCrc32(const uint8_t* data, size_t len) noexcept {
    uint32_t crc = 0xFFFFFFFFu;
    for (size_t i = 0u; i < len; ++i) {
        crc ^= static_cast<uint32_t>(data[i]);
        for (uint32_t bit = 0u; bit < 8u; ++bit) {
            const uint32_t mask = (crc & 1u) != 0u ? 0xEDB88320u : 0u;
            crc = (crc >> 1u) ^ mask;
        }
    }
    return ~crc;
}

[[nodiscard]] uint32_t ComputeAdler32(const uint8_t* data, size_t len) noexcept {
    uint32_t s1 = 1u;
    uint32_t s2 = 0u;
    constexpr uint32_t kMod = 65521u;
    for (size_t i = 0u; i < len; ++i) {
        s1 += data[i];
        if (s1 >= kMod) {
            s1 -= kMod;
        }
        s2 += s1;
        if (s2 >= kMod) {
            s2 -= kMod;
        }
    }
    return (s2 << 16u) | s1;
}

// ---- RFC 1951 DEFLATE Inflater (zero STL, bounded fixed tables) ----
struct BitReader {
    const uint8_t* data = nullptr;
    size_t size = 0u;
    size_t bytePos = 0u;
    uint32_t bitBuf = 0u;
    uint32_t bitCount = 0u;

    [[nodiscard]] bool EnsureBits(uint32_t n) noexcept {
        while (bitCount < n) {
            if (bytePos >= size) {
                return false;
            }
            bitBuf |= static_cast<uint32_t>(data[bytePos++]) << bitCount;
            bitCount += 8u;
        }
        return true;
    }

    [[nodiscard]] bool ReadBits(uint32_t n, uint32_t& out) noexcept {
        if (n == 0u) {
            out = 0u;
            return true;
        }
        if (!EnsureBits(n)) {
            return false;
        }
        out = bitBuf & ((1u << n) - 1u);
        bitBuf >>= n;
        bitCount -= n;
        return true;
    }

    void AlignToByte() noexcept {
        const uint32_t drop = bitCount & 7u;
        bitBuf >>= drop;
        bitCount -= drop;
    }

    [[nodiscard]] bool ReadAlignedBytes(uint8_t* dst, size_t n) noexcept {
        AlignToByte();
        for (size_t i = 0u; i < n; ++i) {
            uint32_t b = 0u;
            if (!ReadBits(8u, b)) {
                return false;
            }
            dst[i] = static_cast<uint8_t>(b);
        }
        return true;
    }
};

struct HuffmanTable {
    static constexpr uint32_t kMaxBits = 15u;
    static constexpr uint32_t kMaxSymbols = 288u;

    uint16_t count[kMaxBits + 1u]{};
    uint16_t symbol[kMaxSymbols]{};
    uint32_t maxLen = 0u;

    [[nodiscard]] bool Build(const uint8_t* lengths, uint32_t numSymbols) noexcept {
        if (numSymbols == 0u || numSymbols > kMaxSymbols) {
            return false;
        }
        memset(count, 0, sizeof(count));
        maxLen = 0u;
        for (uint32_t i = 0u; i < numSymbols; ++i) {
            if (lengths[i] > kMaxBits) {
                return false;
            }
            ++count[lengths[i]];
            if (lengths[i] > maxLen) {
                maxLen = lengths[i];
            }
        }
        if (count[0] == numSymbols) {
            return true; // All zero-length table (valid for unused distance tree in some encoders)
        }
        int32_t left = 1;
        for (uint32_t len = 1u; len <= kMaxBits; ++len) {
            left <<= 1;
            left -= static_cast<int32_t>(count[len]);
            if (left < 0) {
                return false; // Over-subscribed tree
            }
        }
        uint16_t offsets[kMaxBits + 1u]{};
        offsets[1] = 0u;
        for (uint32_t len = 1u; len < kMaxBits; ++len) {
            offsets[len + 1u] = static_cast<uint16_t>(offsets[len] + count[len]);
        }
        for (uint32_t sym = 0u; sym < numSymbols; ++sym) {
            const uint8_t len = lengths[sym];
            if (len != 0u) {
                symbol[offsets[len]++] = static_cast<uint16_t>(sym);
            }
        }
        return true;
    }

    [[nodiscard]] bool Decode(BitReader& br, uint32_t& outSym) const noexcept {
        int32_t code = 0;
        int32_t first = 0;
        int32_t index = 0;
        for (uint32_t len = 1u; len <= maxLen; ++len) {
            uint32_t bit = 0u;
            if (!br.ReadBits(1u, bit)) {
                return false;
            }
            code |= static_cast<int32_t>(bit);
            const int32_t cnt = static_cast<int32_t>(count[len]);
            if (code - cnt < first) {
                outSym = symbol[index + (code - first)];
                return true;
            }
            index += cnt;
            first += cnt;
            first <<= 1;
            code <<= 1;
        }
        return false;
    }
};

void BuildFixedTables(HuffmanTable& litLen, HuffmanTable& dist) noexcept {
    uint8_t llLens[288]{};
    for (uint32_t i = 0u; i <= 143u; ++i) llLens[i] = 8u;
    for (uint32_t i = 144u; i <= 255u; ++i) llLens[i] = 9u;
    for (uint32_t i = 256u; i <= 279u; ++i) llLens[i] = 7u;
    for (uint32_t i = 280u; i <= 287u; ++i) llLens[i] = 8u;
    (void)litLen.Build(llLens, 288u);

    uint8_t dLens[32]{};
    for (uint32_t i = 0u; i < 32u; ++i) dLens[i] = 5u;
    (void)dist.Build(dLens, 32u);
}

[[nodiscard]] bool DecodeHuffmanBlock(BitReader& br, const HuffmanTable& litLen, const HuffmanTable& dist,
                                      Array<uint8_t>& out, size_t maxExpected) noexcept {
    static constexpr uint16_t kLenBase[29] = {3,  4,  5,  6,  7,  8,  9,  10, 11,  13,  15,  17,  19,  23, 27,
                                              31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
    static constexpr uint8_t kLenExtra[29] = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2,
                                              2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
    static constexpr uint16_t kDistBase[30] = {1,    2,    3,    4,    5,    7,    9,    13,    17,    25,
                                               33,   49,   65,   97,   129,  193,  257,  385,   513,   769,
                                               1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577};
    static constexpr uint8_t kDistExtra[30] = {0, 0, 0, 0, 1, 1, 2, 2,  3,  3,  4,  4,  5,  5,  6,
                                               6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13};

    for (;;) {
        uint32_t sym = 0u;
        if (!litLen.Decode(br, sym)) {
            return false;
        }
        if (sym < 256u) {
            if (out.Size() >= maxExpected) {
                return false;
            }
            if (!out.TryPushBack(static_cast<uint8_t>(sym))) {
                return false;
            }
        } else if (sym == 256u) {
            return true;
        } else {
            if (sym > 285u) {
                return false;
            }
            const uint32_t lenIdx = sym - 257u;
            uint32_t extra = 0u;
            if (!br.ReadBits(kLenExtra[lenIdx], extra)) {
                return false;
            }
            const uint32_t matchLen = static_cast<uint32_t>(kLenBase[lenIdx]) + extra;

            uint32_t dSym = 0u;
            if (!dist.Decode(br, dSym) || dSym >= 30u) {
                return false;
            }
            uint32_t dExtra = 0u;
            if (!br.ReadBits(kDistExtra[dSym], dExtra)) {
                return false;
            }
            const uint32_t distance = static_cast<uint32_t>(kDistBase[dSym]) + dExtra;
            if (distance == 0u || distance > out.Size()) {
                return false;
            }
            if (matchLen > maxExpected - out.Size()) {
                return false;
            }
            for (uint32_t i = 0u; i < matchLen; ++i) {
                const uint8_t b = out.Data()[out.Size() - distance];
                if (!out.TryPushBack(b)) {
                    return false;
                }
            }
        }
    }
}

[[nodiscard]] Result<Array<uint8_t>> InflateZlib(AllocatorContext alloc, Span<const uint8_t> zlibBytes,
                                                 size_t expectedSize) noexcept {
    if (zlibBytes.Size() < 6u) {
        return Result<Array<uint8_t>>::Failure(MakePngError(ErrorCode::InvalidEncoding, "zlib stream too short", 10u));
    }
    if (expectedSize == 0u || expectedSize > kMaxInflatedBytes) {
        return Result<Array<uint8_t>>::Failure(MakePngError(ErrorCode::OutOfCapacity, "inflated size out of range", 11u));
    }

    const uint8_t cmf = zlibBytes[0];
    const uint8_t flg = zlibBytes[1];
    if ((cmf & 0x0Fu) != 8u || (cmf >> 4u) > 7u) {
        return Result<Array<uint8_t>>::Failure(MakePngError(ErrorCode::InvalidEncoding, "invalid zlib CMF", 12u));
    }
    if (((static_cast<uint32_t>(cmf) << 8u) | static_cast<uint32_t>(flg)) % 31u != 0u) {
        return Result<Array<uint8_t>>::Failure(MakePngError(ErrorCode::InvalidEncoding, "zlib header check failed", 13u));
    }
    if ((flg & 0x20u) != 0u) {
        return Result<Array<uint8_t>>::Failure(MakePngError(ErrorCode::UnsupportedPlatform, "preset zlib dict unsupported", 14u));
    }

    Array<uint8_t> out(alloc);
    if (!out.Reserve(expectedSize)) {
        return Result<Array<uint8_t>>::Failure(MakePngError(ErrorCode::OutOfMemory, "inflate buffer OOM", 15u));
    }

    BitReader br{};
    br.data = zlibBytes.Data() + 2u;
    br.size = zlibBytes.Size() - 6u; // Reserve trailing 4-byte Adler-32

    bool bfinal = false;
    while (!bfinal) {
        uint32_t finalBit = 0u;
        uint32_t btype = 0u;
        if (!br.ReadBits(1u, finalBit) || !br.ReadBits(2u, btype)) {
            return Result<Array<uint8_t>>::Failure(MakePngError(ErrorCode::InvalidEncoding, "truncated DEFLATE block header", 16u));
        }
        bfinal = (finalBit != 0u);

        if (btype == 0u) {
            uint8_t hdr[4]{};
            if (!br.ReadAlignedBytes(hdr, 4u)) {
                return Result<Array<uint8_t>>::Failure(MakePngError(ErrorCode::InvalidEncoding, "truncated stored block", 17u));
            }
            const uint16_t len = static_cast<uint16_t>(hdr[0] | (static_cast<uint16_t>(hdr[1]) << 8u));
            const uint16_t nlen = static_cast<uint16_t>(hdr[2] | (static_cast<uint16_t>(hdr[3]) << 8u));
            if (static_cast<uint16_t>(len ^ 0xFFFFu) != nlen) {
                return Result<Array<uint8_t>>::Failure(MakePngError(ErrorCode::InvalidEncoding, "corrupt stored block length", 18u));
            }
            if (len > expectedSize - out.Size()) {
                return Result<Array<uint8_t>>::Failure(MakePngError(ErrorCode::InvalidEncoding, "stored block exceeds output", 19u));
            }
            for (uint16_t i = 0u; i < len; ++i) {
                uint32_t b = 0u;
                if (!br.ReadBits(8u, b) || !out.TryPushBack(static_cast<uint8_t>(b))) {
                    return Result<Array<uint8_t>>::Failure(MakePngError(ErrorCode::InvalidEncoding, "truncated stored payload", 20u));
                }
            }
        } else if (btype == 1u) {
            HuffmanTable litLen{};
            HuffmanTable dist{};
            BuildFixedTables(litLen, dist);
            if (!DecodeHuffmanBlock(br, litLen, dist, out, expectedSize)) {
                return Result<Array<uint8_t>>::Failure(MakePngError(ErrorCode::InvalidEncoding, "fixed Huffman decode failed", 21u));
            }
        } else if (btype == 2u) {
            uint32_t hlit = 0u;
            uint32_t hdist = 0u;
            uint32_t hclen = 0u;
            if (!br.ReadBits(5u, hlit) || !br.ReadBits(5u, hdist) || !br.ReadBits(4u, hclen)) {
                return Result<Array<uint8_t>>::Failure(MakePngError(ErrorCode::InvalidEncoding, "truncated dynamic header", 22u));
            }
            hlit += 257u;
            hdist += 1u;
            hclen += 4u;
            if (hlit > 286u || hdist > 30u) {
                return Result<Array<uint8_t>>::Failure(MakePngError(ErrorCode::InvalidEncoding, "invalid dynamic table sizes", 23u));
            }

            static constexpr uint8_t kCodeLenOrder[19] = {16, 17, 18, 0, 8,  7, 9,  6, 10, 5,
                                                          11, 4,  12, 3, 13, 2, 14, 1, 15};
            uint8_t codeLenLens[19]{};
            for (uint32_t i = 0u; i < hclen; ++i) {
                uint32_t v = 0u;
                if (!br.ReadBits(3u, v)) {
                    return Result<Array<uint8_t>>::Failure(MakePngError(ErrorCode::InvalidEncoding, "truncated code-length table", 24u));
                }
                codeLenLens[kCodeLenOrder[i]] = static_cast<uint8_t>(v);
            }
            HuffmanTable clTable{};
            if (!clTable.Build(codeLenLens, 19u)) {
                return Result<Array<uint8_t>>::Failure(MakePngError(ErrorCode::InvalidEncoding, "invalid code-length Huffman tree", 25u));
            }

            uint8_t allLens[286u + 30u]{};
            const uint32_t totalCodes = hlit + hdist;
            uint32_t idx = 0u;
            while (idx < totalCodes) {
                uint32_t sym = 0u;
                if (!clTable.Decode(br, sym)) {
                    return Result<Array<uint8_t>>::Failure(MakePngError(ErrorCode::InvalidEncoding, "corrupt dynamic code length", 26u));
                }
                if (sym < 16u) {
                    allLens[idx++] = static_cast<uint8_t>(sym);
                } else if (sym == 16u) {
                    uint32_t rep = 0u;
                    if (idx == 0u || !br.ReadBits(2u, rep)) {
                        return Result<Array<uint8_t>>::Failure(MakePngError(ErrorCode::InvalidEncoding, "invalid repeat-16", 27u));
                    }
                    rep += 3u;
                    const uint8_t prev = allLens[idx - 1u];
                    if (idx + rep > totalCodes) {
                        return Result<Array<uint8_t>>::Failure(MakePngError(ErrorCode::InvalidEncoding, "repeat-16 overflow", 28u));
                    }
                    for (uint32_t r = 0u; r < rep; ++r) {
                        allLens[idx++] = prev;
                    }
                } else if (sym == 17u) {
                    uint32_t rep = 0u;
                    if (!br.ReadBits(3u, rep)) {
                        return Result<Array<uint8_t>>::Failure(MakePngError(ErrorCode::InvalidEncoding, "invalid repeat-17", 29u));
                    }
                    rep += 3u;
                    if (idx + rep > totalCodes) {
                        return Result<Array<uint8_t>>::Failure(MakePngError(ErrorCode::InvalidEncoding, "repeat-17 overflow", 30u));
                    }
                    for (uint32_t r = 0u; r < rep; ++r) {
                        allLens[idx++] = 0u;
                    }
                } else if (sym == 18u) {
                    uint32_t rep = 0u;
                    if (!br.ReadBits(7u, rep)) {
                        return Result<Array<uint8_t>>::Failure(MakePngError(ErrorCode::InvalidEncoding, "invalid repeat-18", 31u));
                    }
                    rep += 11u;
                    if (idx + rep > totalCodes) {
                        return Result<Array<uint8_t>>::Failure(MakePngError(ErrorCode::InvalidEncoding, "repeat-18 overflow", 32u));
                    }
                    for (uint32_t r = 0u; r < rep; ++r) {
                        allLens[idx++] = 0u;
                    }
                } else {
                    return Result<Array<uint8_t>>::Failure(MakePngError(ErrorCode::InvalidEncoding, "invalid code-length symbol", 33u));
                }
            }

            HuffmanTable litLen{};
            HuffmanTable dist{};
            if (!litLen.Build(allLens, hlit) || !dist.Build(allLens + hlit, hdist)) {
                return Result<Array<uint8_t>>::Failure(MakePngError(ErrorCode::InvalidEncoding, "invalid dynamic Huffman trees", 34u));
            }
            if (!DecodeHuffmanBlock(br, litLen, dist, out, expectedSize)) {
                return Result<Array<uint8_t>>::Failure(MakePngError(ErrorCode::InvalidEncoding, "dynamic Huffman decode failed", 35u));
            }
        } else {
            return Result<Array<uint8_t>>::Failure(MakePngError(ErrorCode::InvalidEncoding, "reserved DEFLATE block type 3", 36u));
        }
    }

    if (out.Size() != expectedSize) {
        return Result<Array<uint8_t>>::Failure(MakePngError(ErrorCode::InvalidEncoding, "inflated byte count mismatch", 37u));
    }

    const uint32_t expectedAdler = ReadBE32(zlibBytes.Data() + zlibBytes.Size() - 4u);
    const uint32_t actualAdler = ComputeAdler32(out.Data(), out.Size());
    if (actualAdler != expectedAdler) {
        return Result<Array<uint8_t>>::Failure(MakePngError(ErrorCode::InvalidEncoding, "zlib Adler-32 checksum mismatch", 38u));
    }
    return Result<Array<uint8_t>>::Success(std::move(out));
}

[[nodiscard]] uint8_t PaethPredictor(uint8_t a, uint8_t b, uint8_t c) noexcept {
    const int32_t ia = static_cast<int32_t>(a);
    const int32_t ib = static_cast<int32_t>(b);
    const int32_t ic = static_cast<int32_t>(c);
    const int32_t p = ia + ib - ic;
    const int32_t pa = p >= ia ? (p - ia) : (ia - p);
    const int32_t pb = p >= ib ? (p - ib) : (ib - p);
    const int32_t pc = p >= ic ? (p - ic) : (ic - p);
    if (pa <= pb && pa <= pc) {
        return a;
    }
    if (pb <= pc) {
        return b;
    }
    return c;
}

[[nodiscard]] uint32_t ChannelCountForColorType(uint8_t colorType) noexcept {
    switch (colorType) {
        case 0u: return 1u; // Grayscale
        case 2u: return 3u; // Truecolor RGB
        case 3u: return 1u; // Indexed palette
        case 4u: return 2u; // Grayscale + Alpha
        case 6u: return 4u; // Truecolor RGBA
        default: return 0u;
    }
}

[[nodiscard]] bool IsSupportedBitDepth(uint8_t colorType, uint8_t bitDepth) noexcept {
    switch (colorType) {
        case 0u: return bitDepth == 1u || bitDepth == 2u || bitDepth == 4u || bitDepth == 8u || bitDepth == 16u;
        case 2u: return bitDepth == 8u || bitDepth == 16u;
        case 3u: return bitDepth == 1u || bitDepth == 2u || bitDepth == 4u || bitDepth == 8u;
        case 4u: return bitDepth == 8u || bitDepth == 16u;
        case 6u: return bitDepth == 8u || bitDepth == 16u;
        default: return false;
    }
}

[[nodiscard]] size_t ScanlineBytes(uint32_t width, uint8_t colorType, uint8_t bitDepth) noexcept {
    const size_t bitsPerPixel = static_cast<size_t>(ChannelCountForColorType(colorType)) * static_cast<size_t>(bitDepth);
    return (static_cast<size_t>(width) * bitsPerPixel + 7u) / 8u;
}

[[nodiscard]] bool UnfilterPass(const uint8_t* filtered, uint32_t passW, uint32_t passH, uint32_t bpp,
                                size_t rowBytes, uint8_t* outRaw) noexcept {
    for (uint32_t y = 0u; y < passH; ++y) {
        const uint8_t* srcRow = filtered + static_cast<size_t>(y) * (rowBytes + 1u);
        const uint8_t filterType = srcRow[0];
        const uint8_t* in = srcRow + 1u;
        uint8_t* dst = outRaw + static_cast<size_t>(y) * rowBytes;
        const uint8_t* prev = y > 0u ? (outRaw + static_cast<size_t>(y - 1u) * rowBytes) : nullptr;
        (void)passW;

        switch (filterType) {
            case 0u:
                memcpy(dst, in, rowBytes);
                break;
            case 1u:
                for (size_t i = 0u; i < rowBytes; ++i) {
                    const uint8_t left = i >= bpp ? dst[i - bpp] : 0u;
                    dst[i] = static_cast<uint8_t>(in[i] + left);
                }
                break;
            case 2u:
                for (size_t i = 0u; i < rowBytes; ++i) {
                    const uint8_t up = prev != nullptr ? prev[i] : 0u;
                    dst[i] = static_cast<uint8_t>(in[i] + up);
                }
                break;
            case 3u:
                for (size_t i = 0u; i < rowBytes; ++i) {
                    const uint8_t left = i >= bpp ? dst[i - bpp] : 0u;
                    const uint8_t up = prev != nullptr ? prev[i] : 0u;
                    dst[i] = static_cast<uint8_t>(in[i] + ((static_cast<uint32_t>(left) + static_cast<uint32_t>(up)) >> 1u));
                }
                break;
            case 4u:
                for (size_t i = 0u; i < rowBytes; ++i) {
                    const uint8_t left = i >= bpp ? dst[i - bpp] : 0u;
                    const uint8_t up = prev != nullptr ? prev[i] : 0u;
                    const uint8_t upLeft = (prev != nullptr && i >= bpp) ? prev[i - bpp] : 0u;
                    dst[i] = static_cast<uint8_t>(in[i] + PaethPredictor(left, up, upLeft));
                }
                break;
            default:
                return false;
        }
    }
    return true;
}

struct PaletteAndTrns {
    uint8_t palette[256u * 3u]{};
    uint32_t paletteCount = 0u;
    uint8_t trnsAlpha[256u]{};
    uint32_t trnsCount = 0u;
    bool hasColorKey = false;
    uint16_t keyR = 0u;
    uint16_t keyG = 0u;
    uint16_t keyB = 0u;
};

[[nodiscard]] bool ConvertRowToRGBA8(const uint8_t* rawRow, uint32_t rowWidth, uint8_t colorType, uint8_t bitDepth,
                                     const PaletteAndTrns& pt, uint8_t* dstRgba, uint32_t xStart, uint32_t xStep,
                                     uint32_t fullWidth) noexcept {
    for (uint32_t x = 0u; x < rowWidth; ++x) {
        uint8_t r = 0u;
        uint8_t g = 0u;
        uint8_t b = 0u;
        uint8_t a = 255u;

        if (colorType == 6u) {
            if (bitDepth == 8u) {
                const uint8_t* px = rawRow + static_cast<size_t>(x) * 4u;
                r = px[0];
                g = px[1];
                b = px[2];
                a = px[3];
            } else {
                const uint8_t* px = rawRow + static_cast<size_t>(x) * 8u;
                r = px[0];
                g = px[2];
                b = px[4];
                a = px[6];
            }
        } else if (colorType == 2u) {
            if (bitDepth == 8u) {
                const uint8_t* px = rawRow + static_cast<size_t>(x) * 3u;
                r = px[0];
                g = px[1];
                b = px[2];
                if (pt.hasColorKey && r == pt.keyR && g == pt.keyG && b == pt.keyB) {
                    a = 0u;
                }
            } else {
                const uint8_t* px = rawRow + static_cast<size_t>(x) * 6u;
                const uint16_t r16 = ReadBE16(px + 0u);
                const uint16_t g16 = ReadBE16(px + 2u);
                const uint16_t b16 = ReadBE16(px + 4u);
                r = static_cast<uint8_t>(r16 >> 8u);
                g = static_cast<uint8_t>(g16 >> 8u);
                b = static_cast<uint8_t>(b16 >> 8u);
                if (pt.hasColorKey && r16 == pt.keyR && g16 == pt.keyG && b16 == pt.keyB) {
                    a = 0u;
                }
            }
        } else if (colorType == 3u) {
            uint32_t idx = 0u;
            if (bitDepth == 8u) {
                idx = rawRow[x];
            } else {
                const uint32_t pixelsPerByte = 8u / bitDepth;
                const uint8_t byteVal = rawRow[x / pixelsPerByte];
                const uint32_t shift = (pixelsPerByte - 1u - (x % pixelsPerByte)) * bitDepth;
                idx = (byteVal >> shift) & ((1u << bitDepth) - 1u);
            }
            if (idx >= pt.paletteCount) {
                return false;
            }
            r = pt.palette[idx * 3u + 0u];
            g = pt.palette[idx * 3u + 1u];
            b = pt.palette[idx * 3u + 2u];
            a = idx < pt.trnsCount ? pt.trnsAlpha[idx] : 255u;
        } else if (colorType == 0u) {
            uint16_t rawGray = 0u;
            uint8_t gray8 = 0u;
            if (bitDepth == 16u) {
                rawGray = ReadBE16(rawRow + static_cast<size_t>(x) * 2u);
                gray8 = static_cast<uint8_t>(rawGray >> 8u);
            } else if (bitDepth == 8u) {
                rawGray = rawRow[x];
                gray8 = static_cast<uint8_t>(rawGray);
            } else {
                const uint32_t pixelsPerByte = 8u / bitDepth;
                const uint8_t byteVal = rawRow[x / pixelsPerByte];
                const uint32_t shift = (pixelsPerByte - 1u - (x % pixelsPerByte)) * bitDepth;
                const uint32_t mask = (1u << bitDepth) - 1u;
                rawGray = static_cast<uint16_t>((byteVal >> shift) & mask);
                gray8 = static_cast<uint8_t>((rawGray * 255u) / mask);
            }
            r = g = b = gray8;
            if (pt.hasColorKey && rawGray == pt.keyR) {
                a = 0u;
            }
        } else if (colorType == 4u) {
            if (bitDepth == 8u) {
                const uint8_t* px = rawRow + static_cast<size_t>(x) * 2u;
                r = g = b = px[0];
                a = px[1];
            } else {
                const uint8_t* px = rawRow + static_cast<size_t>(x) * 4u;
                r = g = b = px[0];
                a = px[2];
            }
        } else {
            return false;
        }

        const uint32_t dstX = xStart + x * xStep;
        if (dstX >= fullWidth) {
            return false;
        }
        uint8_t* outPx = dstRgba + static_cast<size_t>(dstX) * 4u;
        outPx[0] = r;
        outPx[1] = g;
        outPx[2] = b;
        outPx[3] = a;
    }
    return true;
}

} // namespace

Result<Array<uint8_t>> ReadBinaryFile(AllocatorContext alloc, const char* path) noexcept {
    if (!alloc.IsValid() || path == nullptr || path[0] == '\0') {
        return Result<Array<uint8_t>>::Failure(MakePngError(ErrorCode::InvalidArgument, "invalid file path or allocator", 1u));
    }
#if defined(_MSC_VER)
    FILE* f = nullptr;
    (void)fopen_s(&f, path, "rb");
#else
    FILE* f = fopen(path, "rb");
#endif
    if (f == nullptr) {
        return Result<Array<uint8_t>>::Failure(MakePngError(ErrorCode::NotFound, "failed to open PNG file", 2u));
    }
    if (fseek(f, 0, SEEK_END) != 0) {
        fclose(f);
        return Result<Array<uint8_t>>::Failure(MakePngError(ErrorCode::IOError, "fseek end failed", 3u));
    }
    const long sz = ftell(f);
    if (sz <= 0 || static_cast<size_t>(sz) > kMaxPngFileBytes) {
        fclose(f);
        return Result<Array<uint8_t>>::Failure(
            MakePngError(sz <= 0 ? ErrorCode::InvalidEncoding : ErrorCode::OutOfCapacity, "invalid PNG file size", 4u));
    }
    if (fseek(f, 0, SEEK_SET) != 0) {
        fclose(f);
        return Result<Array<uint8_t>>::Failure(MakePngError(ErrorCode::IOError, "fseek start failed", 5u));
    }

    Array<uint8_t> bytes(alloc);
    if (!ResizeBytes(bytes, static_cast<size_t>(sz))) {
        fclose(f);
        return Result<Array<uint8_t>>::Failure(MakePngError(ErrorCode::OutOfMemory, "PNG file buffer OOM", 6u));
    }
    const size_t nRead = fread(bytes.Data(), 1u, static_cast<size_t>(sz), f);
    fclose(f);
    if (nRead != static_cast<size_t>(sz)) {
        return Result<Array<uint8_t>>::Failure(MakePngError(ErrorCode::IOError, "short fread on PNG file", 7u));
    }
    return Result<Array<uint8_t>>::Success(std::move(bytes));
}

Result<DecodedImageRGBA8> DecodePngRGBA8(AllocatorContext alloc, Span<const uint8_t> pngBytes) noexcept {
    if (!alloc.IsValid()) {
        return Result<DecodedImageRGBA8>::Failure(MakePngError(ErrorCode::InvalidArgument, "invalid allocator", 40u));
    }
    static constexpr uint8_t kPngSig[8] = {0x89u, 0x50u, 0x4Eu, 0x47u, 0x0Du, 0x0Au, 0x1Au, 0x0Au};
    if (pngBytes.Size() < 8u + 12u + 13u + 12u || memcmp(pngBytes.Data(), kPngSig, 8u) != 0) {
        return Result<DecodedImageRGBA8>::Failure(MakePngError(ErrorCode::InvalidEncoding, "invalid PNG signature", 41u));
    }

    bool seenIhdr = false;
    bool seenIend = false;
    uint32_t width = 0u;
    uint32_t height = 0u;
    uint8_t bitDepth = 0u;
    uint8_t colorType = 0u;
    uint8_t interlace = 0u;

    PaletteAndTrns pt{};
    Array<uint8_t> idatStream(alloc);

    size_t pos = 8u;
    while (pos < pngBytes.Size()) {
        if (pngBytes.Size() - pos < 12u) {
            return Result<DecodedImageRGBA8>::Failure(MakePngError(ErrorCode::InvalidEncoding, "truncated PNG chunk header", 42u));
        }
        const uint32_t chunkLen = ReadBE32(pngBytes.Data() + pos);
        const uint8_t* chunkType = pngBytes.Data() + pos + 4u;
        pos += 8u;
        if (chunkLen > pngBytes.Size() - pos || pngBytes.Size() - pos - chunkLen < 4u) {
            return Result<DecodedImageRGBA8>::Failure(MakePngError(ErrorCode::InvalidEncoding, "truncated PNG chunk payload", 43u));
        }
        const uint8_t* chunkData = pngBytes.Data() + pos;
        const uint32_t storedCrc = ReadBE32(chunkData + chunkLen);
        const uint32_t computedCrc = ComputeCrc32(chunkType, static_cast<size_t>(chunkLen) + 4u);
        if (storedCrc != computedCrc) {
            return Result<DecodedImageRGBA8>::Failure(MakePngError(ErrorCode::InvalidEncoding, "PNG chunk CRC-32 mismatch", 44u));
        }
        pos += static_cast<size_t>(chunkLen) + 4u;

        if (!seenIhdr) {
            if (memcmp(chunkType, "IHDR", 4u) != 0 || chunkLen != 13u) {
                return Result<DecodedImageRGBA8>::Failure(MakePngError(ErrorCode::InvalidEncoding, "missing or malformed IHDR", 45u));
            }
            width = ReadBE32(chunkData + 0u);
            height = ReadBE32(chunkData + 4u);
            bitDepth = chunkData[8];
            colorType = chunkData[9];
            const uint8_t compression = chunkData[10];
            const uint8_t filterMethod = chunkData[11];
            interlace = chunkData[12];
            if (width == 0u || height == 0u || width > kMaxPngDimension || height > kMaxPngDimension) {
                return Result<DecodedImageRGBA8>::Failure(MakePngError(ErrorCode::InvalidArgument, "PNG dimensions out of range", 46u));
            }
            if (compression != 0u || filterMethod != 0u || (interlace != 0u && interlace != 1u) ||
                !IsSupportedBitDepth(colorType, bitDepth)) {
                return Result<DecodedImageRGBA8>::Failure(MakePngError(ErrorCode::IncompatibleContent, "unsupported PNG IHDR format", 47u));
            }
            seenIhdr = true;
            continue;
        }

        if (memcmp(chunkType, "PLTE", 4u) == 0) {
            if (chunkLen == 0u || (chunkLen % 3u) != 0u || chunkLen > 256u * 3u) {
                return Result<DecodedImageRGBA8>::Failure(MakePngError(ErrorCode::InvalidEncoding, "malformed PLTE chunk", 48u));
            }
            memcpy(pt.palette, chunkData, chunkLen);
            pt.paletteCount = chunkLen / 3u;
        } else if (memcmp(chunkType, "tRNS", 4u) == 0) {
            if (colorType == 3u) {
                if (chunkLen > 256u) {
                    return Result<DecodedImageRGBA8>::Failure(MakePngError(ErrorCode::InvalidEncoding, "malformed indexed tRNS", 49u));
                }
                memcpy(pt.trnsAlpha, chunkData, chunkLen);
                pt.trnsCount = chunkLen;
            } else if (colorType == 0u && chunkLen == 2u) {
                pt.hasColorKey = true;
                pt.keyR = ReadBE16(chunkData);
            } else if (colorType == 2u && chunkLen == 6u) {
                pt.hasColorKey = true;
                pt.keyR = ReadBE16(chunkData + 0u);
                pt.keyG = ReadBE16(chunkData + 2u);
                pt.keyB = ReadBE16(chunkData + 4u);
            }
        } else if (memcmp(chunkType, "IDAT", 4u) == 0) {
            if (idatStream.Size() + chunkLen > kMaxPngFileBytes) {
                return Result<DecodedImageRGBA8>::Failure(MakePngError(ErrorCode::OutOfCapacity, "IDAT stream too large", 50u));
            }
            if (!AppendBytes(idatStream, chunkData, chunkLen)) {
                return Result<DecodedImageRGBA8>::Failure(MakePngError(ErrorCode::OutOfMemory, "IDAT concat OOM", 51u));
            }
        } else if (memcmp(chunkType, "IEND", 4u) == 0) {
            if (chunkLen != 0u) {
                return Result<DecodedImageRGBA8>::Failure(MakePngError(ErrorCode::InvalidEncoding, "non-empty IEND chunk", 52u));
            }
            seenIend = true;
            break;
        }
    }

    if (!seenIhdr || !seenIend || idatStream.IsEmpty()) {
        return Result<DecodedImageRGBA8>::Failure(MakePngError(ErrorCode::InvalidEncoding, "incomplete PNG (missing IEND or IDAT)", 53u));
    }
    if (colorType == 3u && pt.paletteCount == 0u) {
        return Result<DecodedImageRGBA8>::Failure(MakePngError(ErrorCode::InvalidEncoding, "indexed PNG missing PLTE", 54u));
    }

    static constexpr uint32_t kAdam7XStart[7] = {0u, 4u, 0u, 2u, 0u, 1u, 0u};
    static constexpr uint32_t kAdam7YStart[7] = {0u, 0u, 4u, 0u, 2u, 0u, 1u};
    static constexpr uint32_t kAdam7XStep[7] = {8u, 8u, 4u, 4u, 2u, 2u, 1u};
    static constexpr uint32_t kAdam7YStep[7] = {8u, 8u, 8u, 4u, 4u, 2u, 2u};

    size_t expectedInflated = 0u;
    if (interlace == 0u) {
        expectedInflated = (ScanlineBytes(width, colorType, bitDepth) + 1u) * static_cast<size_t>(height);
    } else {
        for (uint32_t pass = 0u; pass < 7u; ++pass) {
            if (width <= kAdam7XStart[pass] || height <= kAdam7YStart[pass]) {
                continue;
            }
            const uint32_t pw = (width - kAdam7XStart[pass] + kAdam7XStep[pass] - 1u) / kAdam7XStep[pass];
            const uint32_t ph = (height - kAdam7YStart[pass] + kAdam7YStep[pass] - 1u) / kAdam7YStep[pass];
            expectedInflated += (ScanlineBytes(pw, colorType, bitDepth) + 1u) * static_cast<size_t>(ph);
        }
    }

    Result<Array<uint8_t>> inflated = InflateZlib(alloc, idatStream.AsSpan(), expectedInflated);
    if (inflated.IsErr()) {
        return inflated.GetError();
    }

    DecodedImageRGBA8 img(alloc);
    img.width = width;
    img.height = height;
    const size_t totalRgbaBytes = static_cast<size_t>(width) * static_cast<size_t>(height) * 4u;
    if (!ResizeBytes(img.rgba, totalRgbaBytes)) {
        return Result<DecodedImageRGBA8>::Failure(MakePngError(ErrorCode::OutOfMemory, "RGBA8 output OOM", 55u));
    }

    const uint32_t bppBits = ChannelCountForColorType(colorType) * static_cast<uint32_t>(bitDepth);
    const uint32_t bpp = bppBits >= 8u ? (bppBits / 8u) : 1u;

    if (interlace == 0u) {
        const size_t rowBytes = ScanlineBytes(width, colorType, bitDepth);
        Array<uint8_t> raw(alloc);
        if (!ResizeBytes(raw, rowBytes * static_cast<size_t>(height))) {
            return Result<DecodedImageRGBA8>::Failure(MakePngError(ErrorCode::OutOfMemory, "unfilter buffer OOM", 56u));
        }
        if (!UnfilterPass(inflated.Value().Data(), width, height, bpp, rowBytes, raw.Data())) {
            return Result<DecodedImageRGBA8>::Failure(MakePngError(ErrorCode::InvalidEncoding, "invalid PNG scanline filter", 57u));
        }
        for (uint32_t y = 0u; y < height; ++y) {
            if (!ConvertRowToRGBA8(raw.Data() + static_cast<size_t>(y) * rowBytes, width, colorType, bitDepth, pt,
                                   img.rgba.Data() + static_cast<size_t>(y) * static_cast<size_t>(width) * 4u, 0u, 1u,
                                   width)) {
                return Result<DecodedImageRGBA8>::Failure(MakePngError(ErrorCode::InvalidEncoding, "PNG pixel conversion failed", 58u));
            }
        }
    } else {
        size_t offset = 0u;
        for (uint32_t pass = 0u; pass < 7u; ++pass) {
            if (width <= kAdam7XStart[pass] || height <= kAdam7YStart[pass]) {
                continue;
            }
            const uint32_t pw = (width - kAdam7XStart[pass] + kAdam7XStep[pass] - 1u) / kAdam7XStep[pass];
            const uint32_t ph = (height - kAdam7YStart[pass] + kAdam7YStep[pass] - 1u) / kAdam7YStep[pass];
            const size_t rowBytes = ScanlineBytes(pw, colorType, bitDepth);
            const size_t passFilteredBytes = (rowBytes + 1u) * static_cast<size_t>(ph);

            Array<uint8_t> raw(alloc);
            if (!ResizeBytes(raw, rowBytes * static_cast<size_t>(ph))) {
                return Result<DecodedImageRGBA8>::Failure(MakePngError(ErrorCode::OutOfMemory, "Adam7 unfilter OOM", 59u));
            }
            if (!UnfilterPass(inflated.Value().Data() + offset, pw, ph, bpp, rowBytes, raw.Data())) {
                return Result<DecodedImageRGBA8>::Failure(MakePngError(ErrorCode::InvalidEncoding, "invalid Adam7 PNG filter", 60u));
            }
            for (uint32_t py = 0u; py < ph; ++py) {
                const uint32_t dstY = kAdam7YStart[pass] + py * kAdam7YStep[pass];
                if (!ConvertRowToRGBA8(raw.Data() + static_cast<size_t>(py) * rowBytes, pw, colorType, bitDepth, pt,
                                       img.rgba.Data() + static_cast<size_t>(dstY) * static_cast<size_t>(width) * 4u,
                                       kAdam7XStart[pass], kAdam7XStep[pass], width)) {
                    return Result<DecodedImageRGBA8>::Failure(MakePngError(ErrorCode::InvalidEncoding, "Adam7 pixel convert failed", 61u));
                }
            }
            offset += passFilteredBytes;
        }
    }

    return Result<DecodedImageRGBA8>::Success(std::move(img));
}

} // namespace nova::runtime2d::detail

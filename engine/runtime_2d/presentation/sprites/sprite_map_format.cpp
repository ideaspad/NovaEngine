#include "sprite_map_format.hpp"

#include <cmath>
#include <cstring>

namespace nova::presentation::sprites {

namespace {

[[nodiscard]] Error MakeFormatError(ErrorCode code, const char* msg, uint32_t pos = 0u) noexcept {
    return Error{code, StringView("P14.Format"), StringView(msg), pos};
}

[[nodiscard]] uint16_t ReadU16LE(const uint8_t* p) noexcept {
    return static_cast<uint16_t>(static_cast<uint16_t>(p[0]) | (static_cast<uint16_t>(p[1]) << 8u));
}

[[nodiscard]] uint32_t ReadU32LE(const uint8_t* p) noexcept {
    return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8u) | (static_cast<uint32_t>(p[2]) << 16u) |
           (static_cast<uint32_t>(p[3]) << 24u);
}

[[nodiscard]] uint64_t ReadU64LE(const uint8_t* p) noexcept {
    return static_cast<uint64_t>(ReadU32LE(p)) | (static_cast<uint64_t>(ReadU32LE(p + 4u)) << 32u);
}

[[nodiscard]] float ReadF32LE(const uint8_t* p) noexcept {
    const uint32_t bits = ReadU32LE(p);
    float value = 0.0f;
    std::memcpy(&value, &bits, sizeof(value));
    return value;
}

void WriteU16LE(uint8_t* p, uint16_t v) noexcept {
    p[0] = static_cast<uint8_t>(v & 0xFFu);
    p[1] = static_cast<uint8_t>((v >> 8u) & 0xFFu);
}

void WriteU32LE(uint8_t* p, uint32_t v) noexcept {
    p[0] = static_cast<uint8_t>(v & 0xFFu);
    p[1] = static_cast<uint8_t>((v >> 8u) & 0xFFu);
    p[2] = static_cast<uint8_t>((v >> 16u) & 0xFFu);
    p[3] = static_cast<uint8_t>((v >> 24u) & 0xFFu);
}

void WriteU64LE(uint8_t* p, uint64_t v) noexcept {
    WriteU32LE(p, static_cast<uint32_t>(v & UINT64_C(0xFFFFFFFF)));
    WriteU32LE(p + 4u, static_cast<uint32_t>((v >> 32u) & UINT64_C(0xFFFFFFFF)));
}

void WriteF32LE(uint8_t* p, float v) noexcept {
    uint32_t bits = 0u;
    std::memcpy(&bits, &v, sizeof(bits));
    WriteU32LE(p, bits);
}

[[nodiscard]] bool CheckedAddU64(uint64_t a, uint64_t b, uint64_t& out) noexcept {
    if (b > UINT64_MAX - a) {
        return false;
    }
    out = a + b;
    return true;
}

[[nodiscard]] bool CheckedMulU64(uint64_t a, uint64_t b, uint64_t& out) noexcept {
    if (a != 0u && b > UINT64_MAX / a) {
        return false;
    }
    out = a * b;
    return true;
}

[[nodiscard]] constexpr uint32_t RotR32(uint32_t x, uint32_t n) noexcept {
    return (x >> n) | (x << (32u - n));
}

constexpr uint32_t kSha256K[64] = {
    0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u, 0x3956c25bu, 0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u,
    0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u, 0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u,
    0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu, 0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
    0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u, 0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u,
    0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u, 0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
    0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u, 0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
    0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u, 0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
    0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u, 0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u,
};

void Sha256CompressBlock(uint32_t state[8], const uint8_t block[64]) noexcept {
    uint32_t w[64]{};
    for (uint32_t i = 0u; i < 16u; ++i) {
        const size_t off = static_cast<size_t>(i) * 4u;
        w[i] = (static_cast<uint32_t>(block[off]) << 24u) | (static_cast<uint32_t>(block[off + 1u]) << 16u) |
               (static_cast<uint32_t>(block[off + 2u]) << 8u) | static_cast<uint32_t>(block[off + 3u]);
    }
    for (uint32_t i = 16u; i < 64u; ++i) {
        const uint32_t s0 = RotR32(w[i - 15u], 7u) ^ RotR32(w[i - 15u], 18u) ^ (w[i - 15u] >> 3u);
        const uint32_t s1 = RotR32(w[i - 2u], 17u) ^ RotR32(w[i - 2u], 19u) ^ (w[i - 2u] >> 10u);
        w[i] = w[i - 16u] + s0 + w[i - 7u] + s1;
    }

    uint32_t a = state[0];
    uint32_t b = state[1];
    uint32_t c = state[2];
    uint32_t d = state[3];
    uint32_t e = state[4];
    uint32_t f = state[5];
    uint32_t g = state[6];
    uint32_t h = state[7];

    for (uint32_t i = 0u; i < 64u; ++i) {
        const uint32_t s1 = RotR32(e, 6u) ^ RotR32(e, 11u) ^ RotR32(e, 25u);
        const uint32_t ch = (e & f) ^ ((~e) & g);
        const uint32_t temp1 = h + s1 + ch + kSha256K[i] + w[i];
        const uint32_t s0 = RotR32(a, 2u) ^ RotR32(a, 13u) ^ RotR32(a, 22u);
        const uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
        const uint32_t temp2 = s0 + maj;

        h = g;
        g = f;
        f = e;
        e = d + temp1;
        d = c;
        c = b;
        b = a;
        a = temp1 + temp2;
    }

    state[0] += a;
    state[1] += b;
    state[2] += c;
    state[3] += d;
    state[4] += e;
    state[5] += f;
    state[6] += g;
    state[7] += h;
}

} // namespace

Sha256Digest ComputeSha256(Span<const uint8_t> data) noexcept {
    uint32_t state[8] = {0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u, 0xa54ff53au,
                         0x510e527fu, 0x9b05688cu, 0x1f83d9abu, 0x5be0cd19u};

    const uint8_t* ptr = data.Data();
    size_t remaining = (ptr != nullptr) ? data.Size() : 0u;
    const size_t effectiveSize = remaining;
    while (remaining >= 64u) {
        Sha256CompressBlock(state, ptr);
        ptr += 64u;
        remaining -= 64u;
    }

    uint8_t tail[128]{};
    if (remaining > 0u) {
        std::memcpy(tail, ptr, remaining);
    }
    tail[remaining] = 0x80u;
    const size_t padLen = (remaining < 56u) ? 64u : 128u;
    const uint64_t bitLen = static_cast<uint64_t>(effectiveSize) * UINT64_C(8);
    for (size_t i = 0u; i < 8u; ++i) {
        tail[padLen - 1u - i] = static_cast<uint8_t>((bitLen >> (i * 8u)) & UINT64_C(0xFF));
    }
    Sha256CompressBlock(state, tail);
    if (padLen == 128u) {
        Sha256CompressBlock(state, tail + 64u);
    }

    Sha256Digest out{};
    for (uint32_t i = 0u; i < 8u; ++i) {
        out.bytes[static_cast<size_t>(i) * 4u + 0u] = static_cast<uint8_t>((state[i] >> 24u) & 0xFFu);
        out.bytes[static_cast<size_t>(i) * 4u + 1u] = static_cast<uint8_t>((state[i] >> 16u) & 0xFFu);
        out.bytes[static_cast<size_t>(i) * 4u + 2u] = static_cast<uint8_t>((state[i] >> 8u) & 0xFFu);
        out.bytes[static_cast<size_t>(i) * 4u + 3u] = static_cast<uint8_t>(state[i] & 0xFFu);
    }
    return out;
}

Result<uint32_t> ComputeScaledAtlasDimension(uint32_t logicalDim, uint32_t scaleNum, uint32_t scaleDen) noexcept {
    if (logicalDim == 0u || scaleNum == 0u || scaleDen == 0u) {
        return Result<uint32_t>::Failure(
            MakeFormatError(ErrorCode::InvalidArgument, "scaled dimension inputs must be positive", 0u));
    }
    uint64_t dm = 0u;
    uint64_t twoDm = 0u;
    uint64_t num = 0u;
    uint64_t den = 0u;
    if (!CheckedMulU64(logicalDim, scaleNum, dm) || !CheckedMulU64(dm, 2u, twoDm) ||
        !CheckedAddU64(twoDm, scaleDen, num) || !CheckedMulU64(scaleDen, 2u, den) || den == 0u) {
        return Result<uint32_t>::Failure(MakeFormatError(ErrorCode::Overflow, "scaled atlas dimension overflow", 1u));
    }
    const uint64_t q = num / den;
    const uint64_t clamped = q == 0u ? UINT64_C(1) : q;
    if (clamped > kMaxAtlasDimension) {
        return Result<uint32_t>::Failure(
            MakeFormatError(ErrorCode::OutOfCapacity, "scaled atlas dimension exceeds max page size", 2u));
    }
    return Result<uint32_t>(static_cast<uint32_t>(clamped));
}

const Nat2TileDesc* Nat2Archive::FindTile(uint64_t spriteGuid) const noexcept {
    size_t lo = 0u;
    size_t hi = tiles.Size();
    while (lo < hi) {
        const size_t mid = lo + (hi - lo) / 2u;
        const uint64_t midGuid = tiles[mid].spriteGuid;
        if (midGuid == spriteGuid) {
            return &tiles[mid];
        }
        if (midGuid < spriteGuid) {
            lo = mid + 1u;
        } else {
            hi = mid;
        }
    }
    return nullptr;
}

const Nsm1SpriteRow* Nsm1Map::FindRow(uint64_t spriteGuid, uint32_t* outRowIndex) const noexcept {
    size_t lo = 0u;
    size_t hi = rows.Size();
    while (lo < hi) {
        const size_t mid = lo + (hi - lo) / 2u;
        const uint64_t midGuid = rows[mid].spriteGuid;
        if (midGuid == spriteGuid) {
            if (outRowIndex != nullptr) {
                *outRowIndex = static_cast<uint32_t>(mid);
            }
            return &rows[mid];
        }
        if (midGuid < spriteGuid) {
            lo = mid + 1u;
        } else {
            hi = mid;
        }
    }
    return nullptr;
}

Span<const Vec2> Nsm1Map::RowContourVertices(uint32_t rowIndex) const noexcept {
    if (rowIndex >= rows.Size() || rowIndex >= rowVertexStarts.Size()) {
        return {};
    }
    const uint32_t start = rowVertexStarts[rowIndex];
    const uint32_t count = rows[rowIndex].contourVertexCount;
    if (count == 0u || start > contourVertices.Size() || count > contourVertices.Size() - start) {
        return {};
    }
    return Span<const Vec2>(contourVertices.Data() + start, count);
}

Span<const uint32_t> Nsm1Map::RowContourIndices(uint32_t rowIndex) const noexcept {
    if (rowIndex >= rows.Size() || rowIndex >= rowIndexStarts.Size()) {
        return {};
    }
    const uint32_t start = rowIndexStarts[rowIndex];
    const uint32_t count = rows[rowIndex].contourIndexCount;
    if (count == 0u || start > contourIndices.Size() || count > contourIndices.Size() - start) {
        return {};
    }
    return Span<const uint32_t>(contourIndices.Data() + start, count);
}

const BoundSpriteEntry* BoundSpriteAtlas::FindEntry(uint64_t spriteGuid) const noexcept {
    size_t lo = 0u;
    size_t hi = entries.Size();
    while (lo < hi) {
        const size_t mid = lo + (hi - lo) / 2u;
        const uint64_t midGuid = entries[mid].logical.spriteGuid;
        if (midGuid == spriteGuid) {
            return &entries[mid];
        }
        if (midGuid < spriteGuid) {
            lo = mid + 1u;
        } else {
            hi = mid;
        }
    }
    return nullptr;
}

Span<const Vec2> BoundSpriteAtlas::ContourVertices(const BoundSpriteEntry& entry) const noexcept {
    if (entry.contourVertexCount == 0u || entry.contourVertexStart > contourVertices.Size() ||
        entry.contourVertexCount > contourVertices.Size() - entry.contourVertexStart) {
        return {};
    }
    return Span<const Vec2>(contourVertices.Data() + entry.contourVertexStart, entry.contourVertexCount);
}

Span<const uint32_t> BoundSpriteAtlas::ContourIndices(const BoundSpriteEntry& entry) const noexcept {
    if (entry.contourIndexCount == 0u || entry.contourIndexStart > contourIndices.Size() ||
        entry.contourIndexCount > contourIndices.Size() - entry.contourIndexStart) {
        return {};
    }
    return Span<const uint32_t>(contourIndices.Data() + entry.contourIndexStart, entry.contourIndexCount);
}

Result<Nat2Archive> ParseNat2(Span<const uint8_t> payload, AllocatorContext allocator) noexcept {
    if (!allocator.IsValid()) {
        return Result<Nat2Archive>::Failure(MakeFormatError(ErrorCode::InvalidArgument, "invalid allocator", 0u));
    }
    if (payload.Data() == nullptr || payload.Size() < 20u) {
        return Result<Nat2Archive>::Failure(MakeFormatError(ErrorCode::InvalidEncoding, "NAT2 payload truncated", 0u));
    }
    const uint8_t* raw = payload.Data();
    if (raw[0] != 'N' || raw[1] != 'A' || raw[2] != 'T' || raw[3] != '2') {
        return Result<Nat2Archive>::Failure(MakeFormatError(ErrorCode::InvalidEncoding, "NAT2 magic mismatch", 0u));
    }
    const uint32_t flags = ReadU32LE(raw + 4u);
    const uint32_t pageCount = ReadU32LE(raw + 8u);
    const uint32_t tileCount = ReadU32LE(raw + 12u);
    const uint32_t reserved = ReadU32LE(raw + 16u);
    if ((flags & ~kNat2KnownFlagsMask) != 0u || reserved != 0u) {
        return Result<Nat2Archive>::Failure(
            MakeFormatError(ErrorCode::InvalidEncoding, "NAT2 unknown flags or non-zero reserved", 4u));
    }
    if (pageCount == 0u || pageCount > kMaxAtlasPages) {
        return Result<Nat2Archive>::Failure(
            MakeFormatError(ErrorCode::OutOfCapacity, "NAT2 page count out of range", 8u));
    }
    if (tileCount == 0u || tileCount > kMaxAtlasTiles) {
        return Result<Nat2Archive>::Failure(
            MakeFormatError(ErrorCode::OutOfCapacity, "NAT2 tile count out of range", 12u));
    }

    uint64_t pageBytesTable = 0u;
    uint64_t tileTableOffset = 0u;
    uint64_t tileBytesTable = 0u;
    uint64_t pixelStartOffset = 0u;
    if (!CheckedMulU64(pageCount, 16u, pageBytesTable) || !CheckedAddU64(20u, pageBytesTable, tileTableOffset) ||
        !CheckedMulU64(tileCount, 20u, tileBytesTable) ||
        !CheckedAddU64(tileTableOffset, tileBytesTable, pixelStartOffset)) {
        return Result<Nat2Archive>::Failure(MakeFormatError(ErrorCode::Overflow, "NAT2 table size overflow", 16u));
    }
    if (pixelStartOffset > payload.Size()) {
        return Result<Nat2Archive>::Failure(
            MakeFormatError(ErrorCode::InvalidEncoding, "NAT2 headers exceed payload size", 20u));
    }

    Nat2Archive archive{};
    archive.flags = flags;
    archive.pages = Array<Nat2PageDesc>(allocator);
    archive.tiles = Array<Nat2TileDesc>(allocator);
    archive.totalBytes = static_cast<uint64_t>(payload.Size());
    if (!archive.pages.Reserve(pageCount) || !archive.tiles.Reserve(tileCount)) {
        return Result<Nat2Archive>::Failure(MakeFormatError(ErrorCode::OutOfMemory, "NAT2 table allocation failed", 0u));
    }

    uint64_t expectedPixelOffset = pixelStartOffset;
    for (uint32_t i = 0u; i < pageCount; ++i) {
        const size_t off = 20u + static_cast<size_t>(i) * 16u;
        const uint16_t w = ReadU16LE(raw + off + 0u);
        const uint16_t h = ReadU16LE(raw + off + 2u);
        const uint32_t pixelOffset = ReadU32LE(raw + off + 4u);
        const uint32_t pixelBytes = ReadU32LE(raw + off + 8u);
        const uint32_t pageReserved = ReadU32LE(raw + off + 12u);
        if (pageReserved != 0u) {
            return Result<Nat2Archive>::Failure(
                MakeFormatError(ErrorCode::InvalidEncoding, "NAT2 page reserved non-zero", static_cast<uint32_t>(off)));
        }
        if (w < kMinAtlasDimension || w > kMaxAtlasDimension || h < kMinAtlasDimension || h > kMaxAtlasDimension) {
            return Result<Nat2Archive>::Failure(
                MakeFormatError(ErrorCode::InvalidEncoding, "NAT2 page dimensions out of [3..4096]",
                                static_cast<uint32_t>(off)));
        }
        const uint64_t expectedBytes = static_cast<uint64_t>(w) * static_cast<uint64_t>(h) * UINT64_C(4);
        if (static_cast<uint64_t>(pixelBytes) != expectedBytes) {
            return Result<Nat2Archive>::Failure(
                MakeFormatError(ErrorCode::InvalidEncoding, "NAT2 page pixelBytes != 4*w*h",
                                static_cast<uint32_t>(off + 8u)));
        }
        if (static_cast<uint64_t>(pixelOffset) != expectedPixelOffset) {
            return Result<Nat2Archive>::Failure(
                MakeFormatError(ErrorCode::InvalidEncoding, "NAT2 page pixelOffset not contiguous",
                                static_cast<uint32_t>(off + 4u)));
        }
        uint64_t nextOffset = 0u;
        if (!CheckedAddU64(expectedPixelOffset, expectedBytes, nextOffset) || nextOffset > payload.Size()) {
            return Result<Nat2Archive>::Failure(
                MakeFormatError(ErrorCode::InvalidEncoding, "NAT2 page pixels exceed payload",
                                static_cast<uint32_t>(off + 4u)));
        }
        expectedPixelOffset = nextOffset;
        Nat2PageDesc desc{};
        desc.width = w;
        desc.height = h;
        desc.pixelOffset = pixelOffset;
        desc.pixelBytes = pixelBytes;
        (void)archive.pages.TryPushBack(desc);
    }

    if (expectedPixelOffset != payload.Size()) {
        return Result<Nat2Archive>::Failure(
            MakeFormatError(ErrorCode::InvalidEncoding, "NAT2 trailing bytes detected",
                            static_cast<uint32_t>(expectedPixelOffset)));
    }

    uint64_t prevGuid = 0u;
    for (uint32_t i = 0u; i < tileCount; ++i) {
        const size_t off = static_cast<size_t>(tileTableOffset) + static_cast<size_t>(i) * 20u;
        const uint64_t guid = ReadU64LE(raw + off + 0u);
        const uint16_t x = ReadU16LE(raw + off + 8u);
        const uint16_t y = ReadU16LE(raw + off + 10u);
        const uint16_t w = ReadU16LE(raw + off + 12u);
        const uint16_t h = ReadU16LE(raw + off + 14u);
        const uint16_t page = ReadU16LE(raw + off + 16u);
        const uint16_t tileReserved = ReadU16LE(raw + off + 18u);

        if (guid == 0u) {
            return Result<Nat2Archive>::Failure(
                MakeFormatError(ErrorCode::InvalidEncoding, "NAT2 tile GUID must be non-zero",
                                static_cast<uint32_t>(off)));
        }
        if (i > 0u && guid == prevGuid) {
            return Result<Nat2Archive>::Failure(
                MakeFormatError(ErrorCode::DuplicateKey, "NAT2 duplicate tile GUID",
                                static_cast<uint32_t>(off)));
        }
        if (i > 0u && guid < prevGuid) {
            return Result<Nat2Archive>::Failure(
                MakeFormatError(ErrorCode::InvalidEncoding, "NAT2 tile GUID must be strictly ascending",
                                static_cast<uint32_t>(off)));
        }
        prevGuid = guid;
        if (tileReserved != 0u) {
            return Result<Nat2Archive>::Failure(
                MakeFormatError(ErrorCode::InvalidEncoding, "NAT2 tile reserved non-zero",
                                static_cast<uint32_t>(off + 18u)));
        }
        if (page >= pageCount) {
            return Result<Nat2Archive>::Failure(
                MakeFormatError(ErrorCode::InvalidEncoding, "NAT2 tile page index out of bounds",
                                static_cast<uint32_t>(off + 16u)));
        }
        const Nat2PageDesc& pg = archive.pages[page];
        if (w == 0u || h == 0u) {
            return Result<Nat2Archive>::Failure(
                MakeFormatError(ErrorCode::InvalidEncoding, "NAT2 tile dimensions must be positive",
                                static_cast<uint32_t>(off + 12u)));
        }
        // sprite.md §2.1: at least 1px margin around content rectangle for extrusion safety.
        const uint32_t endX = static_cast<uint32_t>(x) + static_cast<uint32_t>(w);
        const uint32_t endY = static_cast<uint32_t>(y) + static_cast<uint32_t>(h);
        if (x < 1u || y < 1u || endX + 1u > pg.width || endY + 1u > pg.height) {
            return Result<Nat2Archive>::Failure(
                MakeFormatError(ErrorCode::InvalidEncoding, "NAT2 tile lacks required 1px safety border",
                                static_cast<uint32_t>(off + 8u)));
        }

        Nat2TileDesc td{};
        td.spriteGuid = guid;
        td.x = x;
        td.y = y;
        td.w = w;
        td.h = h;
        td.pageIndex = page;
        (void)archive.tiles.TryPushBack(td);
    }

    // Verify extruded regions [x-1, x+w+1) x [y-1, y+h+1) do not overlap on the same page.
    for (uint32_t i = 0u; i < tileCount; ++i) {
        const Nat2TileDesc& a = archive.tiles[i];
        const uint32_t aL = static_cast<uint32_t>(a.x) - 1u;
        const uint32_t aT = static_cast<uint32_t>(a.y) - 1u;
        const uint32_t aR = static_cast<uint32_t>(a.x) + static_cast<uint32_t>(a.w) + 1u;
        const uint32_t aB = static_cast<uint32_t>(a.y) + static_cast<uint32_t>(a.h) + 1u;
        for (uint32_t j = i + 1u; j < tileCount; ++j) {
            const Nat2TileDesc& b = archive.tiles[j];
            if (a.pageIndex != b.pageIndex) {
                continue;
            }
            const uint32_t bL = static_cast<uint32_t>(b.x) - 1u;
            const uint32_t bT = static_cast<uint32_t>(b.y) - 1u;
            const uint32_t bR = static_cast<uint32_t>(b.x) + static_cast<uint32_t>(b.w) + 1u;
            const uint32_t bB = static_cast<uint32_t>(b.y) + static_cast<uint32_t>(b.h) + 1u;
            if (aL < bR && bL < aR && aT < bB && bT < aB) {
                return Result<Nat2Archive>::Failure(
                    MakeFormatError(ErrorCode::InvalidEncoding, "NAT2 extruded tile regions overlap", j));
            }
        }
    }

    return Result<Nat2Archive>(std::move(archive));
}

Result<Nsm1Map> ParseNsm1(Span<const uint8_t> payload, AllocatorContext allocator) noexcept {
    if (!allocator.IsValid()) {
        return Result<Nsm1Map>::Failure(MakeFormatError(ErrorCode::InvalidArgument, "invalid allocator", 0u));
    }
    if (payload.Data() == nullptr || payload.IsEmpty()) {
        return Result<Nsm1Map>::Failure(MakeFormatError(ErrorCode::InvalidEncoding, "NSM1 payload empty or null", 0u));
    }
    Span<const uint8_t> body = payload;
    if (body.Size() >= 4u && body[0] == 'N' && body[1] == 'B' && body[2] == 'L' && body[3] == '1') {
        body = Span<const uint8_t>(body.Data() + 4u, body.Size() - 4u);
    }
    if (body.Size() < kNsm1HeaderBytes) {
        return Result<Nsm1Map>::Failure(MakeFormatError(ErrorCode::InvalidEncoding, "NSM1 header truncated", 0u));
    }
    const uint8_t* raw = body.Data();
    if (raw[0] != 'N' || raw[1] != 'S' || raw[2] != 'M' || raw[3] != '1') {
        return Result<Nsm1Map>::Failure(MakeFormatError(ErrorCode::InvalidEncoding, "NSM1 magic mismatch", 0u));
    }

    const uint16_t version = ReadU16LE(raw + 4u);
    const uint16_t rowSize = ReadU16LE(raw + 6u);
    const uint32_t variant = ReadU32LE(raw + 8u);
    const uint32_t rowCount = ReadU32LE(raw + 12u);
    const uint64_t atlasGuid = ReadU64LE(raw + 16u);
    Sha256Digest nat2Hash{};
    std::memcpy(nat2Hash.bytes.Data(), raw + 24u, 32u);
    const uint32_t contourBytes = ReadU32LE(raw + 56u);
    const uint32_t headerReserved = ReadU32LE(raw + 60u);

    if (version != kNsm1FormatVersion) {
        return Result<Nsm1Map>::Failure(MakeFormatError(ErrorCode::VersionMismatch, "NSM1 unsupported version", 4u));
    }
    if (rowSize != kNsm1RowBytes) {
        return Result<Nsm1Map>::Failure(MakeFormatError(ErrorCode::InvalidEncoding, "NSM1 rowSize must be 80", 6u));
    }
    if (rowCount == 0u || rowCount > kMaxAtlasTiles) {
        return Result<Nsm1Map>::Failure(
            MakeFormatError(ErrorCode::OutOfCapacity, "NSM1 rowCount out of [1..4096]", 12u));
    }
    if (headerReserved != 0u) {
        return Result<Nsm1Map>::Failure(
            MakeFormatError(ErrorCode::InvalidEncoding, "NSM1 header reserved must be zero", 60u));
    }

    uint64_t rowsBytes = 0u;
    uint64_t contourSectionStart = 0u;
    uint64_t expectedTotal = 0u;
    if (!CheckedMulU64(rowCount, kNsm1RowBytes, rowsBytes) ||
        !CheckedAddU64(kNsm1HeaderBytes, rowsBytes, contourSectionStart) ||
        !CheckedAddU64(contourSectionStart, contourBytes, expectedTotal)) {
        return Result<Nsm1Map>::Failure(MakeFormatError(ErrorCode::Overflow, "NSM1 section size overflow", 56u));
    }
    if (expectedTotal != body.Size()) {
        return Result<Nsm1Map>::Failure(
            MakeFormatError(ErrorCode::InvalidEncoding, "NSM1 payload length mismatch",
                            static_cast<uint32_t>(body.Size())));
    }

    Nsm1Map map{};
    map.header.version = version;
    map.header.rowSize = rowSize;
    map.header.variant = variant;
    map.header.rowCount = rowCount;
    map.header.atlasGuid = atlasGuid;
    map.header.nat2Sha256 = nat2Hash;
    map.header.contourBytes = contourBytes;
    map.rows = Array<Nsm1SpriteRow>(allocator);
    map.contourVertices = Array<Vec2>(allocator);
    map.contourIndices = Array<uint32_t>(allocator);
    map.rowVertexStarts = Array<uint32_t>(allocator);
    map.rowIndexStarts = Array<uint32_t>(allocator);
    if (!map.rows.Reserve(rowCount) || !map.rowVertexStarts.Reserve(rowCount) ||
        !map.rowIndexStarts.Reserve(rowCount)) {
        return Result<Nsm1Map>::Failure(MakeFormatError(ErrorCode::OutOfMemory, "NSM1 row allocation failed", 0u));
    }

    uint64_t prevGuid = 0u;
    uint64_t totalContourVerts = 0u;
    uint64_t totalContourIndices = 0u;
    uint64_t expectedContourCursor = 0u;
    bool anyNonTransparent = false;

    for (uint32_t i = 0u; i < rowCount; ++i) {
        const size_t off = kNsm1HeaderBytes + static_cast<size_t>(i) * kNsm1RowBytes;
        Nsm1SpriteRow row{};
        row.spriteGuid = ReadU64LE(raw + off + 0u);
        row.sourceTextureGuid = ReadU64LE(raw + off + 8u);
        row.sliceX = ReadU16LE(raw + off + 16u);
        row.sliceY = ReadU16LE(raw + off + 18u);
        row.sliceW = ReadU16LE(raw + off + 20u);
        row.sliceH = ReadU16LE(raw + off + 22u);
        row.cropX = ReadU16LE(raw + off + 24u);
        row.cropY = ReadU16LE(raw + off + 26u);
        row.cropW = ReadU16LE(raw + off + 28u);
        row.cropH = ReadU16LE(raw + off + 30u);
        row.pixelsPerUnit = ReadF32LE(raw + off + 32u);
        row.pivotX = ReadF32LE(raw + off + 36u);
        row.pivotY = ReadF32LE(raw + off + 40u);
        row.borderLeft = ReadU16LE(raw + off + 44u);
        row.borderTop = ReadU16LE(raw + off + 46u);
        row.borderRight = ReadU16LE(raw + off + 48u);
        row.borderBottom = ReadU16LE(raw + off + 50u);
        row.flags = ReadU32LE(raw + off + 52u);
        row.scaleNum = ReadU32LE(raw + off + 56u);
        row.scaleDen = ReadU32LE(raw + off + 60u);
        row.contourOffset = ReadU32LE(raw + off + 64u);
        row.contourVertexCount = ReadU32LE(raw + off + 68u);
        row.contourIndexCount = ReadU32LE(raw + off + 72u);
        const uint32_t rowReserved = ReadU32LE(raw + off + 76u);

        if (row.spriteGuid == 0u || row.sourceTextureGuid == 0u) {
            return Result<Nsm1Map>::Failure(
                MakeFormatError(ErrorCode::InvalidEncoding, "NSM1 GUIDs must be non-zero", static_cast<uint32_t>(off)));
        }
        if (i > 0u && row.spriteGuid <= prevGuid) {
            return Result<Nsm1Map>::Failure(
                MakeFormatError(ErrorCode::DuplicateKey, "NSM1 spriteGuid must be strictly ascending",
                                static_cast<uint32_t>(off)));
        }
        prevGuid = row.spriteGuid;

        if (rowReserved != 0u || (row.flags & ~kNsm1KnownFlagsMask) != 0u) {
            return Result<Nsm1Map>::Failure(
                MakeFormatError(ErrorCode::InvalidEncoding, "NSM1 unknown row flags or non-zero reserved",
                                static_cast<uint32_t>(off + 52u)));
        }
        if (row.sliceW == 0u || row.sliceH == 0u) {
            return Result<Nsm1Map>::Failure(
                MakeFormatError(ErrorCode::InvalidEncoding, "NSM1 slice dimensions must be positive",
                                static_cast<uint32_t>(off + 20u)));
        }
        if (!IsFiniteFloat(row.pixelsPerUnit) || !(row.pixelsPerUnit > 0.0f) ||
            !IsFiniteFloat(static_cast<float>(row.sliceW) / row.pixelsPerUnit) ||
            !IsFiniteFloat(static_cast<float>(row.sliceH) / row.pixelsPerUnit) || !IsFiniteFloat(row.pivotX) ||
            !IsFiniteFloat(row.pivotY)) {
            return Result<Nsm1Map>::Failure(
                MakeFormatError(ErrorCode::InvalidEncoding, "NSM1 non-finite or non-positive ppu/pivot",
                                static_cast<uint32_t>(off + 32u)));
        }
        if (static_cast<uint32_t>(row.borderLeft) + static_cast<uint32_t>(row.borderRight) > row.sliceW ||
            static_cast<uint32_t>(row.borderTop) + static_cast<uint32_t>(row.borderBottom) > row.sliceH) {
            return Result<Nsm1Map>::Failure(
                MakeFormatError(ErrorCode::InvalidEncoding, "NSM1 border sum exceeds slice dimension",
                                static_cast<uint32_t>(off + 44u)));
        }
        if (row.scaleNum == 0u || row.scaleDen == 0u) {
            return Result<Nsm1Map>::Failure(
                MakeFormatError(ErrorCode::InvalidEncoding, "NSM1 scale ratio must be positive",
                                static_cast<uint32_t>(off + 56u)));
        }

        if (row.IsFullyTransparent()) {
            if (row.cropX != 0u || row.cropY != 0u || row.cropW != 0u || row.cropH != 0u || row.IsRotated90CW() ||
                row.contourOffset != 0u || row.contourVertexCount != 0u || row.contourIndexCount != 0u) {
                return Result<Nsm1Map>::Failure(
                    MakeFormatError(ErrorCode::InvalidEncoding,
                                    "NSM1 transparent row must zero crop, rotation, and contour fields",
                                    static_cast<uint32_t>(off + 24u)));
            }
        } else {
            anyNonTransparent = true;
            const uint32_t cropEndX = static_cast<uint32_t>(row.cropX) + static_cast<uint32_t>(row.cropW);
            const uint32_t cropEndY = static_cast<uint32_t>(row.cropY) + static_cast<uint32_t>(row.cropH);
            if (row.cropW == 0u || row.cropH == 0u || cropEndX > row.sliceW || cropEndY > row.sliceH) {
                return Result<Nsm1Map>::Failure(
                    MakeFormatError(ErrorCode::InvalidEncoding, "NSM1 crop rect out of slice bounds",
                                    static_cast<uint32_t>(off + 24u)));
            }
            const Result<uint32_t> scaledWRes = ComputeScaledAtlasDimension(row.cropW, row.scaleNum, row.scaleDen);
            if (scaledWRes.IsErr()) {
                return Result<Nsm1Map>::Failure(scaledWRes.GetError());
            }
            const Result<uint32_t> scaledHRes = ComputeScaledAtlasDimension(row.cropH, row.scaleNum, row.scaleDen);
            if (scaledHRes.IsErr()) {
                return Result<Nsm1Map>::Failure(scaledHRes.GetError());
            }

            if (row.contourVertexCount == 0u && row.contourIndexCount == 0u) {
                if (row.contourOffset != 0u) {
                    return Result<Nsm1Map>::Failure(
                        MakeFormatError(ErrorCode::InvalidEncoding, "NSM1 empty contour must zero offset",
                                        static_cast<uint32_t>(off + 64u)));
                }
            } else {
                if (row.contourVertexCount < 3u || row.contourIndexCount < 3u || (row.contourIndexCount % 3u) != 0u) {
                    return Result<Nsm1Map>::Failure(
                        MakeFormatError(ErrorCode::InvalidEncoding, "NSM1 invalid contour counts",
                                        static_cast<uint32_t>(off + 68u)));
                }
                if (static_cast<uint64_t>(row.contourOffset) != expectedContourCursor) {
                    return Result<Nsm1Map>::Failure(
                        MakeFormatError(ErrorCode::InvalidEncoding, "NSM1 contour offset not contiguous in row order",
                                        static_cast<uint32_t>(off + 64u)));
                }
                uint64_t vertBytes = 0u;
                uint64_t idxBytes = 0u;
                uint64_t rowContourBytes = 0u;
                uint64_t nextCursor = 0u;
                if (!CheckedMulU64(row.contourVertexCount, 8u, vertBytes) ||
                    !CheckedMulU64(row.contourIndexCount, 4u, idxBytes) ||
                    !CheckedAddU64(vertBytes, idxBytes, rowContourBytes) ||
                    !CheckedAddU64(expectedContourCursor, rowContourBytes, nextCursor) ||
                    nextCursor > contourBytes) {
                    return Result<Nsm1Map>::Failure(
                        MakeFormatError(ErrorCode::InvalidEncoding, "NSM1 contour bytes exceed contour section",
                                        static_cast<uint32_t>(off + 64u)));
                }
                expectedContourCursor = nextCursor;
                if (!CheckedAddU64(totalContourVerts, row.contourVertexCount, totalContourVerts) ||
                    !CheckedAddU64(totalContourIndices, row.contourIndexCount, totalContourIndices)) {
                    return Result<Nsm1Map>::Failure(
                        MakeFormatError(ErrorCode::Overflow, "NSM1 contour count overflow", i));
                }
            }
        }

        (void)map.rows.TryPushBack(row);
    }

    if (expectedContourCursor != contourBytes) {
        return Result<Nsm1Map>::Failure(
            MakeFormatError(ErrorCode::InvalidEncoding, "NSM1 unused trailing bytes in contour section", contourBytes));
    }

    if (!anyNonTransparent) {
        if (atlasGuid != 0u || !nat2Hash.IsAllZero()) {
            return Result<Nsm1Map>::Failure(
                MakeFormatError(ErrorCode::InvalidEncoding,
                                "NSM1 all-transparent map must have zero atlasGuid and zero NAT2 hash", 16u));
        }
    } else {
        if (atlasGuid == 0u || nat2Hash.IsAllZero()) {
            return Result<Nsm1Map>::Failure(
                MakeFormatError(ErrorCode::MissingDependency,
                                "NSM1 non-empty map requires non-zero atlasGuid and NAT2 hash", 16u));
        }
    }

    if (totalContourVerts > 0u) {
        if (!map.contourVertices.Reserve(static_cast<size_t>(totalContourVerts)) ||
            !map.contourIndices.Reserve(static_cast<size_t>(totalContourIndices))) {
            return Result<Nsm1Map>::Failure(
                MakeFormatError(ErrorCode::OutOfMemory, "NSM1 contour allocation failed", 0u));
        }
    }

    for (uint32_t i = 0u; i < rowCount; ++i) {
        const Nsm1SpriteRow& row = map.rows[i];
        const uint32_t vStart = static_cast<uint32_t>(map.contourVertices.Size());
        const uint32_t iStart = static_cast<uint32_t>(map.contourIndices.Size());
        (void)map.rowVertexStarts.TryPushBack(vStart);
        (void)map.rowIndexStarts.TryPushBack(iStart);

        if (row.contourVertexCount == 0u) {
            continue;
        }

        const size_t base = static_cast<size_t>(contourSectionStart) + static_cast<size_t>(row.contourOffset);
        const float minX = static_cast<float>(row.cropX);
        const float minY = static_cast<float>(row.cropY);
        const float maxX = static_cast<float>(static_cast<uint32_t>(row.cropX) + static_cast<uint32_t>(row.cropW));
        const float maxY = static_cast<float>(static_cast<uint32_t>(row.cropY) + static_cast<uint32_t>(row.cropH));

        for (uint32_t v = 0u; v < row.contourVertexCount; ++v) {
            const size_t vOff = base + static_cast<size_t>(v) * 8u;
            const float x = ReadF32LE(raw + vOff);
            const float y = ReadF32LE(raw + vOff + 4u);
            if (!IsFiniteFloat(x) || !IsFiniteFloat(y) || x < minX - 1e-4f || x > maxX + 1e-4f || y < minY - 1e-4f ||
                y > maxY + 1e-4f) {
                return Result<Nsm1Map>::Failure(
                    MakeFormatError(ErrorCode::InvalidEncoding, "NSM1 contour vertex out of crop bounds", i));
            }
            (void)map.contourVertices.TryPushBack(Vec2(x, y));
        }

        const size_t idxBase = base + static_cast<size_t>(row.contourVertexCount) * 8u;
        double doubleAreaSum = 0.0;
        for (uint32_t t = 0u; t < row.contourIndexCount; t += 3u) {
            const uint32_t i0 = ReadU32LE(raw + idxBase + static_cast<size_t>(t + 0u) * 4u);
            const uint32_t i1 = ReadU32LE(raw + idxBase + static_cast<size_t>(t + 1u) * 4u);
            const uint32_t i2 = ReadU32LE(raw + idxBase + static_cast<size_t>(t + 2u) * 4u);
            if (i0 >= row.contourVertexCount || i1 >= row.contourVertexCount || i2 >= row.contourVertexCount) {
                return Result<Nsm1Map>::Failure(
                    MakeFormatError(ErrorCode::InvalidEncoding, "NSM1 contour index out of vertex bounds", i));
            }
            const Vec2& p0 = map.contourVertices[vStart + i0];
            const Vec2& p1 = map.contourVertices[vStart + i1];
            const Vec2& p2 = map.contourVertices[vStart + i2];
            const double cross = static_cast<double>(p1.x - p0.x) * static_cast<double>(p2.y - p0.y) -
                                 static_cast<double>(p1.y - p0.y) * static_cast<double>(p2.x - p0.x);
            doubleAreaSum += cross < 0.0 ? -cross : cross;
            (void)map.contourIndices.TryPushBack(i0);
            (void)map.contourIndices.TryPushBack(i1);
            (void)map.contourIndices.TryPushBack(i2);
        }
        if (!(doubleAreaSum > 1e-6)) {
            return Result<Nsm1Map>::Failure(
                MakeFormatError(ErrorCode::InvalidEncoding, "NSM1 contour has zero area", i));
        }
    }

    return Result<Nsm1Map>(std::move(map));
}

Result<BoundSpriteAtlas> BindNsm1WithNat2(const Nsm1Map& map, const Nat2Archive* nat2,
                                          Span<const uint8_t> rawNat2Payload, AllocatorContext allocator) noexcept {
    if (!allocator.IsValid()) {
        return Result<BoundSpriteAtlas>::Failure(MakeFormatError(ErrorCode::InvalidArgument, "invalid allocator", 0u));
    }
    if (!rawNat2Payload.IsEmpty() && rawNat2Payload.Data() == nullptr) {
        return Result<BoundSpriteAtlas>::Failure(
            MakeFormatError(ErrorCode::InvalidArgument, "null NAT2 payload span with non-zero size", 0u));
    }
    if (map.rows.IsEmpty() || map.rows.Size() > kMaxAtlasTiles) {
        return Result<BoundSpriteAtlas>::Failure(
            MakeFormatError(ErrorCode::InvalidArgument, "NSM1 row count out of [1..4096]", 0u));
    }
    if (map.rowVertexStarts.Size() != map.rows.Size() || map.rowIndexStarts.Size() != map.rows.Size()) {
        return Result<BoundSpriteAtlas>::Failure(
            MakeFormatError(ErrorCode::InvalidArgument, "NSM1 contour start tables do not match row count", 0u));
    }

    bool anyNonTransparent = false;
    uint64_t prevRowGuid = 0u;
    for (size_t i = 0u; i < map.rows.Size(); ++i) {
        const Nsm1SpriteRow& r = map.rows[i];
        if (r.spriteGuid == 0u || r.sourceTextureGuid == 0u) {
            return Result<BoundSpriteAtlas>::Failure(
                MakeFormatError(ErrorCode::InvalidArgument, "NSM1 row GUIDs must be non-zero",
                                static_cast<uint32_t>(i)));
        }
        if (i > 0u && r.spriteGuid <= prevRowGuid) {
            return Result<BoundSpriteAtlas>::Failure(
                MakeFormatError(ErrorCode::DuplicateKey, "NSM1 rows must have strictly ascending spriteGuid",
                                static_cast<uint32_t>(i)));
        }
        prevRowGuid = r.spriteGuid;
        if ((r.flags & ~kNsm1KnownFlagsMask) != 0u || r.sliceW == 0u || r.sliceH == 0u ||
            !IsFiniteFloat(r.pixelsPerUnit) || !(r.pixelsPerUnit > 0.0f) ||
            !IsFiniteFloat(static_cast<float>(r.sliceW) / r.pixelsPerUnit) ||
            !IsFiniteFloat(static_cast<float>(r.sliceH) / r.pixelsPerUnit) || !IsFiniteFloat(r.pivotX) ||
            !IsFiniteFloat(r.pivotY) || r.scaleNum == 0u || r.scaleDen == 0u ||
            static_cast<uint32_t>(r.borderLeft) + static_cast<uint32_t>(r.borderRight) > r.sliceW ||
            static_cast<uint32_t>(r.borderTop) + static_cast<uint32_t>(r.borderBottom) > r.sliceH) {
            return Result<BoundSpriteAtlas>::Failure(
                MakeFormatError(ErrorCode::InvalidArgument, "NSM1 row metadata invalid", static_cast<uint32_t>(i)));
        }
        if (r.IsFullyTransparent()) {
            if (r.cropX != 0u || r.cropY != 0u || r.cropW != 0u || r.cropH != 0u || r.IsRotated90CW() ||
                r.contourVertexCount != 0u || r.contourIndexCount != 0u) {
                return Result<BoundSpriteAtlas>::Failure(
                    MakeFormatError(ErrorCode::InvalidArgument, "NSM1 transparent row has non-zero crop/contour",
                                    static_cast<uint32_t>(i)));
            }
        } else {
            anyNonTransparent = true;
            const uint32_t cropEndX = static_cast<uint32_t>(r.cropX) + static_cast<uint32_t>(r.cropW);
            const uint32_t cropEndY = static_cast<uint32_t>(r.cropY) + static_cast<uint32_t>(r.cropH);
            if (r.cropW == 0u || r.cropH == 0u || cropEndX > r.sliceW || cropEndY > r.sliceH) {
                return Result<BoundSpriteAtlas>::Failure(
                    MakeFormatError(ErrorCode::InvalidArgument, "NSM1 row crop rect out of slice bounds",
                                    static_cast<uint32_t>(i)));
            }
            if (r.contourVertexCount != 0u || r.contourIndexCount != 0u) {
                const uint32_t vStart = map.rowVertexStarts[i];
                const uint32_t iStart = map.rowIndexStarts[i];
                if (r.contourVertexCount < 3u || r.contourIndexCount < 3u || (r.contourIndexCount % 3u) != 0u ||
                    vStart > map.contourVertices.Size() ||
                    r.contourVertexCount > map.contourVertices.Size() - vStart ||
                    iStart > map.contourIndices.Size() ||
                    r.contourIndexCount > map.contourIndices.Size() - iStart) {
                    return Result<BoundSpriteAtlas>::Failure(
                        MakeFormatError(ErrorCode::InvalidArgument, "NSM1 row contour span out of bounds",
                                        static_cast<uint32_t>(i)));
                }
            }
        }
    }

    BoundSpriteAtlas bound{};
    bound.atlasGuid = map.header.atlasGuid;
    bound.variant = map.header.variant;
    bound.nat2Sha256 = map.header.nat2Sha256;
    bound.pages = Array<Nat2PageDesc>(allocator);
    bound.entries = Array<BoundSpriteEntry>(allocator);
    bound.contourVertices = Array<Vec2>(allocator);
    bound.contourIndices = Array<uint32_t>(allocator);

    if (!bound.entries.Reserve(map.rows.Size()) ||
        (map.contourVertices.Size() > 0u && !bound.contourVertices.Reserve(map.contourVertices.Size())) ||
        (map.contourIndices.Size() > 0u && !bound.contourIndices.Reserve(map.contourIndices.Size()))) {
        return Result<BoundSpriteAtlas>::Failure(
            MakeFormatError(ErrorCode::OutOfMemory, "BoundSpriteAtlas allocation failed", 0u));
    }

    for (size_t i = 0u; i < map.contourVertices.Size(); ++i) {
        (void)bound.contourVertices.TryPushBack(map.contourVertices[i]);
    }
    for (size_t i = 0u; i < map.contourIndices.Size(); ++i) {
        (void)bound.contourIndices.TryPushBack(map.contourIndices[i]);
    }

    if (!anyNonTransparent) {
        if (map.header.atlasGuid != 0u || !map.header.nat2Sha256.IsAllZero()) {
            return Result<BoundSpriteAtlas>::Failure(
                MakeFormatError(ErrorCode::InvalidArgument,
                                "all-transparent NSM1 must have zero atlasGuid and zero NAT2 hash", 0u));
        }
        if (nat2 != nullptr || !rawNat2Payload.IsEmpty()) {
            return Result<BoundSpriteAtlas>::Failure(
                MakeFormatError(ErrorCode::InvalidArgument, "all-transparent NSM1 must not bind a NAT2 archive", 0u));
        }
        for (size_t i = 0u; i < map.rows.Size(); ++i) {
            BoundSpriteEntry entry{};
            entry.logical = map.rows[i];
            entry.hasPhysicalTile = false;
            (void)bound.entries.TryPushBack(entry);
        }
        return Result<BoundSpriteAtlas>(std::move(bound));
    }

    if (map.header.atlasGuid == 0u || map.header.nat2Sha256.IsAllZero()) {
        return Result<BoundSpriteAtlas>::Failure(
            MakeFormatError(ErrorCode::MissingDependency,
                            "non-empty NSM1 requires non-zero atlasGuid and NAT2 hash", 0u));
    }
    if (nat2 == nullptr || rawNat2Payload.IsEmpty()) {
        return Result<BoundSpriteAtlas>::Failure(
            MakeFormatError(ErrorCode::MissingDependency, "non-empty NSM1 requires NAT2 payload", 0u));
    }
    if ((nat2->flags & ~kNat2KnownFlagsMask) != 0u || nat2->pages.IsEmpty() || nat2->pages.Size() > kMaxAtlasPages ||
        nat2->tiles.IsEmpty() || nat2->tiles.Size() > kMaxAtlasTiles ||
        nat2->totalBytes != static_cast<uint64_t>(rawNat2Payload.Size())) {
        return Result<BoundSpriteAtlas>::Failure(
            MakeFormatError(ErrorCode::InvalidArgument, "NAT2 archive metadata invalid or mismatched", 0u));
    }

    const Sha256Digest actualHash = ComputeSha256(rawNat2Payload);
    if (actualHash != map.header.nat2Sha256) {
        return Result<BoundSpriteAtlas>::Failure(
            MakeFormatError(ErrorCode::IncompatibleContent, "NAT2 SHA-256 mismatch with NSM1 header", 0u));
    }

    bound.nat2Flags = nat2->flags;
    bound.pageCount = static_cast<uint32_t>(nat2->pages.Size());
    if (!bound.pages.Reserve(nat2->pages.Size())) {
        return Result<BoundSpriteAtlas>::Failure(
            MakeFormatError(ErrorCode::OutOfMemory, "BoundSpriteAtlas page allocation failed", 0u));
    }
    for (size_t i = 0u; i < nat2->pages.Size(); ++i) {
        const Nat2PageDesc& pg = nat2->pages[i];
        if (pg.width < kMinAtlasDimension || pg.width > kMaxAtlasDimension || pg.height < kMinAtlasDimension ||
            pg.height > kMaxAtlasDimension) {
            return Result<BoundSpriteAtlas>::Failure(
                MakeFormatError(ErrorCode::InvalidArgument, "NAT2 page dimensions out of [3..4096]",
                                static_cast<uint32_t>(i)));
        }
        (void)bound.pages.TryPushBack(pg);
    }

    // Linear scan pairing of strictly-sorted NSM1 rows and NAT2 tiles (sprite.md §2.2).
    size_t tileCursor = 0u;
    for (size_t i = 0u; i < map.rows.Size(); ++i) {
        const Nsm1SpriteRow& row = map.rows[i];
        BoundSpriteEntry entry{};
        entry.logical = row;
        entry.contourVertexStart = map.rowVertexStarts[i];
        entry.contourVertexCount = row.contourVertexCount;
        entry.contourIndexStart = map.rowIndexStarts[i];
        entry.contourIndexCount = row.contourIndexCount;

        if (row.IsFullyTransparent()) {
            entry.hasPhysicalTile = false;
            (void)bound.entries.TryPushBack(entry);
            continue;
        }

        if (tileCursor >= nat2->tiles.Size()) {
            return Result<BoundSpriteAtlas>::Failure(
                MakeFormatError(ErrorCode::MissingDependency, "NAT2 missing tile for non-transparent NSM1 row",
                                static_cast<uint32_t>(i)));
        }
        const Nat2TileDesc& tile = nat2->tiles[tileCursor++];
        if (tile.spriteGuid != row.spriteGuid) {
            return Result<BoundSpriteAtlas>::Failure(
                MakeFormatError(ErrorCode::IncompatibleContent, "NSM1/NAT2 spriteGuid mismatch during sorted pairing",
                                static_cast<uint32_t>(i)));
        }

        const Result<uint32_t> scaledWRes = ComputeScaledAtlasDimension(row.cropW, row.scaleNum, row.scaleDen);
        const Result<uint32_t> scaledHRes = ComputeScaledAtlasDimension(row.cropH, row.scaleNum, row.scaleDen);
        if (scaledWRes.IsErr()) {
            return Result<BoundSpriteAtlas>::Failure(scaledWRes.GetError());
        }
        if (scaledHRes.IsErr()) {
            return Result<BoundSpriteAtlas>::Failure(scaledHRes.GetError());
        }

        const uint32_t expectedPhysW = row.IsRotated90CW() ? scaledHRes.Value() : scaledWRes.Value();
        const uint32_t expectedPhysH = row.IsRotated90CW() ? scaledWRes.Value() : scaledHRes.Value();
        if (tile.w != expectedPhysW || tile.h != expectedPhysH) {
            return Result<BoundSpriteAtlas>::Failure(
                MakeFormatError(ErrorCode::IncompatibleContent,
                                "NAT2 tile physical dimensions contradict NSM1 crop/scale/rotation",
                                static_cast<uint32_t>(i)));
        }

        if (tile.pageIndex >= nat2->pages.Size()) {
            return Result<BoundSpriteAtlas>::Failure(
                MakeFormatError(ErrorCode::InvalidArgument, "NAT2 tile page index out of bounds",
                                static_cast<uint32_t>(i)));
        }
        const Nat2PageDesc& pg = nat2->pages[tile.pageIndex];
        const uint32_t tileEndX = static_cast<uint32_t>(tile.x) + static_cast<uint32_t>(tile.w);
        const uint32_t tileEndY = static_cast<uint32_t>(tile.y) + static_cast<uint32_t>(tile.h);
        if (tile.x < 1u || tile.y < 1u || tileEndX + 1u > pg.width || tileEndY + 1u > pg.height) {
            return Result<BoundSpriteAtlas>::Failure(
                MakeFormatError(ErrorCode::InvalidArgument, "NAT2 tile out of page safety bounds",
                                static_cast<uint32_t>(i)));
        }
        entry.hasPhysicalTile = true;
        entry.pageIndex = tile.pageIndex;
        entry.pageWidth = pg.width;
        entry.pageHeight = pg.height;
        entry.physX = tile.x;
        entry.physY = tile.y;
        entry.physW = tile.w;
        entry.physH = tile.h;
        (void)bound.entries.TryPushBack(entry);
    }

    if (tileCursor != nat2->tiles.Size()) {
        return Result<BoundSpriteAtlas>::Failure(
            MakeFormatError(ErrorCode::IncompatibleContent, "NAT2 contains unreferenced extra tiles",
                            static_cast<uint32_t>(tileCursor)));
    }

    return Result<BoundSpriteAtlas>(std::move(bound));
}

Result<Array<uint8_t>> SerializeNat2(uint32_t flags, Span<const Nat2SerializePageInput> pages,
                                     Span<const Nat2TileDesc> tiles, AllocatorContext allocator) noexcept {
    if (!allocator.IsValid()) {
        return Result<Array<uint8_t>>::Failure(MakeFormatError(ErrorCode::InvalidArgument, "invalid allocator", 0u));
    }
    if ((flags & ~kNat2KnownFlagsMask) != 0u || pages.IsEmpty() || pages.Data() == nullptr ||
        pages.Size() > kMaxAtlasPages || tiles.IsEmpty() || tiles.Data() == nullptr ||
        tiles.Size() > kMaxAtlasTiles) {
        return Result<Array<uint8_t>>::Failure(
            MakeFormatError(ErrorCode::InvalidArgument, "invalid SerializeNat2 parameters", 0u));
    }

    uint64_t tileTableOffset = 20u + static_cast<uint64_t>(pages.Size()) * 16u;
    uint64_t pixelOffset = tileTableOffset + static_cast<uint64_t>(tiles.Size()) * 20u;
    uint64_t totalBytes = pixelOffset;
    for (size_t i = 0u; i < pages.Size(); ++i) {
        const uint64_t pageBytes = static_cast<uint64_t>(pages[i].width) * static_cast<uint64_t>(pages[i].height) * 4u;
        if (!pages[i].pixels.IsEmpty() && (pages[i].pixels.Data() == nullptr || pages[i].pixels.Size() != pageBytes)) {
            return Result<Array<uint8_t>>::Failure(
                MakeFormatError(ErrorCode::InvalidArgument, "SerializeNat2 page pixel byte length mismatch",
                                static_cast<uint32_t>(i)));
        }
        if (!CheckedAddU64(totalBytes, pageBytes, totalBytes)) {
            return Result<Array<uint8_t>>::Failure(MakeFormatError(ErrorCode::Overflow, "NAT2 total size overflow", 0u));
        }
    }
    if (totalBytes > UINT32_MAX) {
        return Result<Array<uint8_t>>::Failure(MakeFormatError(ErrorCode::OutOfCapacity, "NAT2 exceeds 4GiB", 0u));
    }

    Array<uint8_t> out(allocator);
    if (!out.Reserve(static_cast<size_t>(totalBytes))) {
        return Result<Array<uint8_t>>::Failure(MakeFormatError(ErrorCode::OutOfMemory, "SerializeNat2 alloc failed", 0u));
    }
    for (uint64_t i = 0u; i < totalBytes; ++i) {
        (void)out.TryPushBack(0u);
    }

    uint8_t* dst = out.Data();
    dst[0] = 'N';
    dst[1] = 'A';
    dst[2] = 'T';
    dst[3] = '2';
    WriteU32LE(dst + 4u, flags);
    WriteU32LE(dst + 8u, static_cast<uint32_t>(pages.Size()));
    WriteU32LE(dst + 12u, static_cast<uint32_t>(tiles.Size()));
    WriteU32LE(dst + 16u, 0u);

    uint64_t cursor = pixelOffset;
    for (size_t i = 0u; i < pages.Size(); ++i) {
        const uint64_t pageBytes = static_cast<uint64_t>(pages[i].width) * static_cast<uint64_t>(pages[i].height) * 4u;
        const size_t off = 20u + i * 16u;
        WriteU16LE(dst + off + 0u, pages[i].width);
        WriteU16LE(dst + off + 2u, pages[i].height);
        WriteU32LE(dst + off + 4u, static_cast<uint32_t>(cursor));
        WriteU32LE(dst + off + 8u, static_cast<uint32_t>(pageBytes));
        WriteU32LE(dst + off + 12u, 0u);
        if (!pages[i].pixels.IsEmpty()) {
            std::memcpy(dst + cursor, pages[i].pixels.Data(), static_cast<size_t>(pageBytes));
        }
        cursor += pageBytes;
    }

    for (size_t i = 0u; i < tiles.Size(); ++i) {
        const size_t off = static_cast<size_t>(tileTableOffset) + i * 20u;
        WriteU64LE(dst + off + 0u, tiles[i].spriteGuid);
        WriteU16LE(dst + off + 8u, tiles[i].x);
        WriteU16LE(dst + off + 10u, tiles[i].y);
        WriteU16LE(dst + off + 12u, tiles[i].w);
        WriteU16LE(dst + off + 14u, tiles[i].h);
        WriteU16LE(dst + off + 16u, tiles[i].pageIndex);
        WriteU16LE(dst + off + 18u, 0u);
    }

    return Result<Array<uint8_t>>(std::move(out));
}

Result<Array<uint8_t>> SerializeNsm1(const Nsm1Header& header, Span<const Nsm1SerializeRowInput> rows,
                                     bool wrapWithNbl1Envelope, AllocatorContext allocator) noexcept {
    if (!allocator.IsValid()) {
        return Result<Array<uint8_t>>::Failure(MakeFormatError(ErrorCode::InvalidArgument, "invalid allocator", 0u));
    }
    if (rows.IsEmpty() || rows.Data() == nullptr || rows.Size() > kMaxAtlasTiles) {
        return Result<Array<uint8_t>>::Failure(
            MakeFormatError(ErrorCode::InvalidArgument, "SerializeNsm1 row count out of range", 0u));
    }

    uint64_t contourTotalBytes = 0u;
    for (size_t i = 0u; i < rows.Size(); ++i) {
        if ((!rows[i].contourVertices.IsEmpty() && rows[i].contourVertices.Data() == nullptr) ||
            (!rows[i].contourIndices.IsEmpty() && rows[i].contourIndices.Data() == nullptr)) {
            return Result<Array<uint8_t>>::Failure(
                MakeFormatError(ErrorCode::InvalidArgument, "SerializeNsm1 null contour span",
                                static_cast<uint32_t>(i)));
        }
        uint64_t vb = 0u;
        uint64_t ib = 0u;
        if (rows[i].contourVertices.Size() > UINT32_MAX || rows[i].contourIndices.Size() > UINT32_MAX ||
            !CheckedMulU64(static_cast<uint64_t>(rows[i].contourVertices.Size()), 8u, vb) ||
            !CheckedMulU64(static_cast<uint64_t>(rows[i].contourIndices.Size()), 4u, ib) ||
            !CheckedAddU64(contourTotalBytes, vb, contourTotalBytes) ||
            !CheckedAddU64(contourTotalBytes, ib, contourTotalBytes) || contourTotalBytes > UINT32_MAX) {
            return Result<Array<uint8_t>>::Failure(
                MakeFormatError(ErrorCode::Overflow, "SerializeNsm1 contour size overflow", static_cast<uint32_t>(i)));
        }
    }

    const uint64_t prefixBytes = wrapWithNbl1Envelope ? 4u : 0u;
    const uint64_t rowsBytes = static_cast<uint64_t>(rows.Size()) * kNsm1RowBytes;
    uint64_t totalBytes = 0u;
    if (!CheckedAddU64(prefixBytes + kNsm1HeaderBytes, rowsBytes, totalBytes) ||
        !CheckedAddU64(totalBytes, contourTotalBytes, totalBytes) || totalBytes > UINT32_MAX) {
        return Result<Array<uint8_t>>::Failure(MakeFormatError(ErrorCode::Overflow, "SerializeNsm1 total overflow", 0u));
    }

    Array<uint8_t> out(allocator);
    if (!out.Reserve(static_cast<size_t>(totalBytes))) {
        return Result<Array<uint8_t>>::Failure(MakeFormatError(ErrorCode::OutOfMemory, "SerializeNsm1 alloc failed", 0u));
    }
    for (uint64_t i = 0u; i < totalBytes; ++i) {
        (void)out.TryPushBack(0u);
    }

    uint8_t* body = out.Data();
    if (wrapWithNbl1Envelope) {
        body[0] = 'N';
        body[1] = 'B';
        body[2] = 'L';
        body[3] = '1';
        body += 4u;
    }

    body[0] = 'N';
    body[1] = 'S';
    body[2] = 'M';
    body[3] = '1';
    WriteU16LE(body + 4u, kNsm1FormatVersion);
    WriteU16LE(body + 6u, kNsm1RowBytes);
    WriteU32LE(body + 8u, header.variant);
    WriteU32LE(body + 12u, static_cast<uint32_t>(rows.Size()));
    WriteU64LE(body + 16u, header.atlasGuid);
    std::memcpy(body + 24u, header.nat2Sha256.bytes.Data(), 32u);
    WriteU32LE(body + 56u, static_cast<uint32_t>(contourTotalBytes));
    WriteU32LE(body + 60u, 0u);

    const size_t contourSectionOffset = kNsm1HeaderBytes + static_cast<size_t>(rowsBytes);
    uint32_t contourCursor = 0u;

    for (size_t i = 0u; i < rows.Size(); ++i) {
        const Nsm1SpriteRow& r = rows[i].row;
        const size_t off = kNsm1HeaderBytes + i * kNsm1RowBytes;
        WriteU64LE(body + off + 0u, r.spriteGuid);
        WriteU64LE(body + off + 8u, r.sourceTextureGuid);
        WriteU16LE(body + off + 16u, r.sliceX);
        WriteU16LE(body + off + 18u, r.sliceY);
        WriteU16LE(body + off + 20u, r.sliceW);
        WriteU16LE(body + off + 22u, r.sliceH);
        WriteU16LE(body + off + 24u, r.cropX);
        WriteU16LE(body + off + 26u, r.cropY);
        WriteU16LE(body + off + 28u, r.cropW);
        WriteU16LE(body + off + 30u, r.cropH);
        WriteF32LE(body + off + 32u, r.pixelsPerUnit);
        WriteF32LE(body + off + 36u, r.pivotX);
        WriteF32LE(body + off + 40u, r.pivotY);
        WriteU16LE(body + off + 44u, r.borderLeft);
        WriteU16LE(body + off + 46u, r.borderTop);
        WriteU16LE(body + off + 48u, r.borderRight);
        WriteU16LE(body + off + 50u, r.borderBottom);
        WriteU32LE(body + off + 52u, r.flags);
        WriteU32LE(body + off + 56u, r.scaleNum);
        WriteU32LE(body + off + 60u, r.scaleDen);

        const uint32_t vCount = static_cast<uint32_t>(rows[i].contourVertices.Size());
        const uint32_t iCount = static_cast<uint32_t>(rows[i].contourIndices.Size());
        if (vCount > 0u || iCount > 0u) {
            WriteU32LE(body + off + 64u, contourCursor);
            WriteU32LE(body + off + 68u, vCount);
            WriteU32LE(body + off + 72u, iCount);
            WriteU32LE(body + off + 76u, 0u);

            uint8_t* cDst = body + contourSectionOffset + contourCursor;
            for (uint32_t v = 0u; v < vCount; ++v) {
                WriteF32LE(cDst + static_cast<size_t>(v) * 8u, rows[i].contourVertices[v].x);
                WriteF32LE(cDst + static_cast<size_t>(v) * 8u + 4u, rows[i].contourVertices[v].y);
            }
            uint8_t* iDst = cDst + static_cast<size_t>(vCount) * 8u;
            for (uint32_t k = 0u; k < iCount; ++k) {
                WriteU32LE(iDst + static_cast<size_t>(k) * 4u, rows[i].contourIndices[k]);
            }
            contourCursor += vCount * 8u + iCount * 4u;
        } else {
            WriteU32LE(body + off + 64u, 0u);
            WriteU32LE(body + off + 68u, 0u);
            WriteU32LE(body + off + 72u, 0u);
            WriteU32LE(body + off + 76u, 0u);
        }
    }

    return Result<Array<uint8_t>>(std::move(out));
}

} // namespace nova::presentation::sprites

#pragma once

#include <cstddef>
#include <cstdint>
#include <type_traits>

#include "sprite_types.hpp"

namespace nova::presentation::sprites {

// Frozen NAT2 / NSM1 / NBL1 wire-format constants (sprite.md §2.1 & §2.2).
inline constexpr uint32_t kNat2HeaderBytes = 20u;
inline constexpr uint32_t kNat2PageRecordBytes = 16u;
inline constexpr uint32_t kNat2TileRecordBytes = 20u;
inline constexpr uint32_t kNat2PixelBytesPerPixel = 4u;
inline constexpr uint32_t kNat2TileSafetyBorderPx = 1u;
inline constexpr uint32_t kNbl1EnvelopeBytes = 4u;
inline constexpr uint32_t kNsm1ContourVertexBytes = 8u;
inline constexpr uint32_t kNsm1ContourIndexBytes = 4u;
inline constexpr size_t kSha256DigestBytes = 32u;

static_assert(kNat2HeaderBytes == 20u && kNat2PageRecordBytes == 16u && kNat2TileRecordBytes == 20u);
static_assert(kNat2PixelBytesPerPixel == 4u && kNat2TileSafetyBorderPx == 1u);
static_assert(kNbl1EnvelopeBytes == 4u && kNsm1ContourVertexBytes == 8u && kNsm1ContourIndexBytes == 4u);
static_assert(kSha256DigestBytes == 32u);
static_assert(kMinAtlasDimension >= (2u * kNat2TileSafetyBorderPx + 1u));

// Overflow-safe wire-size calculation helpers for NAT2 / NSM1 binary containers.
[[nodiscard]] constexpr bool TryComputeNat2PagePixelBytes(uint16_t width, uint16_t height, uint64_t& outBytes) noexcept {
    if (width < kMinAtlasDimension || width > kMaxAtlasDimension || height < kMinAtlasDimension ||
        height > kMaxAtlasDimension) {
        return false;
    }
    outBytes = static_cast<uint64_t>(width) * static_cast<uint64_t>(height) * kNat2PixelBytesPerPixel;
    return true;
}

[[nodiscard]] constexpr bool TryComputeNat2WireBytes(uint32_t pageCount, uint32_t tileCount, uint64_t totalPixelBytes,
                                                     uint64_t& outTotalBytes) noexcept {
    if (pageCount == 0u || pageCount > kMaxAtlasPages || tileCount == 0u || tileCount > kMaxAtlasTiles) {
        return false;
    }
    const uint64_t headerAndTables = static_cast<uint64_t>(kNat2HeaderBytes) +
                                     static_cast<uint64_t>(pageCount) * kNat2PageRecordBytes +
                                     static_cast<uint64_t>(tileCount) * kNat2TileRecordBytes;
    if (totalPixelBytes > UINT64_MAX - headerAndTables) {
        return false;
    }
    outTotalBytes = headerAndTables + totalPixelBytes;
    return true;
}

[[nodiscard]] constexpr bool TryComputeNsm1WireBytes(uint32_t rowCount, uint32_t contourBytes, bool withNbl1Envelope,
                                                     uint64_t& outTotalBytes) noexcept {
    if (rowCount == 0u || rowCount > kMaxAtlasTiles) {
        return false;
    }
    const uint64_t prefix = withNbl1Envelope ? static_cast<uint64_t>(kNbl1EnvelopeBytes) : 0u;
    const uint64_t fixedBytes =
        prefix + static_cast<uint64_t>(kNsm1HeaderBytes) + static_cast<uint64_t>(rowCount) * kNsm1RowBytes;
    if (static_cast<uint64_t>(contourBytes) > UINT64_MAX - fixedBytes) {
        return false;
    }
    outTotalBytes = fixedBytes + static_cast<uint64_t>(contourBytes);
    return true;
}

struct Sha256Digest {
    FixedArray<uint8_t, 32> bytes{};

    [[nodiscard]] constexpr bool IsAllZero() const noexcept {
        for (size_t i = 0; i < 32u; ++i) {
            if (bytes[i] != 0u) {
                return false;
            }
        }
        return true;
    }

    [[nodiscard]] constexpr bool operator==(const Sha256Digest& other) const noexcept {
        for (size_t i = 0; i < 32u; ++i) {
            if (bytes[i] != other.bytes[i]) {
                return false;
            }
        }
        return true;
    }

    [[nodiscard]] constexpr bool operator!=(const Sha256Digest& other) const noexcept { return !(*this == other); }
};
static_assert(sizeof(Sha256Digest) == kSha256DigestBytes && alignof(Sha256Digest) == 1u);
static_assert(std::is_trivially_copyable_v<Sha256Digest> && std::is_standard_layout_v<Sha256Digest> &&
              std::is_trivially_destructible_v<Sha256Digest>);

// Pure zero-STL SHA-256 over raw bytes (used to validate NSM1 -> NAT2 payload digest).
[[nodiscard]] Sha256Digest ComputeSha256(Span<const uint8_t> data) noexcept;

// Checked scaled atlas dimension per sprite.md §2.3:
//   max(1, floor((2 * d * m + n) / (2 * n))) using checked 64-bit integer arithmetic.
[[nodiscard]] Result<uint32_t> ComputeScaledAtlasDimension(uint32_t logicalDim, uint32_t scaleNum,
                                                           uint32_t scaleDen) noexcept;

struct Nat2PageDesc {
    uint16_t width = 0u;
    uint16_t height = 0u;
    uint32_t pixelOffset = 0u;
    uint32_t pixelBytes = 0u;

    [[nodiscard]] constexpr bool HasValidDimensions() const noexcept {
        return width >= kMinAtlasDimension && width <= kMaxAtlasDimension && height >= kMinAtlasDimension &&
               height <= kMaxAtlasDimension;
    }

    [[nodiscard]] constexpr uint64_t ExpectedPixelBytes() const noexcept {
        return static_cast<uint64_t>(width) * static_cast<uint64_t>(height) * kNat2PixelBytesPerPixel;
    }

    [[nodiscard]] constexpr bool IsValid() const noexcept {
        return HasValidDimensions() && static_cast<uint64_t>(pixelBytes) == ExpectedPixelBytes();
    }
};
static_assert(sizeof(Nat2PageDesc) == 12u && alignof(Nat2PageDesc) == 4u);
static_assert(offsetof(Nat2PageDesc, width) == 0u && offsetof(Nat2PageDesc, height) == 2u &&
              offsetof(Nat2PageDesc, pixelOffset) == 4u && offsetof(Nat2PageDesc, pixelBytes) == 8u);
static_assert(std::is_trivially_copyable_v<Nat2PageDesc> && std::is_standard_layout_v<Nat2PageDesc> &&
              std::is_trivially_destructible_v<Nat2PageDesc>);

struct Nat2TileDesc {
    uint64_t spriteGuid = 0u;
    uint16_t x = 0u;
    uint16_t y = 0u;
    uint16_t w = 0u;
    uint16_t h = 0u;
    uint16_t pageIndex = 0u;

    [[nodiscard]] constexpr bool IsValidInPage(uint16_t pageWidth, uint16_t pageHeight) const noexcept {
        if (spriteGuid == 0u || w == 0u || h == 0u || x < kNat2TileSafetyBorderPx || y < kNat2TileSafetyBorderPx) {
            return false;
        }
        const uint32_t endX = static_cast<uint32_t>(x) + static_cast<uint32_t>(w) + kNat2TileSafetyBorderPx;
        const uint32_t endY = static_cast<uint32_t>(y) + static_cast<uint32_t>(h) + kNat2TileSafetyBorderPx;
        return endX <= pageWidth && endY <= pageHeight;
    }

    [[nodiscard]] constexpr bool ExtrudedOverlaps(const Nat2TileDesc& other) const noexcept {
        if (pageIndex != other.pageIndex || w == 0u || h == 0u || other.w == 0u || other.h == 0u ||
            x < kNat2TileSafetyBorderPx || y < kNat2TileSafetyBorderPx || other.x < kNat2TileSafetyBorderPx ||
            other.y < kNat2TileSafetyBorderPx) {
            return false;
        }
        const uint32_t aL = static_cast<uint32_t>(x) - kNat2TileSafetyBorderPx;
        const uint32_t aT = static_cast<uint32_t>(y) - kNat2TileSafetyBorderPx;
        const uint32_t aR = static_cast<uint32_t>(x) + static_cast<uint32_t>(w) + kNat2TileSafetyBorderPx;
        const uint32_t aB = static_cast<uint32_t>(y) + static_cast<uint32_t>(h) + kNat2TileSafetyBorderPx;
        const uint32_t bL = static_cast<uint32_t>(other.x) - kNat2TileSafetyBorderPx;
        const uint32_t bT = static_cast<uint32_t>(other.y) - kNat2TileSafetyBorderPx;
        const uint32_t bR = static_cast<uint32_t>(other.x) + static_cast<uint32_t>(other.w) + kNat2TileSafetyBorderPx;
        const uint32_t bB = static_cast<uint32_t>(other.y) + static_cast<uint32_t>(other.h) + kNat2TileSafetyBorderPx;
        return aL < bR && bL < aR && aT < bB && bT < aB;
    }
};
static_assert(sizeof(Nat2TileDesc) == 24u && alignof(Nat2TileDesc) == 8u);
static_assert(offsetof(Nat2TileDesc, spriteGuid) == 0u && offsetof(Nat2TileDesc, x) == 8u &&
              offsetof(Nat2TileDesc, y) == 10u && offsetof(Nat2TileDesc, w) == 12u &&
              offsetof(Nat2TileDesc, h) == 14u && offsetof(Nat2TileDesc, pageIndex) == 16u);
static_assert(std::is_trivially_copyable_v<Nat2TileDesc> && std::is_standard_layout_v<Nat2TileDesc> &&
              std::is_trivially_destructible_v<Nat2TileDesc>);

struct Nat2Archive {
    uint32_t flags = 0u;
    Array<Nat2PageDesc> pages;
    Array<Nat2TileDesc> tiles;
    uint64_t totalBytes = 0u;

    [[nodiscard]] bool HasKnownFlagsOnly() const noexcept { return IsValidNat2Flags(flags); }
    [[nodiscard]] bool IsPremultiplied() const noexcept { return (flags & kNat2FlagPremultiplied) != 0u; }
    [[nodiscard]] bool IsExtruded() const noexcept { return (flags & kNat2FlagExtruded) != 0u; }
    [[nodiscard]] size_t PageCount() const noexcept { return pages.Size(); }
    [[nodiscard]] size_t TileCount() const noexcept { return tiles.Size(); }
    [[nodiscard]] const Nat2TileDesc* FindTile(uint64_t spriteGuid) const noexcept;
};
static_assert(!std::is_copy_constructible_v<Nat2Archive> && !std::is_copy_assignable_v<Nat2Archive> &&
              std::is_nothrow_move_constructible_v<Nat2Archive> && std::is_nothrow_move_assignable_v<Nat2Archive>);

struct Nsm1Header {
    uint16_t version = kNsm1FormatVersion;
    uint16_t rowSize = kNsm1RowBytes;
    uint32_t variant = 0u;
    uint32_t rowCount = 0u;
    uint64_t atlasGuid = 0u;
    Sha256Digest nat2Sha256{};
    uint32_t contourBytes = 0u;

    [[nodiscard]] constexpr bool HasValidHeaderFields() const noexcept {
        return version == kNsm1FormatVersion && rowSize == kNsm1RowBytes && rowCount > 0u && rowCount <= kMaxAtlasTiles;
    }
};
static_assert(sizeof(Nsm1Header) == kNsm1HeaderBytes && alignof(Nsm1Header) == 8u);
static_assert(std::is_trivially_copyable_v<Nsm1Header> && std::is_standard_layout_v<Nsm1Header> &&
              std::is_trivially_destructible_v<Nsm1Header>);

struct Nsm1SpriteRow {
    uint64_t spriteGuid = 0u;
    uint64_t sourceTextureGuid = 0u;
    uint16_t sliceX = 0u;
    uint16_t sliceY = 0u;
    uint16_t sliceW = 0u;
    uint16_t sliceH = 0u;
    uint16_t cropX = 0u;
    uint16_t cropY = 0u;
    uint16_t cropW = 0u;
    uint16_t cropH = 0u;
    float pixelsPerUnit = 1.0f;
    float pivotX = 0.5f;
    float pivotY = 0.5f;
    uint16_t borderLeft = 0u;
    uint16_t borderTop = 0u;
    uint16_t borderRight = 0u;
    uint16_t borderBottom = 0u;
    uint32_t flags = 0u;
    uint32_t scaleNum = 1u;
    uint32_t scaleDen = 1u;
    uint32_t contourOffset = 0u;
    uint32_t contourVertexCount = 0u;
    uint32_t contourIndexCount = 0u;

    [[nodiscard]] constexpr bool IsRotated90CW() const noexcept { return (flags & kNsm1FlagRotated90CW) != 0u; }
    [[nodiscard]] constexpr bool IsFullyTransparent() const noexcept {
        return (flags & kNsm1FlagFullyTransparent) != 0u;
    }
    [[nodiscard]] constexpr bool HasValidFlags() const noexcept { return IsValidNsm1Flags(flags); }
    [[nodiscard]] constexpr bool HasValidBorders() const noexcept {
        return static_cast<uint32_t>(borderLeft) + static_cast<uint32_t>(borderRight) <= sliceW &&
               static_cast<uint32_t>(borderTop) + static_cast<uint32_t>(borderBottom) <= sliceH;
    }
    [[nodiscard]] constexpr bool HasContourMesh() const noexcept {
        return contourVertexCount > 0u || contourIndexCount > 0u;
    }
    [[nodiscard]] constexpr bool HasValidContourCounts() const noexcept {
        return (contourVertexCount == 0u && contourIndexCount == 0u) ||
               (contourVertexCount >= 3u && contourIndexCount >= 3u && (contourIndexCount % 3u) == 0u);
    }
    [[nodiscard]] constexpr bool HasValidCropInSlice() const noexcept {
        if (IsFullyTransparent()) {
            return cropX == 0u && cropY == 0u && cropW == 0u && cropH == 0u && !IsRotated90CW() &&
                   contourOffset == 0u && contourVertexCount == 0u && contourIndexCount == 0u;
        }
        return cropW > 0u && cropH > 0u &&
               static_cast<uint32_t>(cropX) + static_cast<uint32_t>(cropW) <= sliceW &&
               static_cast<uint32_t>(cropY) + static_cast<uint32_t>(cropH) <= sliceH;
    }
    [[nodiscard]] constexpr bool IsValidMetadata() const noexcept {
        if (spriteGuid == 0u || sourceTextureGuid == 0u || !HasValidFlags() || sliceW == 0u || sliceH == 0u ||
            scaleNum == 0u || scaleDen == 0u) {
            return false;
        }
        if (!IsFiniteFloat(pixelsPerUnit) || !(pixelsPerUnit > 0.0f) ||
            !IsFiniteFloat(static_cast<float>(sliceW) / pixelsPerUnit) ||
            !IsFiniteFloat(static_cast<float>(sliceH) / pixelsPerUnit) || !IsFiniteFloat(pivotX) ||
            !IsFiniteFloat(pivotY)) {
            return false;
        }
        return HasValidBorders() && HasValidCropInSlice() && HasValidContourCounts();
    }
};
static_assert(sizeof(Nsm1SpriteRow) == kNsm1RowBytes && alignof(Nsm1SpriteRow) == 8u);
static_assert(std::is_trivially_copyable_v<Nsm1SpriteRow> && std::is_standard_layout_v<Nsm1SpriteRow> &&
              std::is_trivially_destructible_v<Nsm1SpriteRow>);

struct Nsm1Map {
    Nsm1Header header{};
    Array<Nsm1SpriteRow> rows;
    Array<Vec2> contourVertices;
    Array<uint32_t> contourIndices;
    // Per-row resolved spans into contourVertices / contourIndices.
    Array<uint32_t> rowVertexStarts;
    Array<uint32_t> rowIndexStarts;

    [[nodiscard]] bool HasConsistentTables() const noexcept {
        return rowVertexStarts.Size() == rows.Size() && rowIndexStarts.Size() == rows.Size();
    }
    [[nodiscard]] const Nsm1SpriteRow* FindRow(uint64_t spriteGuid, uint32_t* outRowIndex = nullptr) const noexcept;
    [[nodiscard]] Span<const Vec2> RowContourVertices(uint32_t rowIndex) const noexcept;
    [[nodiscard]] Span<const uint32_t> RowContourIndices(uint32_t rowIndex) const noexcept;
};
static_assert(!std::is_copy_constructible_v<Nsm1Map> && !std::is_copy_assignable_v<Nsm1Map> &&
              std::is_nothrow_move_constructible_v<Nsm1Map> && std::is_nothrow_move_assignable_v<Nsm1Map>);

struct BoundSpriteEntry {
    Nsm1SpriteRow logical{};
    uint32_t contourVertexStart = 0u;
    uint32_t contourVertexCount = 0u;
    uint32_t contourIndexStart = 0u;
    uint32_t contourIndexCount = 0u;
    bool hasPhysicalTile = false;
    uint16_t pageIndex = 0u;
    uint16_t pageWidth = 0u;
    uint16_t pageHeight = 0u;
    uint16_t physX = 0u;
    uint16_t physY = 0u;
    uint16_t physW = 0u;
    uint16_t physH = 0u;

    [[nodiscard]] constexpr bool HasContour() const noexcept {
        return contourVertexCount >= 3u && contourIndexCount >= 3u && (contourIndexCount % 3u) == 0u;
    }

    [[nodiscard]] constexpr bool HasValidPhysicalBounds() const noexcept {
        if (!hasPhysicalTile) {
            return logical.IsFullyTransparent();
        }
        if (logical.IsFullyTransparent() || pageWidth < kMinAtlasDimension || pageWidth > kMaxAtlasDimension ||
            pageHeight < kMinAtlasDimension || pageHeight > kMaxAtlasDimension || physW == 0u || physH == 0u ||
            physX < kNat2TileSafetyBorderPx || physY < kNat2TileSafetyBorderPx) {
            return false;
        }
        const uint32_t endX = static_cast<uint32_t>(physX) + static_cast<uint32_t>(physW) + kNat2TileSafetyBorderPx;
        const uint32_t endY = static_cast<uint32_t>(physY) + static_cast<uint32_t>(physH) + kNat2TileSafetyBorderPx;
        return endX <= pageWidth && endY <= pageHeight;
    }
};
static_assert(std::is_trivially_copyable_v<BoundSpriteEntry> && std::is_standard_layout_v<BoundSpriteEntry> &&
              std::is_trivially_destructible_v<BoundSpriteEntry>);

struct BoundSpriteAtlas {
    uint64_t atlasGuid = 0u;
    uint32_t variant = 0u;
    Sha256Digest nat2Sha256{};
    uint32_t nat2Flags = 0u;
    uint32_t pageCount = 0u;
    Array<Nat2PageDesc> pages;
    Array<BoundSpriteEntry> entries;
    Array<Vec2> contourVertices;
    Array<uint32_t> contourIndices;

    [[nodiscard]] bool IsPremultiplied() const noexcept { return (nat2Flags & kNat2FlagPremultiplied) != 0u; }
    [[nodiscard]] bool IsExtruded() const noexcept { return (nat2Flags & kNat2FlagExtruded) != 0u; }
    [[nodiscard]] size_t EntryCount() const noexcept { return entries.Size(); }
    [[nodiscard]] const BoundSpriteEntry* FindEntry(uint64_t spriteGuid) const noexcept;
    [[nodiscard]] Span<const Vec2> ContourVertices(const BoundSpriteEntry& entry) const noexcept;
    [[nodiscard]] Span<const uint32_t> ContourIndices(const BoundSpriteEntry& entry) const noexcept;
};
static_assert(!std::is_copy_constructible_v<BoundSpriteAtlas> && !std::is_copy_assignable_v<BoundSpriteAtlas> &&
              std::is_nothrow_move_constructible_v<BoundSpriteAtlas> &&
              std::is_nothrow_move_assignable_v<BoundSpriteAtlas>);

// Strict little-endian binary decoders (sprite.md §2.1 & §2.2).
[[nodiscard]] Result<Nat2Archive> ParseNat2(Span<const uint8_t> payload, AllocatorContext allocator) noexcept;

// Accepts either raw NSM1 bytes or a 4-byte 'NBL1' envelope wrapping NSM1 bytes.
[[nodiscard]] Result<Nsm1Map> ParseNsm1(Span<const uint8_t> payload, AllocatorContext allocator) noexcept;

// Validates NAT2 SHA-256 and 1-to-1 pairing with every non-transparent NSM1 row,
// checking scaled+rotated dimensions against physical NAT2 tile bounds.
// If all rows in map are transparent, rawNat2Payload may be empty and nat2 may be nullptr.
[[nodiscard]] Result<BoundSpriteAtlas> BindNsm1WithNat2(const Nsm1Map& map, const Nat2Archive* nat2,
                                                        Span<const uint8_t> rawNat2Payload,
                                                        AllocatorContext allocator) noexcept;

// Deterministic little-endian binary serializers (for round-trip tests and fixture construction).
struct Nat2SerializePageInput {
    uint16_t width = 0u;
    uint16_t height = 0u;
    Span<const uint8_t> pixels{}; // Optional: if empty, zero-filled 4*w*h bytes are emitted.

    [[nodiscard]] constexpr bool HasValidDimensions() const noexcept {
        return width >= kMinAtlasDimension && width <= kMaxAtlasDimension && height >= kMinAtlasDimension &&
               height <= kMaxAtlasDimension;
    }

    [[nodiscard]] constexpr uint64_t ExpectedPixelBytes() const noexcept {
        return static_cast<uint64_t>(width) * static_cast<uint64_t>(height) * kNat2PixelBytesPerPixel;
    }
};
static_assert(std::is_trivially_copyable_v<Nat2SerializePageInput> &&
              std::is_standard_layout_v<Nat2SerializePageInput> &&
              std::is_trivially_destructible_v<Nat2SerializePageInput>);

[[nodiscard]] Result<Array<uint8_t>> SerializeNat2(uint32_t flags, Span<const Nat2SerializePageInput> pages,
                                                   Span<const Nat2TileDesc> tiles, AllocatorContext allocator) noexcept;

struct Nsm1SerializeRowInput {
    Nsm1SpriteRow row{};
    Span<const Vec2> contourVertices{};
    Span<const uint32_t> contourIndices{};
};
static_assert(std::is_trivially_copyable_v<Nsm1SerializeRowInput> &&
              std::is_standard_layout_v<Nsm1SerializeRowInput> &&
              std::is_trivially_destructible_v<Nsm1SerializeRowInput>);

[[nodiscard]] Result<Array<uint8_t>> SerializeNsm1(const Nsm1Header& header, Span<const Nsm1SerializeRowInput> rows,
                                                   bool wrapWithNbl1Envelope, AllocatorContext allocator) noexcept;

namespace sprite_map_format_invariants {

[[nodiscard]] constexpr bool VerifySpriteMapFormatInvariants() noexcept {
    constexpr Sha256Digest kZeroDigest{};
    if (!kZeroDigest.IsAllZero() || kZeroDigest != Sha256Digest{}) {
        return false;
    }

    uint64_t bytes = 0u;
    if (TryComputeNat2PagePixelBytes(2u, 4u, bytes) || TryComputeNat2PagePixelBytes(4097u, 4u, bytes) ||
        !TryComputeNat2PagePixelBytes(16u, 8u, bytes) || bytes != 512u) {
        return false;
    }
    if (TryComputeNat2WireBytes(0u, 1u, 512u, bytes) || TryComputeNat2WireBytes(1u, 0u, 512u, bytes) ||
        TryComputeNat2WireBytes(1u, 1u, UINT64_MAX, bytes) || !TryComputeNat2WireBytes(1u, 1u, 512u, bytes) ||
        bytes != (20u + 16u + 20u + 512u)) {
        return false;
    }
    if (TryComputeNsm1WireBytes(0u, 0u, false, bytes) ||
        TryComputeNsm1WireBytes(kMaxAtlasTiles + 1u, 0u, false, bytes) ||
        !TryComputeNsm1WireBytes(2u, 36u, true, bytes) || bytes != (4u + 64u + 160u + 36u)) {
        return false;
    }

    constexpr Nat2PageDesc kPage{16u, 16u, 56u, 16u * 16u * 4u};
    constexpr Nat2TileDesc kTileA{1u, 1u, 1u, 4u, 4u, 0u};
    constexpr Nat2TileDesc kTileB{2u, 6u, 1u, 4u, 4u, 0u}; // Extruded [5, 11) touches [0, 6) -> overlaps at x=5
    constexpr Nat2TileDesc kTileC{3u, 7u, 1u, 4u, 4u, 0u}; // Extruded [6, 12) disjoint from [0, 6)
    constexpr Nat2TileDesc kBadBorder{4u, 0u, 1u, 4u, 4u, 0u};
    if (!kPage.IsValid() || !kTileA.IsValidInPage(16u, 16u) || kBadBorder.IsValidInPage(16u, 16u) ||
        !kTileA.ExtrudedOverlaps(kTileB) || kTileA.ExtrudedOverlaps(kTileC)) {
        return false;
    }

    Nsm1SpriteRow row{};
    row.spriteGuid = 1u;
    row.sourceTextureGuid = 2u;
    row.sliceW = 32u;
    row.sliceH = 32u;
    row.cropX = 2u;
    row.cropY = 2u;
    row.cropW = 16u;
    row.cropH = 16u;
    if (!row.IsValidMetadata()) {
        return false;
    }
    row.borderLeft = 20u;
    row.borderRight = 13u;
    if (row.IsValidMetadata()) {
        return false;
    }
    return true;
}

static_assert(VerifySpriteMapFormatInvariants());

} // namespace sprite_map_format_invariants

} // namespace nova::presentation::sprites

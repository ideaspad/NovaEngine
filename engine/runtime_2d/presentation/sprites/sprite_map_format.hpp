#pragma once

#include <cstddef>
#include <cstdint>

#include "sprite_types.hpp"

namespace nova::presentation::sprites {

struct Sha256Digest {
    FixedArray<uint8_t, 32> bytes{};

    [[nodiscard]] bool IsAllZero() const noexcept {
        for (size_t i = 0; i < 32u; ++i) {
            if (bytes[i] != 0u) {
                return false;
            }
        }
        return true;
    }

    [[nodiscard]] bool operator==(const Sha256Digest& other) const noexcept {
        for (size_t i = 0; i < 32u; ++i) {
            if (bytes[i] != other.bytes[i]) {
                return false;
            }
        }
        return true;
    }

    [[nodiscard]] bool operator!=(const Sha256Digest& other) const noexcept { return !(*this == other); }
};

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
};

struct Nat2TileDesc {
    uint64_t spriteGuid = 0u;
    uint16_t x = 0u;
    uint16_t y = 0u;
    uint16_t w = 0u;
    uint16_t h = 0u;
    uint16_t pageIndex = 0u;
};

struct Nat2Archive {
    uint32_t flags = 0u;
    Array<Nat2PageDesc> pages;
    Array<Nat2TileDesc> tiles;
    uint64_t totalBytes = 0u;

    [[nodiscard]] bool IsPremultiplied() const noexcept { return (flags & kNat2FlagPremultiplied) != 0u; }
    [[nodiscard]] bool IsExtruded() const noexcept { return (flags & kNat2FlagExtruded) != 0u; }
    [[nodiscard]] const Nat2TileDesc* FindTile(uint64_t spriteGuid) const noexcept;
};

struct Nsm1Header {
    uint16_t version = kNsm1FormatVersion;
    uint16_t rowSize = kNsm1RowBytes;
    uint32_t variant = 0u;
    uint32_t rowCount = 0u;
    uint64_t atlasGuid = 0u;
    Sha256Digest nat2Sha256{};
    uint32_t contourBytes = 0u;
};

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
};

struct Nsm1Map {
    Nsm1Header header{};
    Array<Nsm1SpriteRow> rows;
    Array<Vec2> contourVertices;
    Array<uint32_t> contourIndices;
    // Per-row resolved spans into contourVertices / contourIndices.
    Array<uint32_t> rowVertexStarts;
    Array<uint32_t> rowIndexStarts;

    [[nodiscard]] const Nsm1SpriteRow* FindRow(uint64_t spriteGuid, uint32_t* outRowIndex = nullptr) const noexcept;
    [[nodiscard]] Span<const Vec2> RowContourVertices(uint32_t rowIndex) const noexcept;
    [[nodiscard]] Span<const uint32_t> RowContourIndices(uint32_t rowIndex) const noexcept;
};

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
};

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

    [[nodiscard]] const BoundSpriteEntry* FindEntry(uint64_t spriteGuid) const noexcept;
    [[nodiscard]] Span<const Vec2> ContourVertices(const BoundSpriteEntry& entry) const noexcept;
    [[nodiscard]] Span<const uint32_t> ContourIndices(const BoundSpriteEntry& entry) const noexcept;
};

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
};

[[nodiscard]] Result<Array<uint8_t>> SerializeNat2(uint32_t flags, Span<const Nat2SerializePageInput> pages,
                                                   Span<const Nat2TileDesc> tiles, AllocatorContext allocator) noexcept;

struct Nsm1SerializeRowInput {
    Nsm1SpriteRow row{};
    Span<const Vec2> contourVertices{};
    Span<const uint32_t> contourIndices{};
};

[[nodiscard]] Result<Array<uint8_t>> SerializeNsm1(const Nsm1Header& header, Span<const Nsm1SerializeRowInput> rows,
                                                   bool wrapWithNbl1Envelope, AllocatorContext allocator) noexcept;

} // namespace nova::presentation::sprites

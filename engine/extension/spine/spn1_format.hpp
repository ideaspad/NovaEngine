#pragma once

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "math/vec2.hpp"
#include "memory/capacity.hpp"
#include "sequence/error.hpp"
#include "sequence/span.hpp"
#include "spine_config.hpp"
#include "text/string_view.hpp"

// SDK-independent SPN1 v1 payload specification and structural validator
// (docs/architecture/presentation/spine.md §2.3, asset-catalog.md §2).
// Usable by P07 asset reader and P09 asset baker even when NOVA_ENABLE_SPINE=0.

namespace nova::spine {

inline constexpr uint32_t kNbl1EnvelopeBytes = 4u;
inline constexpr uint32_t kSpn1HeaderBytes = 64u;
inline constexpr uint32_t kSpn1PageEntryBytes = 24u;
inline constexpr uint32_t kSpn1CapacityTableBytes = 32u;
// Minimum valid SPN1 body: 64B header + >=1B skeleton + >=1B atlas + >=1 24B page + 32B capacity table.
inline constexpr uint32_t kSpn1MinPayloadBytes =
    kSpn1HeaderBytes + 1u + 1u + kSpn1PageEntryBytes + kSpn1CapacityTableBytes;
inline constexpr uint32_t kSpn1VertexBytes = 24u; // 20B base + 4B dark
inline constexpr uint32_t kSpn1IndexBytes = sizeof(uint16_t);
inline constexpr uint32_t kSpn1ClipContourVertexBytes = 2u * sizeof(float);
inline constexpr uint16_t kSpn1Version = 1u;
inline constexpr uint16_t kSpn1CatalogKind = 8u;

static_assert(sizeof(float) == sizeof(uint32_t), "SPN1 f32 fields require 32-bit IEEE-754 float");
static_assert(kSpn1HeaderBytes == 64u, "SPN1 v1 header wire size must be 64 bytes");
static_assert(kSpn1PageEntryBytes == 24u, "SPN1 v1 page entry wire size must be 24 bytes");
static_assert(kSpn1CapacityTableBytes == 32u, "SPN1 v1 capacity table wire size must be 32 bytes");

enum class Spn1Format : uint8_t {
    Json = 1u,
    Binary = 2u,
};

enum class Spn1ColorEncoding : uint8_t {
    Straight = 0u,
    Premultiplied = 1u,
};

enum class Spn1FilterMode : uint8_t {
    Nearest = 0u,
    Linear = 1u,
};

enum class Spn1WrapMode : uint8_t {
    Clamp = 0u,
    Repeat = 1u,
};

// Required capability bitmask (spine.md §2.3, bytes 24..27).
inline constexpr uint32_t kSpn1CapTwoColorTint = 1u << 0u;
inline constexpr uint32_t kSpn1CapSequence = 1u << 1u;
inline constexpr uint32_t kSpn1CapClipping = 1u << 2u;
inline constexpr uint32_t kSpn1CapBlendScreen = 1u << 3u;
inline constexpr uint32_t kSpn1KnownCapabilityMask =
    kSpn1CapTwoColorTint | kSpn1CapSequence | kSpn1CapClipping | kSpn1CapBlendScreen;

struct Spn1SectionRange {
    uint32_t offset = 0u;
    uint32_t size = 0u;
};

struct Spn1PageEntry {
    uint64_t textureGuid = 0u;
    uint32_t width = 0u;
    uint32_t height = 0u;
    Spn1ColorEncoding srcEncoding = Spn1ColorEncoding::Straight;
    Spn1ColorEncoding uploadEncoding = Spn1ColorEncoding::Premultiplied;
    Spn1FilterMode filter = Spn1FilterMode::Linear;
    Spn1WrapMode wrapU = Spn1WrapMode::Clamp;
    Spn1WrapMode wrapV = Spn1WrapMode::Clamp;
};

struct Spn1CapacityTable {
    uint32_t boneCount = 0u;
    uint32_t slotCount = 0u;
    uint32_t maxAttachmentVertices = 0u;
    uint32_t maxAttachmentIndices = 0u;
    uint32_t maxClipContourVertices = 0u;
    uint32_t maxPoseVertices = 0u;
    uint32_t maxPoseIndices = 0u;
    uint32_t maxEventsPerLoop = 0u;
};

struct Spn1BudgetLimits {
    uint32_t maxTotalBytes = kSpineMaxTotalPayloadBytes;
    uint32_t maxPages = kSpineMaxPages;
    uint32_t maxBones = kSpineMaxBones;
    uint32_t maxSlots = kSpineMaxSlots;
    uint32_t maxAttachmentVertices = kSpineMaxAttachmentVertices;
    uint32_t maxAttachmentIndices = kSpineMaxAttachmentIndices;
    uint32_t maxClipContourVertices = kSpineMaxClipContourVertices;
    uint32_t maxPoseVertices = kSpineMaxPoseVertices;
    uint32_t maxPoseIndices = kSpineMaxPoseIndices;
    uint32_t maxEventsPerLoop = kSpineMaxEventsPerLoop;
    uint16_t lockedExportMajor = kSpineLockedExportMajor;
    uint16_t lockedExportMinor = kSpineLockedExportMinor;
    bool enforceExportVersion = true;
};

struct Spn1Header {
    uint16_t version = 0u;
    Spn1Format format = Spn1Format::Json;
    uint32_t totalBytes = 0u;
    float scale = 1.0f;
    uint16_t exportMajor = 0u;
    uint16_t exportMinor = 0u;
    uint16_t exportPatch = 0u;
    uint32_t requiredCapabilities = 0u;
    Spn1SectionRange skeletonRange{};
    Spn1SectionRange atlasRange{};
    Spn1SectionRange pageTableRange{};
    Spn1SectionRange capacityTableRange{};
};

struct Spn1ValidationDiagnostic {
    Error error{};
    uint64_t skeletonGuid = 0u;
    uint64_t relatedTextureGuid = 0u;
    uint32_t pageIndex = 0u;
    uint32_t byteOffset = 0u;
};

struct Spn1ParsedView {
    Spn1Header header{};
    Span<const uint8_t> skeletonBytes{};
    Span<const uint8_t> atlasBytes{};
    Span<const uint8_t> rawPageTableBytes{};
    uint32_t pageCount = 0u;
    Spn1CapacityTable capacity{};
};

namespace detail {

[[nodiscard]] constexpr uint16_t ReadLeU16(const uint8_t* ptr) noexcept {
    return static_cast<uint16_t>(static_cast<uint16_t>(ptr[0]) | (static_cast<uint16_t>(ptr[1]) << 8u));
}

[[nodiscard]] constexpr uint32_t ReadLeU32(const uint8_t* ptr) noexcept {
    return static_cast<uint32_t>(ptr[0]) | (static_cast<uint32_t>(ptr[1]) << 8u) |
           (static_cast<uint32_t>(ptr[2]) << 16u) | (static_cast<uint32_t>(ptr[3]) << 24u);
}

[[nodiscard]] constexpr uint64_t ReadLeU64(const uint8_t* ptr) noexcept {
    const uint64_t lo = static_cast<uint64_t>(ReadLeU32(ptr));
    const uint64_t hi = static_cast<uint64_t>(ReadLeU32(ptr + 4u));
    return lo | (hi << 32u);
}

[[nodiscard]] inline float ReadLeF32(const uint8_t* ptr) noexcept {
    const uint32_t bits = ReadLeU32(ptr);
    float value = 0.0f;
    memcpy(&value, &bits, sizeof(float));
    return value;
}

constexpr void WriteLeU16(uint8_t* ptr, uint16_t value) noexcept {
    ptr[0] = static_cast<uint8_t>(value & 0xFFu);
    ptr[1] = static_cast<uint8_t>((value >> 8u) & 0xFFu);
}

constexpr void WriteLeU32(uint8_t* ptr, uint32_t value) noexcept {
    ptr[0] = static_cast<uint8_t>(value & 0xFFu);
    ptr[1] = static_cast<uint8_t>((value >> 8u) & 0xFFu);
    ptr[2] = static_cast<uint8_t>((value >> 16u) & 0xFFu);
    ptr[3] = static_cast<uint8_t>((value >> 24u) & 0xFFu);
}

constexpr void WriteLeU64(uint8_t* ptr, uint64_t value) noexcept {
    WriteLeU32(ptr, static_cast<uint32_t>(value & UINT64_C(0xFFFFFFFF)));
    WriteLeU32(ptr + 4u, static_cast<uint32_t>((value >> 32u) & UINT64_C(0xFFFFFFFF)));
}

inline void WriteLeF32(uint8_t* ptr, float value) noexcept {
    uint32_t bits = 0u;
    memcpy(&bits, &value, sizeof(uint32_t));
    WriteLeU32(ptr, bits);
}

template <size_t N>
[[nodiscard]] constexpr StringView LiteralView(const char (&lit)[N]) noexcept {
    static_assert(N >= 1u, "string literal must include NUL terminator");
    return StringView::FromBytes(lit, N - 1u);
}

[[nodiscard]] constexpr bool CheckU32ByteSize(uint32_t count, uint32_t elementSize, uint32_t& outBytes) noexcept {
    if (count == 0u || elementSize == 0u) {
        outBytes = 0u;
        return true;
    }
    if (count > UINT32_MAX / elementSize) {
        return false;
    }
    outBytes = count * elementSize;
    return true;
}

[[nodiscard]] constexpr bool CheckU32Add(uint32_t a, uint32_t b, uint32_t& out) noexcept {
    if (b > UINT32_MAX - a) {
        return false;
    }
    out = a + b;
    return true;
}

[[nodiscard]] inline Spn1ValidationDiagnostic MakeSpn1Error(ErrorCode code, StringView msg, uint32_t offset,
                                                            uint64_t skeletonGuid = 0u,
                                                            uint64_t textureGuid = 0u,
                                                            uint32_t pageIndex = 0u) noexcept {
    Spn1ValidationDiagnostic diag{};
    diag.error = Error{code, LiteralView("Spine.SPN1"), msg, offset};
    diag.skeletonGuid = skeletonGuid;
    diag.relatedTextureGuid = textureGuid;
    diag.pageIndex = pageIndex;
    diag.byteOffset = offset;
    return diag;
}

} // namespace detail

// Strips the single 4-byte NBL1 outer blob envelope (asset-catalog.md §2, spine.md §2.3).
[[nodiscard]] inline Result<Span<const uint8_t>> StripNbl1Envelope(Span<const uint8_t> rawBlob) noexcept {
    if (rawBlob.Size() < kNbl1EnvelopeBytes || rawBlob.Data() == nullptr) {
        return Result<Span<const uint8_t>>::Failure(
            Error{ErrorCode::InvalidEncoding, detail::LiteralView("Spine.NBL1"),
                  detail::LiteralView("NBL1 envelope truncated"), 0u});
    }
    const uint8_t* bytes = rawBlob.Data();
    if (bytes[0] != 'N' || bytes[1] != 'B' || bytes[2] != 'L' || bytes[3] != '1') {
        return Result<Span<const uint8_t>>::Failure(
            Error{ErrorCode::InvalidEncoding, detail::LiteralView("Spine.NBL1"),
                  detail::LiteralView("NBL1 magic mismatch"), 0u});
    }
    Span<const uint8_t> body{};
    if (!rawBlob.TrySubspan(kNbl1EnvelopeBytes, rawBlob.Size() - kNbl1EnvelopeBytes, body)) {
        return Result<Span<const uint8_t>>::Failure(
            Error{ErrorCode::InvalidEncoding, detail::LiteralView("Spine.NBL1"),
                  detail::LiteralView("NBL1 body subspan failed"), kNbl1EnvelopeBytes});
    }
    return Result<Span<const uint8_t>>::Success(body);
}

// Validates that a Spn1BudgetLimits configuration is self-consistent and overflow-safe
// with deterministic platform-independent u32 ceilings (identical on 32-bit WASM and 64-bit hosts).
[[nodiscard]] inline Result<void> ValidateSpn1BudgetLimits(const Spn1BudgetLimits& limits) noexcept {
    if (limits.maxTotalBytes < kSpn1MinPayloadBytes) {
        return Result<void>::Failure(
            Error{ErrorCode::InvalidArgument, detail::LiteralView("Spine.SPN1"),
                  detail::LiteralView("SPN1 budget maxTotalBytes below minimum payload size"), 0u});
    }
    if (limits.maxPages == 0u) {
        return Result<void>::Failure(
            Error{ErrorCode::InvalidArgument, detail::LiteralView("Spine.SPN1"),
                  detail::LiteralView("SPN1 budget maxPages must be positive"), 0u});
    }
    if (limits.maxBones == 0u) {
        return Result<void>::Failure(
            Error{ErrorCode::InvalidArgument, detail::LiteralView("Spine.SPN1"),
                  detail::LiteralView("SPN1 budget maxBones must be positive"), 0u});
    }
    uint32_t checkedA = 0u;
    uint32_t checkedB = 0u;
    uint32_t checkedSum = 0u;
    if (!detail::CheckU32ByteSize(limits.maxPages, kSpn1PageEntryBytes, checkedA)) {
        return Result<void>::Failure(
            Error{ErrorCode::SizeOverflow, detail::LiteralView("Spine.SPN1"),
                  detail::LiteralView("SPN1 budget maxPages byte-size overflow"), 0u});
    }
    if (!detail::CheckU32ByteSize(limits.maxAttachmentVertices, kSpn1VertexBytes, checkedA) ||
        !detail::CheckU32ByteSize(limits.maxAttachmentIndices, kSpn1IndexBytes, checkedB) ||
        !detail::CheckU32Add(checkedA, checkedB, checkedSum) ||
        !detail::CheckU32ByteSize(limits.maxClipContourVertices, kSpn1ClipContourVertexBytes, checkedA) ||
        !detail::CheckU32ByteSize(limits.maxPoseVertices, kSpn1VertexBytes, checkedA) ||
        !detail::CheckU32ByteSize(limits.maxPoseIndices, kSpn1IndexBytes, checkedB) ||
        !detail::CheckU32Add(checkedA, checkedB, checkedSum)) {
        return Result<void>::Failure(
            Error{ErrorCode::SizeOverflow, detail::LiteralView("Spine.SPN1"),
                  detail::LiteralView("SPN1 budget geometry byte-size overflow"), 0u});
    }
    if (limits.maxPoseVertices == 0u || limits.maxPoseVertices > kSpineMaxPoseVertices) {
        return Result<void>::Failure(
            Error{ErrorCode::InvalidArgument, detail::LiteralView("Spine.SPN1"),
                  detail::LiteralView("SPN1 budget maxPoseVertices must be in [1..65535]"), 0u});
    }
    if (limits.maxAttachmentVertices > limits.maxPoseVertices ||
        limits.maxAttachmentIndices > limits.maxPoseIndices) {
        return Result<void>::Failure(
            Error{ErrorCode::InvalidArgument, detail::LiteralView("Spine.SPN1"),
                  detail::LiteralView("SPN1 budget attachment limits exceed pose limits"), 0u});
    }
    return Result<void>::Success();
}

// Validates a single 24-byte SPN1 page table entry (non-zero GUID, positive size, valid enums, zero reserved bytes).
[[nodiscard]] inline Result<void> ValidateSpn1PageEntryBytes(Span<const uint8_t> entryBytes, uint32_t entryOffset,
                                                             uint32_t pageIndex, Spn1PageEntry& outEntry,
                                                             uint64_t skeletonGuid = 0u,
                                                             Spn1ValidationDiagnostic* outDiag = nullptr) noexcept {
    auto fail = [&](ErrorCode code, const char* msg, uint32_t offset, uint64_t texGuid) -> Result<void> {
        const Spn1ValidationDiagnostic d =
            detail::MakeSpn1Error(code, StringView(msg), offset, skeletonGuid, texGuid, pageIndex);
        if (outDiag != nullptr) {
            *outDiag = d;
        }
        return Result<void>::Failure(d.error);
    };

    if (entryBytes.Data() == nullptr || entryBytes.Size() < kSpn1PageEntryBytes) {
        return fail(ErrorCode::InvalidEncoding, "SPN1 page entry truncated", entryOffset, 0u);
    }
    const uint8_t* ep = entryBytes.Data();
    const uint64_t texGuid = detail::ReadLeU64(ep + 0u);
    const uint32_t w = detail::ReadLeU32(ep + 8u);
    const uint32_t h = detail::ReadLeU32(ep + 12u);
    if (texGuid == 0u) {
        return fail(ErrorCode::InvalidArgument, "SPN1 page texture GUID must be non-zero", entryOffset, 0u);
    }
    if (w == 0u || h == 0u) {
        return fail(ErrorCode::InvalidArgument, "SPN1 page texture dimensions must be positive", entryOffset + 8u,
                    texGuid);
    }
    if (ep[16] > 1u || ep[17] > 1u) {
        return fail(ErrorCode::InvalidEncoding, "SPN1 page color encoding out of range [0..1]", entryOffset + 16u,
                    texGuid);
    }
    if (ep[18] > 1u) {
        return fail(ErrorCode::InvalidEncoding, "SPN1 page filter out of range [0..1]", entryOffset + 18u, texGuid);
    }
    if (ep[19] > 1u || ep[20] > 1u) {
        return fail(ErrorCode::InvalidEncoding, "SPN1 page wrap mode out of range [0..1]", entryOffset + 19u, texGuid);
    }
    if (ep[21] != 0u || ep[22] != 0u || ep[23] != 0u) {
        return fail(ErrorCode::InvalidEncoding, "SPN1 page reserved bytes must be zero", entryOffset + 21u, texGuid);
    }

    outEntry.textureGuid = texGuid;
    outEntry.width = w;
    outEntry.height = h;
    outEntry.srcEncoding = static_cast<Spn1ColorEncoding>(ep[16]);
    outEntry.uploadEncoding = static_cast<Spn1ColorEncoding>(ep[17]);
    outEntry.filter = static_cast<Spn1FilterMode>(ep[18]);
    outEntry.wrapU = static_cast<Spn1WrapMode>(ep[19]);
    outEntry.wrapV = static_cast<Spn1WrapMode>(ep[20]);
    return Result<void>::Success();
}

// Validates a decoded SPN1 capacity table against limits and overflow-checked buffer byte bounds.
[[nodiscard]] inline Result<void> ValidateSpn1CapacityTable(const Spn1CapacityTable& cap,
                                                            const Spn1BudgetLimits& limits = Spn1BudgetLimits{},
                                                            uint32_t tableOffset = 0u, uint64_t skeletonGuid = 0u,
                                                            Spn1ValidationDiagnostic* outDiag = nullptr) noexcept {
    auto fail = [&](ErrorCode code, const char* msg, uint32_t offset) -> Result<void> {
        const Spn1ValidationDiagnostic d =
            detail::MakeSpn1Error(code, StringView(msg), offset, skeletonGuid, 0u, 0u);
        if (outDiag != nullptr) {
            *outDiag = d;
        }
        return Result<void>::Failure(d.error);
    };

    if (cap.boneCount == 0u || cap.boneCount > limits.maxBones) {
        return fail(ErrorCode::OutOfCapacity, "SPN1 boneCount zero or exceeds budget", tableOffset + 0u);
    }
    if (cap.slotCount > limits.maxSlots) {
        return fail(ErrorCode::OutOfCapacity, "SPN1 slotCount exceeds budget", tableOffset + 4u);
    }
    if (cap.maxAttachmentVertices > limits.maxAttachmentVertices) {
        return fail(ErrorCode::OutOfCapacity, "SPN1 maxAttachmentVertices exceeds budget", tableOffset + 8u);
    }
    if (cap.maxAttachmentIndices > limits.maxAttachmentIndices) {
        return fail(ErrorCode::OutOfCapacity, "SPN1 maxAttachmentIndices exceeds budget", tableOffset + 12u);
    }
    if (cap.maxClipContourVertices > limits.maxClipContourVertices) {
        return fail(ErrorCode::OutOfCapacity, "SPN1 maxClipContourVertices exceeds budget", tableOffset + 16u);
    }
    if (cap.maxPoseVertices > limits.maxPoseVertices) {
        return fail(ErrorCode::OutOfCapacity, "SPN1 maxPoseVertices exceeds budget", tableOffset + 20u);
    }
    if (cap.maxPoseIndices > limits.maxPoseIndices) {
        return fail(ErrorCode::OutOfCapacity, "SPN1 maxPoseIndices exceeds budget", tableOffset + 24u);
    }
    if (cap.maxEventsPerLoop > limits.maxEventsPerLoop) {
        return fail(ErrorCode::OutOfCapacity, "SPN1 maxEventsPerLoop exceeds budget", tableOffset + 28u);
    }

    // Platform-independent u32 byte-size upper bounds (20B base + 4B dark + 2B index),
    // guaranteeing identical validation results on 32-bit WASM and 64-bit hosts.
    uint32_t attVertBytes = 0u;
    uint32_t attIdxBytes = 0u;
    uint32_t attTotalBytes = 0u;
    uint32_t clipBytes = 0u;
    if (!detail::CheckU32ByteSize(cap.maxAttachmentVertices, kSpn1VertexBytes, attVertBytes) ||
        !detail::CheckU32ByteSize(cap.maxAttachmentIndices, kSpn1IndexBytes, attIdxBytes) ||
        !detail::CheckU32Add(attVertBytes, attIdxBytes, attTotalBytes) ||
        !detail::CheckU32ByteSize(cap.maxClipContourVertices, kSpn1ClipContourVertexBytes, clipBytes)) {
        return fail(ErrorCode::SizeOverflow, "SPN1 attachment/clip byte size overflow", tableOffset + 8u);
    }
    uint32_t poseVertBytes = 0u;
    uint32_t poseIdxBytes = 0u;
    uint32_t poseTotalBytes = 0u;
    if (!detail::CheckU32ByteSize(cap.maxPoseVertices, kSpn1VertexBytes, poseVertBytes) ||
        !detail::CheckU32ByteSize(cap.maxPoseIndices, kSpn1IndexBytes, poseIdxBytes) ||
        !detail::CheckU32Add(poseVertBytes, poseIdxBytes, poseTotalBytes)) {
        return fail(ErrorCode::SizeOverflow, "SPN1 pose vertex/index byte size overflow", tableOffset + 20u);
    }
    if (cap.maxPoseVertices > kSpineMaxPoseVertices) {
        return fail(ErrorCode::OutOfCapacity, "SPN1 maxPoseVertices exceeds 16-bit index limit (65535)",
                    tableOffset + 20u);
    }
    if (cap.maxAttachmentVertices > cap.maxPoseVertices) {
        return fail(ErrorCode::InvalidArgument, "SPN1 maxAttachmentVertices exceeds maxPoseVertices",
                    tableOffset + 8u);
    }
    if (cap.maxAttachmentIndices > cap.maxPoseIndices) {
        return fail(ErrorCode::InvalidArgument, "SPN1 maxAttachmentIndices exceeds maxPoseIndices",
                    tableOffset + 12u);
    }
    return Result<void>::Success();
}

// Preflights an asset's declared maxEventsPerLoop against a runtime per-step event buffer capacity (CORE-37).
[[nodiscard]] constexpr SpineEventCapacityCheck EvaluateSpn1EventCapacity(
    const Spn1CapacityTable& cap, uint32_t stepEventBufferCapacity = kSpineDefaultMaxEventsPerStep) noexcept {
    return EvaluateSpineEventCapacity(cap.maxEventsPerLoop, stepEventBufferCapacity);
}

namespace detail {

[[nodiscard]] inline Result<Spn1Header> ValidateSpn1HeaderImpl(Span<const uint8_t> bytes,
                                                               const Spn1BudgetLimits& limits,
                                                               uint16_t expectedCatalogBodyVersion,
                                                               bool requireExactBodySize, uint64_t skeletonGuid,
                                                               Spn1ValidationDiagnostic* outDiag) noexcept {
    if (outDiag != nullptr) {
        *outDiag = Spn1ValidationDiagnostic{};
    }
    auto fail = [&](ErrorCode code, const char* msg, uint32_t offset) -> Result<Spn1Header> {
        const Spn1ValidationDiagnostic d =
            detail::MakeSpn1Error(code, StringView(msg), offset, skeletonGuid, 0u, 0u);
        if (outDiag != nullptr) {
            *outDiag = d;
        }
        return Result<Spn1Header>::Failure(d.error);
    };

    if (bytes.Data() == nullptr || bytes.Size() < kSpn1HeaderBytes) {
        return fail(ErrorCode::InvalidEncoding, "SPN1 payload shorter than 64-byte header", 0u);
    }
    if (requireExactBodySize && bytes.Size() > limits.maxTotalBytes) {
        return fail(ErrorCode::OutOfCapacity, "SPN1 payload exceeds budget maxTotalBytes", 0u);
    }

    const uint8_t* p = bytes.Data();
    if (p[0] != 'S' || p[1] != 'P' || p[2] != 'N' || p[3] != '1') {
        return fail(ErrorCode::InvalidEncoding, "SPN1 magic mismatch", 0u);
    }

    const uint16_t version = detail::ReadLeU16(p + 4u);
    if (version != kSpn1Version || version != expectedCatalogBodyVersion) {
        return fail(ErrorCode::VersionMismatch, "SPN1 version mismatch with contract or catalog bodyVersion", 4u);
    }

    const uint8_t formatRaw = p[6];
    if (formatRaw != static_cast<uint8_t>(Spn1Format::Json) &&
        formatRaw != static_cast<uint8_t>(Spn1Format::Binary)) {
        return fail(ErrorCode::InvalidEncoding, "SPN1 format must be 1 (JSON) or 2 (Binary)", 6u);
    }
    if (p[7] != 0u) {
        return fail(ErrorCode::InvalidEncoding, "SPN1 header reserved0 byte must be zero", 7u);
    }

    const uint32_t totalBytes = detail::ReadLeU32(p + 8u);
    if (requireExactBodySize) {
        if (static_cast<size_t>(totalBytes) != bytes.Size()) {
            return fail(ErrorCode::InvalidEncoding, "SPN1 totalBytes does not match payload size", 8u);
        }
    } else {
        if (totalBytes < kSpn1HeaderBytes) {
            return fail(ErrorCode::InvalidEncoding, "SPN1 totalBytes smaller than 64-byte header", 8u);
        }
        if (totalBytes > limits.maxTotalBytes) {
            return fail(ErrorCode::OutOfCapacity, "SPN1 totalBytes exceeds budget maxTotalBytes", 8u);
        }
    }

    const float scale = detail::ReadLeF32(p + 12u);
    if (!IsFiniteFloat(scale) || !(scale > 0.0f)) {
        return fail(ErrorCode::InvalidArgument, "SPN1 scale must be finite and positive", 12u);
    }

    const uint16_t exportMajor = detail::ReadLeU16(p + 16u);
    const uint16_t exportMinor = detail::ReadLeU16(p + 18u);
    const uint16_t exportPatch = detail::ReadLeU16(p + 20u);
    const uint16_t reserved1 = detail::ReadLeU16(p + 22u);
    if (reserved1 != 0u) {
        return fail(ErrorCode::InvalidEncoding, "SPN1 header reserved1 must be zero", 22u);
    }
    if (limits.enforceExportVersion &&
        !IsSpineExportVersionCompatible(exportMajor, exportMinor, limits.lockedExportMajor, limits.lockedExportMinor)) {
        return fail(ErrorCode::VersionMismatch, "SPN1 export major.minor does not match locked Spine runtime", 16u);
    }

    const uint32_t requiredCaps = detail::ReadLeU32(p + 24u);
    if ((requiredCaps & ~kSpn1KnownCapabilityMask) != 0u) {
        return fail(ErrorCode::IncompatibleContent, "SPN1 contains unknown required capability bits", 24u);
    }
    const uint32_t reserved2 = detail::ReadLeU32(p + 28u);
    if (reserved2 != 0u) {
        return fail(ErrorCode::InvalidEncoding, "SPN1 header reserved2 must be zero", 28u);
    }

    const Spn1SectionRange skel{detail::ReadLeU32(p + 32u), detail::ReadLeU32(p + 36u)};
    const Spn1SectionRange atlas{detail::ReadLeU32(p + 40u), detail::ReadLeU32(p + 44u)};
    const Spn1SectionRange pages{detail::ReadLeU32(p + 48u), detail::ReadLeU32(p + 52u)};
    const Spn1SectionRange caps{detail::ReadLeU32(p + 56u), detail::ReadLeU32(p + 60u)};

    // Sections must be tightly packed in exact order immediately after the 64-byte header,
    // with zero gaps, zero overlap, zero trailing bytes, and overflow-checked bounds.
    uint64_t cursor = kSpn1HeaderBytes;
    if (skel.offset != cursor || skel.size == 0u) {
        return fail(ErrorCode::InvalidEncoding, "SPN1 skeleton section offset or empty size invalid", 32u);
    }
    cursor += static_cast<uint64_t>(skel.size);
    if (cursor > totalBytes) {
        return fail(ErrorCode::Overflow, "SPN1 skeleton section overflows totalBytes", 36u);
    }

    if (static_cast<uint64_t>(atlas.offset) != cursor || atlas.size == 0u) {
        return fail(ErrorCode::InvalidEncoding, "SPN1 atlas section offset or empty size invalid", 40u);
    }
    cursor += static_cast<uint64_t>(atlas.size);
    if (cursor > totalBytes) {
        return fail(ErrorCode::Overflow, "SPN1 atlas section overflows totalBytes", 44u);
    }

    if (static_cast<uint64_t>(pages.offset) != cursor || pages.size == 0u ||
        (pages.size % kSpn1PageEntryBytes) != 0u) {
        return fail(ErrorCode::InvalidEncoding, "SPN1 page table offset or 24-byte alignment invalid", 48u);
    }
    cursor += static_cast<uint64_t>(pages.size);
    if (cursor > totalBytes) {
        return fail(ErrorCode::Overflow, "SPN1 page table section overflows totalBytes", 52u);
    }

    if (static_cast<uint64_t>(caps.offset) != cursor || caps.size != kSpn1CapacityTableBytes) {
        return fail(ErrorCode::InvalidEncoding, "SPN1 capacity table offset or 32-byte size invalid", 56u);
    }
    cursor += static_cast<uint64_t>(caps.size);
    if (cursor != totalBytes) {
        return fail(ErrorCode::InvalidEncoding, "SPN1 payload has trailing or truncated bytes", 60u);
    }

    const uint32_t pageCount = pages.size / kSpn1PageEntryBytes;
    if (pageCount == 0u || pageCount > limits.maxPages) {
        return fail(ErrorCode::OutOfCapacity, "SPN1 page count zero or exceeds maxPages", 52u);
    }

    Spn1Header header{};
    header.version = version;
    header.format = static_cast<Spn1Format>(formatRaw);
    header.totalBytes = totalBytes;
    header.scale = scale;
    header.exportMajor = exportMajor;
    header.exportMinor = exportMinor;
    header.exportPatch = exportPatch;
    header.requiredCapabilities = requiredCaps;
    header.skeletonRange = skel;
    header.atlasRange = atlas;
    header.pageTableRange = pages;
    header.capacityTableRange = caps;
    return Result<Spn1Header>::Success(header);
}

} // namespace detail

// Validates only the 64-byte SPN1 v1 header (magic, version, reserved fields, section layout/alignment/overflow,
// and totalBytes budget) before reading or buffering the full payload body.
[[nodiscard]] inline Result<Spn1Header> ValidateSpn1Header(Span<const uint8_t> headerBytes,
                                                           const Spn1BudgetLimits& limits = Spn1BudgetLimits{},
                                                           uint16_t expectedCatalogBodyVersion = kSpn1Version,
                                                           uint64_t skeletonGuid = 0u,
                                                           Spn1ValidationDiagnostic* outDiag = nullptr) noexcept {
    return detail::ValidateSpn1HeaderImpl(headerBytes, limits, expectedCatalogBodyVersion, false, skeletonGuid,
                                          outDiag);
}

// Reads page entry at index from an already-validated Spn1ParsedView.
[[nodiscard]] inline bool ReadSpn1PageEntry(const Spn1ParsedView& view, uint32_t pageIndex,
                                            Spn1PageEntry& outEntry) noexcept {
    if (pageIndex >= view.pageCount || view.rawPageTableBytes.Data() == nullptr) {
        return false;
    }
    size_t offset = 0u;
    if (!CheckByteSize(pageIndex, kSpn1PageEntryBytes, offset)) {
        return false;
    }
    Span<const uint8_t> entryBytes{};
    if (!view.rawPageTableBytes.TrySubspan(offset, kSpn1PageEntryBytes, entryBytes)) {
        return false;
    }
    Spn1PageEntry decoded{};
    if (ValidateSpn1PageEntryBytes(entryBytes, 0u, pageIndex, decoded).IsErr()) {
        return false;
    }
    outEntry = decoded;
    return true;
}

// Validates a raw SPN1 v1 payload (after NBL1 prefix has been stripped).
// Guarantees zero heap allocation, overflow-checked range validation, and exact field diagnostics.
[[nodiscard]] inline Result<Spn1ParsedView> ValidateSpn1Payload(Span<const uint8_t> body,
                                                                const Spn1BudgetLimits& limits = Spn1BudgetLimits{},
                                                                uint16_t expectedCatalogBodyVersion = kSpn1Version,
                                                                uint64_t skeletonGuid = 0u,
                                                                Spn1ValidationDiagnostic* outDiag = nullptr) noexcept {
    const Result<Spn1Header> hdrRes =
        detail::ValidateSpn1HeaderImpl(body, limits, expectedCatalogBodyVersion, true, skeletonGuid, outDiag);
    if (hdrRes.IsErr()) {
        return Result<Spn1ParsedView>::Failure(hdrRes.GetError());
    }
    const Spn1Header& header = hdrRes.Value();
    const uint8_t* p = body.Data();
    const uint32_t pageCount = header.pageTableRange.size / kSpn1PageEntryBytes;

    // Validate each 24-byte page entry.
    for (uint32_t i = 0u; i < pageCount; ++i) {
        const uint32_t entryOffset = header.pageTableRange.offset + i * kSpn1PageEntryBytes;
        Span<const uint8_t> entryBytes{};
        if (!body.TrySubspan(entryOffset, kSpn1PageEntryBytes, entryBytes)) {
            const Spn1ValidationDiagnostic d = detail::MakeSpn1Error(
                ErrorCode::Overflow, detail::LiteralView("SPN1 page entry out of bounds"), entryOffset, skeletonGuid,
                0u, i);
            if (outDiag != nullptr) {
                *outDiag = d;
            }
            return Result<Spn1ParsedView>::Failure(d.error);
        }
        Spn1PageEntry decoded{};
        const Result<void> entryRes =
            ValidateSpn1PageEntryBytes(entryBytes, entryOffset, i, decoded, skeletonGuid, outDiag);
        if (entryRes.IsErr()) {
            return Result<Spn1ParsedView>::Failure(entryRes.GetError());
        }
    }

    // Validate fixed 8 x u32 capacity table.
    const uint8_t* cp = p + header.capacityTableRange.offset;
    Spn1CapacityTable cap{};
    cap.boneCount = detail::ReadLeU32(cp + 0u);
    cap.slotCount = detail::ReadLeU32(cp + 4u);
    cap.maxAttachmentVertices = detail::ReadLeU32(cp + 8u);
    cap.maxAttachmentIndices = detail::ReadLeU32(cp + 12u);
    cap.maxClipContourVertices = detail::ReadLeU32(cp + 16u);
    cap.maxPoseVertices = detail::ReadLeU32(cp + 20u);
    cap.maxPoseIndices = detail::ReadLeU32(cp + 24u);
    cap.maxEventsPerLoop = detail::ReadLeU32(cp + 28u);

    const Result<void> capRes =
        ValidateSpn1CapacityTable(cap, limits, header.capacityTableRange.offset, skeletonGuid, outDiag);
    if (capRes.IsErr()) {
        return Result<Spn1ParsedView>::Failure(capRes.GetError());
    }

    Spn1ParsedView view{};
    view.header = header;
    if (!body.TrySubspan(header.skeletonRange.offset, header.skeletonRange.size, view.skeletonBytes) ||
        !body.TrySubspan(header.atlasRange.offset, header.atlasRange.size, view.atlasBytes) ||
        !body.TrySubspan(header.pageTableRange.offset, header.pageTableRange.size, view.rawPageTableBytes)) {
        const Spn1ValidationDiagnostic d = detail::MakeSpn1Error(
            ErrorCode::Overflow, detail::LiteralView("SPN1 section subspan failed"), 32u, skeletonGuid);
        if (outDiag != nullptr) {
            *outDiag = d;
        }
        return Result<Spn1ParsedView>::Failure(d.error);
    }
    view.pageCount = pageCount;
    view.capacity = cap;
    return Result<Spn1ParsedView>::Success(view);
}

// Validates NBL1 outer envelope + SPN1 inner payload in one step.
[[nodiscard]] inline Result<Spn1ParsedView> ValidateSpn1BlobEnvelope(
    Span<const uint8_t> rawNbl1Blob, const Spn1BudgetLimits& limits = Spn1BudgetLimits{},
    uint16_t expectedCatalogBodyVersion = kSpn1Version, uint64_t skeletonGuid = 0u,
    Spn1ValidationDiagnostic* outDiag = nullptr) noexcept {
    if (outDiag != nullptr) {
        *outDiag = Spn1ValidationDiagnostic{};
    }
    const Result<Span<const uint8_t>> stripped = StripNbl1Envelope(rawNbl1Blob);
    if (stripped.IsErr()) {
        if (outDiag != nullptr) {
            outDiag->error = stripped.GetError();
            outDiag->skeletonGuid = skeletonGuid;
            outDiag->byteOffset = stripped.GetError().position;
        }
        return Result<Spn1ParsedView>::Failure(stripped.GetError());
    }
    return ValidateSpn1Payload(stripped.Value(), limits, expectedCatalogBodyVersion, skeletonGuid, outDiag);
}

// Cross-checks SPN1 page texture GUIDs against catalog dependency edges (spine.md §2.3 & asset-catalog.md §3).
// Each catalog dependency edge must be a valid texture kind (1=NRG1 or 2=NAT2), unique by GUID within
// this skeleton's dependency set, and the deduplicated page GUID set must exactly match declared edges.
struct Spn1DeclaredDependency {
    uint64_t guid = 0u;
    uint16_t catalogKind = 0u; // Must be 1 (NRG1) or 2 (NAT2)
};

[[nodiscard]] inline Result<void> ValidateSpn1TextureDependencies(
    const Spn1ParsedView& view, Span<const Spn1DeclaredDependency> declaredDeps, uint64_t skeletonGuid = 0u,
    Spn1ValidationDiagnostic* outDiag = nullptr) noexcept {
    if (outDiag != nullptr) {
        *outDiag = Spn1ValidationDiagnostic{};
    }
    auto fail = [&](ErrorCode code, const char* msg, uint32_t offset, uint64_t texGuid,
                    uint32_t pageIdx) -> Result<void> {
        const Spn1ValidationDiagnostic d =
            detail::MakeSpn1Error(code, StringView(msg), offset, skeletonGuid, texGuid, pageIdx);
        if (outDiag != nullptr) {
            *outDiag = d;
        }
        return Result<void>::Failure(d.error);
    };

    if (view.pageCount == 0u) {
        return fail(ErrorCode::InvalidArgument, "SPN1 parsed view has zero pages", 0u, 0u, 0u);
    }
    if (declaredDeps.Size() > 0u && declaredDeps.Data() == nullptr) {
        return fail(ErrorCode::InvalidArgument, "declared SPN1 dependency span has null data", 0u, 0u, 0u);
    }

    // 1. Every declared dependency must be a valid texture kind and unique by GUID.
    for (size_t i = 0u; i < declaredDeps.Size(); ++i) {
        const Spn1DeclaredDependency& dep = declaredDeps[i];
        const uint32_t depIdx = i > UINT32_MAX ? UINT32_MAX : static_cast<uint32_t>(i);
        if (dep.guid == 0u) {
            return fail(ErrorCode::InvalidArgument, "declared SPN1 dependency GUID is zero", 0u, 0u, depIdx);
        }
        if (dep.catalogKind != 1u && dep.catalogKind != 2u) {
            return fail(ErrorCode::IncompatibleContent, "SPN1 page dependency is not a texture kind (1/2)", 0u,
                        dep.guid, depIdx);
        }
        for (size_t j = i + 1u; j < declaredDeps.Size(); ++j) {
            if (declaredDeps[j].guid == dep.guid) {
                const uint32_t dupIdx = j > UINT32_MAX ? UINT32_MAX : static_cast<uint32_t>(j);
                return fail(ErrorCode::DuplicateKey, "duplicate texture GUID in skeleton dependency edges", 0u,
                            dep.guid, dupIdx);
            }
        }
    }

    // 2. Every page in SPN1 must exist in declaredDeps.
    for (uint32_t pIdx = 0u; pIdx < view.pageCount; ++pIdx) {
        Spn1PageEntry entry{};
        const uint64_t rawByteOff =
            static_cast<uint64_t>(view.header.pageTableRange.offset) + static_cast<uint64_t>(pIdx) * kSpn1PageEntryBytes;
        const uint32_t byteOff = rawByteOff > UINT32_MAX ? UINT32_MAX : static_cast<uint32_t>(rawByteOff);
        if (!ReadSpn1PageEntry(view, pIdx, entry)) {
            return fail(ErrorCode::InvalidEncoding, "SPN1 parsed view contains invalid or truncated page entry",
                        byteOff, 0u, pIdx);
        }
        bool found = false;
        for (size_t i = 0u; i < declaredDeps.Size(); ++i) {
            if (declaredDeps[i].guid == entry.textureGuid) {
                found = true;
                break;
            }
        }
        if (!found) {
            return fail(ErrorCode::MissingDependency, "SPN1 page texture GUID missing from catalog dependency edges",
                        byteOff, entry.textureGuid, pIdx);
        }
    }

    // 3. No extraneous unreferenced declared texture edge (deduplicated page set must match declared set).
    for (size_t i = 0u; i < declaredDeps.Size(); ++i) {
        bool referenced = false;
        for (uint32_t pIdx = 0u; pIdx < view.pageCount; ++pIdx) {
            Spn1PageEntry entry{};
            if (!ReadSpn1PageEntry(view, pIdx, entry)) {
                return fail(ErrorCode::InvalidEncoding, "SPN1 parsed view contains invalid or truncated page entry", 0u,
                            0u, pIdx);
            }
            if (entry.textureGuid == declaredDeps[i].guid) {
                referenced = true;
                break;
            }
        }
        if (!referenced) {
            const uint32_t depIdx = i > UINT32_MAX ? UINT32_MAX : static_cast<uint32_t>(i);
            return fail(ErrorCode::IncompatibleContent, "catalog declares extra unused texture edge for SPN1", 0u,
                        declaredDeps[i].guid, depIdx);
        }
    }

    return Result<void>::Success();
}

// Deterministic serializer helper for offline tools and test vectors (writes directly to caller buffer).
struct Spn1BuildSpec {
    Spn1Format format = Spn1Format::Json;
    float scale = 1.0f;
    uint16_t exportMajor = 4u;
    uint16_t exportMinor = 2u;
    uint16_t exportPatch = 43u;
    uint32_t requiredCapabilities = 0u;
    Span<const uint8_t> skeletonBytes{};
    Span<const uint8_t> atlasBytes{};
    Span<const Spn1PageEntry> pages{};
    Spn1CapacityTable capacity{};
    bool prependNbl1Envelope = false;
};

[[nodiscard]] inline Result<size_t> ComputeSpn1EncodedSize(const Spn1BuildSpec& spec) noexcept {
    if ((spec.skeletonBytes.Size() > 0u && spec.skeletonBytes.Data() == nullptr) ||
        (spec.atlasBytes.Size() > 0u && spec.atlasBytes.Data() == nullptr) ||
        (spec.pages.Size() > 0u && spec.pages.Data() == nullptr)) {
        return Result<size_t>::Failure(
            Error{ErrorCode::InvalidArgument, detail::LiteralView("Spine.SPN1"),
                  detail::LiteralView("SPN1 build spec span has null data with non-zero size"), 0u});
    }
    size_t pageBytes = 0u;
    if (!CheckByteSize(spec.pages.Size(), kSpn1PageEntryBytes, pageBytes)) {
        return Result<size_t>::Failure(
            Error{ErrorCode::SizeOverflow, detail::LiteralView("Spine.SPN1"),
                  detail::LiteralView("page table size overflow"), 0u});
    }
    size_t bodySize = kSpn1HeaderBytes;
    if (!CheckAddSize(bodySize, spec.skeletonBytes.Size(), bodySize) ||
        !CheckAddSize(bodySize, spec.atlasBytes.Size(), bodySize) ||
        !CheckAddSize(bodySize, pageBytes, bodySize) ||
        !CheckAddSize(bodySize, kSpn1CapacityTableBytes, bodySize)) {
        return Result<size_t>::Failure(
            Error{ErrorCode::SizeOverflow, detail::LiteralView("Spine.SPN1"),
                  detail::LiteralView("SPN1 body size overflow"), 0u});
    }
    if (bodySize > UINT32_MAX) {
        return Result<size_t>::Failure(
            Error{ErrorCode::SizeOverflow, detail::LiteralView("Spine.SPN1"),
                  detail::LiteralView("SPN1 body exceeds u32"), 0u});
    }
    size_t total = bodySize;
    if (spec.prependNbl1Envelope && !CheckAddSize(total, kNbl1EnvelopeBytes, total)) {
        return Result<size_t>::Failure(
            Error{ErrorCode::SizeOverflow, detail::LiteralView("Spine.SPN1"),
                  detail::LiteralView("NBL1 size overflow"), 0u});
    }
    return Result<size_t>::Success(total);
}

// Opt-in strict pre-encode contract check for bakers and authoring tools.
[[nodiscard]] inline Result<void> ValidateSpn1BuildSpec(const Spn1BuildSpec& spec,
                                                        const Spn1BudgetLimits& limits = Spn1BudgetLimits{}) noexcept {
    const Result<size_t> sizeRes = ComputeSpn1EncodedSize(spec);
    if (sizeRes.IsErr()) {
        return Result<void>::Failure(sizeRes.GetError());
    }
    const size_t bodySize = sizeRes.Value() - (spec.prependNbl1Envelope ? kNbl1EnvelopeBytes : 0u);
    if (bodySize > limits.maxTotalBytes) {
        return Result<void>::Failure(
            Error{ErrorCode::OutOfCapacity, detail::LiteralView("Spine.SPN1"),
                  detail::LiteralView("SPN1 build spec exceeds maxTotalBytes"), 0u});
    }
    if (spec.format != Spn1Format::Json && spec.format != Spn1Format::Binary) {
        return Result<void>::Failure(
            Error{ErrorCode::InvalidEncoding, detail::LiteralView("Spine.SPN1"),
                  detail::LiteralView("SPN1 build spec format invalid"), 6u});
    }
    if (!IsFiniteFloat(spec.scale) || !(spec.scale > 0.0f)) {
        return Result<void>::Failure(
            Error{ErrorCode::InvalidArgument, detail::LiteralView("Spine.SPN1"),
                  detail::LiteralView("SPN1 build spec scale must be finite and positive"), 12u});
    }
    if (limits.enforceExportVersion &&
        !IsSpineExportVersionCompatible(spec.exportMajor, spec.exportMinor, limits.lockedExportMajor,
                                        limits.lockedExportMinor)) {
        return Result<void>::Failure(
            Error{ErrorCode::VersionMismatch, detail::LiteralView("Spine.SPN1"),
                  detail::LiteralView("SPN1 build spec export version mismatch"), 16u});
    }
    if ((spec.requiredCapabilities & ~kSpn1KnownCapabilityMask) != 0u) {
        return Result<void>::Failure(
            Error{ErrorCode::IncompatibleContent, detail::LiteralView("Spine.SPN1"),
                  detail::LiteralView("SPN1 build spec has unknown capability bits"), 24u});
    }
    if (spec.skeletonBytes.Size() == 0u || spec.atlasBytes.Size() == 0u) {
        return Result<void>::Failure(
            Error{ErrorCode::InvalidArgument, detail::LiteralView("Spine.SPN1"),
                  detail::LiteralView("SPN1 build spec skeleton and atlas must be non-empty"), 32u});
    }
    if (spec.pages.Size() == 0u || spec.pages.Size() > limits.maxPages) {
        return Result<void>::Failure(
            Error{ErrorCode::OutOfCapacity, detail::LiteralView("Spine.SPN1"),
                  detail::LiteralView("SPN1 build spec page count zero or exceeds maxPages"), 52u});
    }
    for (size_t i = 0u; i < spec.pages.Size(); ++i) {
        const Spn1PageEntry& e = spec.pages[i];
        if (e.textureGuid == 0u || e.width == 0u || e.height == 0u) {
            return Result<void>::Failure(
                Error{ErrorCode::InvalidArgument, detail::LiteralView("Spine.SPN1"),
                      detail::LiteralView("SPN1 build spec page GUID or dimensions invalid"),
                      static_cast<uint32_t>(i)});
        }
        if (static_cast<uint8_t>(e.srcEncoding) > 1u || static_cast<uint8_t>(e.uploadEncoding) > 1u ||
            static_cast<uint8_t>(e.filter) > 1u || static_cast<uint8_t>(e.wrapU) > 1u ||
            static_cast<uint8_t>(e.wrapV) > 1u) {
            return Result<void>::Failure(
                Error{ErrorCode::InvalidEncoding, detail::LiteralView("Spine.SPN1"),
                      detail::LiteralView("SPN1 build spec page enum out of range"), static_cast<uint32_t>(i)});
        }
    }
    return ValidateSpn1CapacityTable(spec.capacity, limits);
}

[[nodiscard]] inline Result<size_t> EncodeSpn1Payload(const Spn1BuildSpec& spec, Span<uint8_t> outBuffer) noexcept {
    const Result<size_t> requiredRes = ComputeSpn1EncodedSize(spec);
    if (requiredRes.IsErr()) {
        return requiredRes;
    }
    const size_t totalBytes = requiredRes.Value();
    if (outBuffer.Data() == nullptr || outBuffer.Size() < totalBytes) {
        const uint32_t pos = totalBytes > UINT32_MAX ? UINT32_MAX : static_cast<uint32_t>(totalBytes);
        return Result<size_t>::Failure(
            Error{ErrorCode::BufferTooSmall, detail::LiteralView("Spine.SPN1"),
                  detail::LiteralView("output buffer too small for SPN1 payload"), pos});
    }

    uint8_t* dst = outBuffer.Data();
    size_t bodyOffset = 0u;
    if (spec.prependNbl1Envelope) {
        dst[0] = 'N';
        dst[1] = 'B';
        dst[2] = 'L';
        dst[3] = '1';
        bodyOffset = kNbl1EnvelopeBytes;
    }

    uint8_t* p = dst + bodyOffset;
    const uint32_t bodyBytes = static_cast<uint32_t>(totalBytes - bodyOffset);
    const uint32_t skelOffset = kSpn1HeaderBytes;
    const uint32_t skelSize = static_cast<uint32_t>(spec.skeletonBytes.Size());
    const uint32_t atlasOffset = skelOffset + skelSize;
    const uint32_t atlasSize = static_cast<uint32_t>(spec.atlasBytes.Size());
    const uint32_t pageOffset = atlasOffset + atlasSize;
    const uint32_t pageSize = static_cast<uint32_t>(spec.pages.Size() * kSpn1PageEntryBytes);
    const uint32_t capOffset = pageOffset + pageSize;
    const uint32_t capSize = kSpn1CapacityTableBytes;

    memset(p, 0, kSpn1HeaderBytes);
    p[0] = 'S';
    p[1] = 'P';
    p[2] = 'N';
    p[3] = '1';
    detail::WriteLeU16(p + 4u, kSpn1Version);
    p[6] = static_cast<uint8_t>(spec.format);
    p[7] = 0u;
    detail::WriteLeU32(p + 8u, bodyBytes);
    detail::WriteLeF32(p + 12u, spec.scale);
    detail::WriteLeU16(p + 16u, spec.exportMajor);
    detail::WriteLeU16(p + 18u, spec.exportMinor);
    detail::WriteLeU16(p + 20u, spec.exportPatch);
    detail::WriteLeU16(p + 22u, 0u);
    detail::WriteLeU32(p + 24u, spec.requiredCapabilities);
    detail::WriteLeU32(p + 28u, 0u);
    detail::WriteLeU32(p + 32u, skelOffset);
    detail::WriteLeU32(p + 36u, skelSize);
    detail::WriteLeU32(p + 40u, atlasOffset);
    detail::WriteLeU32(p + 44u, atlasSize);
    detail::WriteLeU32(p + 48u, pageOffset);
    detail::WriteLeU32(p + 52u, pageSize);
    detail::WriteLeU32(p + 56u, capOffset);
    detail::WriteLeU32(p + 60u, capSize);

    if (skelSize > 0u) {
        memmove(p + skelOffset, spec.skeletonBytes.Data(), skelSize);
    }
    if (atlasSize > 0u) {
        memmove(p + atlasOffset, spec.atlasBytes.Data(), atlasSize);
    }
    for (size_t i = 0u; i < spec.pages.Size(); ++i) {
        uint8_t* ep = p + pageOffset + i * kSpn1PageEntryBytes;
        const Spn1PageEntry& e = spec.pages[i];
        detail::WriteLeU64(ep + 0u, e.textureGuid);
        detail::WriteLeU32(ep + 8u, e.width);
        detail::WriteLeU32(ep + 12u, e.height);
        ep[16] = static_cast<uint8_t>(e.srcEncoding);
        ep[17] = static_cast<uint8_t>(e.uploadEncoding);
        ep[18] = static_cast<uint8_t>(e.filter);
        ep[19] = static_cast<uint8_t>(e.wrapU);
        ep[20] = static_cast<uint8_t>(e.wrapV);
        ep[21] = 0u;
        ep[22] = 0u;
        ep[23] = 0u;
    }

    uint8_t* cp = p + capOffset;
    detail::WriteLeU32(cp + 0u, spec.capacity.boneCount);
    detail::WriteLeU32(cp + 4u, spec.capacity.slotCount);
    detail::WriteLeU32(cp + 8u, spec.capacity.maxAttachmentVertices);
    detail::WriteLeU32(cp + 12u, spec.capacity.maxAttachmentIndices);
    detail::WriteLeU32(cp + 16u, spec.capacity.maxClipContourVertices);
    detail::WriteLeU32(cp + 20u, spec.capacity.maxPoseVertices);
    detail::WriteLeU32(cp + 24u, spec.capacity.maxPoseIndices);
    detail::WriteLeU32(cp + 28u, spec.capacity.maxEventsPerLoop);

    return Result<size_t>::Success(totalBytes);
}

} // namespace nova::spine

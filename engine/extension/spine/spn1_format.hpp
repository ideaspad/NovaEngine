#pragma once

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "math/vec2.hpp"
#include "memory/capacity.hpp"
#include "sequence/error.hpp"
#include "sequence/span.hpp"
#include "text/string_view.hpp"

// SDK-independent SPN1 v1 payload specification and structural validator
// (docs/architecture/presentation/spine.md §2.3, asset-catalog.md §2).
// Usable by P07 asset reader and P09 asset baker even when NOVA_ENABLE_SPINE=0.

namespace nova::spine {

inline constexpr uint32_t kNbl1EnvelopeBytes = 4u;
inline constexpr uint32_t kSpn1HeaderBytes = 64u;
inline constexpr uint32_t kSpn1PageEntryBytes = 24u;
inline constexpr uint32_t kSpn1CapacityTableBytes = 32u;
inline constexpr uint16_t kSpn1Version = 1u;
inline constexpr uint16_t kSpn1CatalogKind = 8u;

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
    uint32_t maxTotalBytes = 16u * 1024u * 1024u;
    uint32_t maxPages = 16u;
    uint32_t maxBones = 512u;
    uint32_t maxSlots = 512u;
    uint32_t maxAttachmentVertices = 16384u;
    uint32_t maxAttachmentIndices = 49152u;
    uint32_t maxClipContourVertices = 256u;
    uint32_t maxPoseVertices = 65535u;
    uint32_t maxPoseIndices = 65535u * 3u;
    uint32_t maxEventsPerLoop = 256u;
    uint16_t lockedExportMajor = 4u;
    uint16_t lockedExportMinor = 2u;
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

[[nodiscard]] inline uint16_t ReadLeU16(const uint8_t* ptr) noexcept {
    return static_cast<uint16_t>(static_cast<uint16_t>(ptr[0]) | (static_cast<uint16_t>(ptr[1]) << 8u));
}

[[nodiscard]] inline uint32_t ReadLeU32(const uint8_t* ptr) noexcept {
    return static_cast<uint32_t>(ptr[0]) | (static_cast<uint32_t>(ptr[1]) << 8u) |
           (static_cast<uint32_t>(ptr[2]) << 16u) | (static_cast<uint32_t>(ptr[3]) << 24u);
}

[[nodiscard]] inline uint64_t ReadLeU64(const uint8_t* ptr) noexcept {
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

inline void WriteLeU16(uint8_t* ptr, uint16_t value) noexcept {
    ptr[0] = static_cast<uint8_t>(value & 0xFFu);
    ptr[1] = static_cast<uint8_t>((value >> 8u) & 0xFFu);
}

inline void WriteLeU32(uint8_t* ptr, uint32_t value) noexcept {
    ptr[0] = static_cast<uint8_t>(value & 0xFFu);
    ptr[1] = static_cast<uint8_t>((value >> 8u) & 0xFFu);
    ptr[2] = static_cast<uint8_t>((value >> 16u) & 0xFFu);
    ptr[3] = static_cast<uint8_t>((value >> 24u) & 0xFFu);
}

inline void WriteLeU64(uint8_t* ptr, uint64_t value) noexcept {
    WriteLeU32(ptr, static_cast<uint32_t>(value & UINT64_C(0xFFFFFFFF)));
    WriteLeU32(ptr + 4u, static_cast<uint32_t>((value >> 32u) & UINT64_C(0xFFFFFFFF)));
}

inline void WriteLeF32(uint8_t* ptr, float value) noexcept {
    uint32_t bits = 0u;
    memcpy(&bits, &value, sizeof(uint32_t));
    WriteLeU32(ptr, bits);
}

[[nodiscard]] inline Spn1ValidationDiagnostic MakeSpn1Error(ErrorCode code, StringView msg, uint32_t offset,
                                                            uint64_t skeletonGuid = 0u,
                                                            uint64_t textureGuid = 0u,
                                                            uint32_t pageIndex = 0u) noexcept {
    Spn1ValidationDiagnostic diag{};
    diag.error = Error{code, StringView::FromBytes("Spine.SPN1", 10), msg, offset};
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
            Error{ErrorCode::InvalidEncoding, StringView::FromBytes("Spine.NBL1", 10),
                  StringView::FromBytes("NBL1 envelope truncated", 23), 0u});
    }
    const uint8_t* bytes = rawBlob.Data();
    if (bytes[0] != 'N' || bytes[1] != 'B' || bytes[2] != 'L' || bytes[3] != '1') {
        return Result<Span<const uint8_t>>::Failure(
            Error{ErrorCode::InvalidEncoding, StringView::FromBytes("Spine.NBL1", 10),
                  StringView::FromBytes("NBL1 magic mismatch", 19), 0u});
    }
    Span<const uint8_t> body{};
    if (!rawBlob.TrySubspan(kNbl1EnvelopeBytes, rawBlob.Size() - kNbl1EnvelopeBytes, body)) {
        return Result<Span<const uint8_t>>::Failure(
            Error{ErrorCode::InvalidEncoding, StringView::FromBytes("Spine.NBL1", 10),
                  StringView::FromBytes("NBL1 body subspan failed", 24), kNbl1EnvelopeBytes});
    }
    return Result<Span<const uint8_t>>::Success(body);
}

// Reads page entry at index from an already-validated Spn1ParsedView.
[[nodiscard]] inline bool ReadSpn1PageEntry(const Spn1ParsedView& view, uint32_t pageIndex,
                                            Spn1PageEntry& outEntry) noexcept {
    if (pageIndex >= view.pageCount || view.rawPageTableBytes.Data() == nullptr) {
        return false;
    }
    const size_t offset = static_cast<size_t>(pageIndex) * kSpn1PageEntryBytes;
    if (offset + kSpn1PageEntryBytes > view.rawPageTableBytes.Size()) {
        return false;
    }
    const uint8_t* p = view.rawPageTableBytes.Data() + offset;
    outEntry.textureGuid = detail::ReadLeU64(p + 0u);
    outEntry.width = detail::ReadLeU32(p + 8u);
    outEntry.height = detail::ReadLeU32(p + 12u);
    outEntry.srcEncoding = static_cast<Spn1ColorEncoding>(p[16]);
    outEntry.uploadEncoding = static_cast<Spn1ColorEncoding>(p[17]);
    outEntry.filter = static_cast<Spn1FilterMode>(p[18]);
    outEntry.wrapU = static_cast<Spn1WrapMode>(p[19]);
    outEntry.wrapV = static_cast<Spn1WrapMode>(p[20]);
    return true;
}

// Validates a raw SPN1 v1 payload (after NBL1 prefix has been stripped).
// Guarantees zero heap allocation, overflow-checked range validation, and exact field diagnostics.
[[nodiscard]] inline Result<Spn1ParsedView> ValidateSpn1Payload(Span<const uint8_t> body,
                                                                const Spn1BudgetLimits& limits = Spn1BudgetLimits{},
                                                                uint16_t expectedCatalogBodyVersion = kSpn1Version,
                                                                uint64_t skeletonGuid = 0u,
                                                                Spn1ValidationDiagnostic* outDiag = nullptr) noexcept {
    auto fail = [&](ErrorCode code, const char* msg, uint32_t offset, uint64_t texGuid = 0u,
                    uint32_t pageIdx = 0u) -> Result<Spn1ParsedView> {
        const Spn1ValidationDiagnostic d =
            detail::MakeSpn1Error(code, StringView(msg), offset, skeletonGuid, texGuid, pageIdx);
        if (outDiag != nullptr) {
            *outDiag = d;
        }
        return Result<Spn1ParsedView>::Failure(d.error);
    };

    if (body.Data() == nullptr || body.Size() < kSpn1HeaderBytes) {
        return fail(ErrorCode::InvalidEncoding, "SPN1 payload shorter than 64-byte header", 0u);
    }
    if (body.Size() > limits.maxTotalBytes) {
        return fail(ErrorCode::OutOfCapacity, "SPN1 payload exceeds budget maxTotalBytes", 0u);
    }

    const uint8_t* p = body.Data();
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
    if (static_cast<size_t>(totalBytes) != body.Size()) {
        return fail(ErrorCode::InvalidEncoding, "SPN1 totalBytes does not match payload size", 8u);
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
        (exportMajor != limits.lockedExportMajor || exportMinor != limits.lockedExportMinor)) {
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

    // Validate each 24-byte page entry.
    for (uint32_t i = 0u; i < pageCount; ++i) {
        const uint32_t entryOffset = pages.offset + i * kSpn1PageEntryBytes;
        const uint8_t* ep = p + entryOffset;
        const uint64_t texGuid = detail::ReadLeU64(ep + 0u);
        const uint32_t w = detail::ReadLeU32(ep + 8u);
        const uint32_t h = detail::ReadLeU32(ep + 12u);
        if (texGuid == 0u) {
            return fail(ErrorCode::InvalidArgument, "SPN1 page texture GUID must be non-zero", entryOffset, 0u, i);
        }
        if (w == 0u || h == 0u) {
            return fail(ErrorCode::InvalidArgument, "SPN1 page texture dimensions must be positive", entryOffset + 8u,
                        texGuid, i);
        }
        if (ep[16] > 1u || ep[17] > 1u) {
            return fail(ErrorCode::InvalidEncoding, "SPN1 page color encoding out of range [0..1]", entryOffset + 16u,
                        texGuid, i);
        }
        if (ep[18] > 1u) {
            return fail(ErrorCode::InvalidEncoding, "SPN1 page filter out of range [0..1]", entryOffset + 18u, texGuid,
                        i);
        }
        if (ep[19] > 1u || ep[20] > 1u) {
            return fail(ErrorCode::InvalidEncoding, "SPN1 page wrap mode out of range [0..1]", entryOffset + 19u,
                        texGuid, i);
        }
        if (ep[21] != 0u || ep[22] != 0u || ep[23] != 0u) {
            return fail(ErrorCode::InvalidEncoding, "SPN1 page reserved bytes must be zero", entryOffset + 21u, texGuid,
                        i);
        }
    }

    // Validate fixed 8 x u32 capacity table.
    const uint8_t* cp = p + caps.offset;
    Spn1CapacityTable cap{};
    cap.boneCount = detail::ReadLeU32(cp + 0u);
    cap.slotCount = detail::ReadLeU32(cp + 4u);
    cap.maxAttachmentVertices = detail::ReadLeU32(cp + 8u);
    cap.maxAttachmentIndices = detail::ReadLeU32(cp + 12u);
    cap.maxClipContourVertices = detail::ReadLeU32(cp + 16u);
    cap.maxPoseVertices = detail::ReadLeU32(cp + 20u);
    cap.maxPoseIndices = detail::ReadLeU32(cp + 24u);
    cap.maxEventsPerLoop = detail::ReadLeU32(cp + 28u);

    if (cap.boneCount == 0u || cap.boneCount > limits.maxBones) {
        return fail(ErrorCode::OutOfCapacity, "SPN1 boneCount zero or exceeds budget", caps.offset + 0u);
    }
    if (cap.slotCount > limits.maxSlots) {
        return fail(ErrorCode::OutOfCapacity, "SPN1 slotCount exceeds budget", caps.offset + 4u);
    }
    if (cap.maxAttachmentVertices > limits.maxAttachmentVertices) {
        return fail(ErrorCode::OutOfCapacity, "SPN1 maxAttachmentVertices exceeds budget", caps.offset + 8u);
    }
    if (cap.maxAttachmentIndices > limits.maxAttachmentIndices) {
        return fail(ErrorCode::OutOfCapacity, "SPN1 maxAttachmentIndices exceeds budget", caps.offset + 12u);
    }
    if (cap.maxClipContourVertices > limits.maxClipContourVertices) {
        return fail(ErrorCode::OutOfCapacity, "SPN1 maxClipContourVertices exceeds budget", caps.offset + 16u);
    }
    if (cap.maxPoseVertices > limits.maxPoseVertices) {
        return fail(ErrorCode::OutOfCapacity, "SPN1 maxPoseVertices exceeds budget", caps.offset + 20u);
    }
    if (cap.maxPoseIndices > limits.maxPoseIndices) {
        return fail(ErrorCode::OutOfCapacity, "SPN1 maxPoseIndices exceeds budget", caps.offset + 24u);
    }
    if (cap.maxEventsPerLoop > limits.maxEventsPerLoop) {
        return fail(ErrorCode::OutOfCapacity, "SPN1 maxEventsPerLoop exceeds budget", caps.offset + 28u);
    }

    // Overflow-checked vertex/index buffer byte upper bounds (20B base + 4B dark + 2B index).
    size_t checkedBytes = 0u;
    if (!CheckByteSize(cap.maxPoseVertices, 24u, checkedBytes) ||
        !CheckByteSize(cap.maxPoseIndices, sizeof(uint16_t), checkedBytes)) {
        return fail(ErrorCode::SizeOverflow, "SPN1 pose vertex/index byte size overflow", caps.offset + 20u);
    }

    Spn1ParsedView view{};
    view.header.version = version;
    view.header.format = static_cast<Spn1Format>(formatRaw);
    view.header.totalBytes = totalBytes;
    view.header.scale = scale;
    view.header.exportMajor = exportMajor;
    view.header.exportMinor = exportMinor;
    view.header.exportPatch = exportPatch;
    view.header.requiredCapabilities = requiredCaps;
    view.header.skeletonRange = skel;
    view.header.atlasRange = atlas;
    view.header.pageTableRange = pages;
    view.header.capacityTableRange = caps;
    (void)body.TrySubspan(skel.offset, skel.size, view.skeletonBytes);
    (void)body.TrySubspan(atlas.offset, atlas.size, view.atlasBytes);
    (void)body.TrySubspan(pages.offset, pages.size, view.rawPageTableBytes);
    view.pageCount = pageCount;
    view.capacity = cap;
    return Result<Spn1ParsedView>::Success(view);
}

// Validates NBL1 outer envelope + SPN1 inner payload in one step.
[[nodiscard]] inline Result<Spn1ParsedView> ValidateSpn1BlobEnvelope(
    Span<const uint8_t> rawNbl1Blob, const Spn1BudgetLimits& limits = Spn1BudgetLimits{},
    uint16_t expectedCatalogBodyVersion = kSpn1Version, uint64_t skeletonGuid = 0u,
    Spn1ValidationDiagnostic* outDiag = nullptr) noexcept {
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
    auto fail = [&](ErrorCode code, const char* msg, uint32_t offset, uint64_t texGuid,
                    uint32_t pageIdx) -> Result<void> {
        const Spn1ValidationDiagnostic d =
            detail::MakeSpn1Error(code, StringView(msg), offset, skeletonGuid, texGuid, pageIdx);
        if (outDiag != nullptr) {
            *outDiag = d;
        }
        return Result<void>::Failure(d.error);
    };

    // 1. Every declared dependency must be a valid texture kind and unique by GUID.
    for (size_t i = 0u; i < declaredDeps.Size(); ++i) {
        const Spn1DeclaredDependency& dep = declaredDeps[i];
        if (dep.guid == 0u) {
            return fail(ErrorCode::InvalidArgument, "declared SPN1 dependency GUID is zero", 0u, 0u,
                        static_cast<uint32_t>(i));
        }
        if (dep.catalogKind != 1u && dep.catalogKind != 2u) {
            return fail(ErrorCode::IncompatibleContent, "SPN1 page dependency is not a texture kind (1/2)", 0u,
                        dep.guid, static_cast<uint32_t>(i));
        }
        for (size_t j = i + 1u; j < declaredDeps.Size(); ++j) {
            if (declaredDeps[j].guid == dep.guid) {
                return fail(ErrorCode::DuplicateKey, "duplicate texture GUID in skeleton dependency edges", 0u,
                            dep.guid, static_cast<uint32_t>(j));
            }
        }
    }

    // 2. Every page in SPN1 must exist in declaredDeps.
    for (uint32_t pIdx = 0u; pIdx < view.pageCount; ++pIdx) {
        Spn1PageEntry entry{};
        (void)ReadSpn1PageEntry(view, pIdx, entry);
        bool found = false;
        for (size_t i = 0u; i < declaredDeps.Size(); ++i) {
            if (declaredDeps[i].guid == entry.textureGuid) {
                found = true;
                break;
            }
        }
        if (!found) {
            const uint32_t byteOff = view.header.pageTableRange.offset + pIdx * kSpn1PageEntryBytes;
            return fail(ErrorCode::MissingDependency, "SPN1 page texture GUID missing from catalog dependency edges",
                        byteOff, entry.textureGuid, pIdx);
        }
    }

    // 3. No extraneous unreferenced declared texture edge (deduplicated page set must match declared set).
    for (size_t i = 0u; i < declaredDeps.Size(); ++i) {
        bool referenced = false;
        for (uint32_t pIdx = 0u; pIdx < view.pageCount; ++pIdx) {
            Spn1PageEntry entry{};
            (void)ReadSpn1PageEntry(view, pIdx, entry);
            if (entry.textureGuid == declaredDeps[i].guid) {
                referenced = true;
                break;
            }
        }
        if (!referenced) {
            return fail(ErrorCode::IncompatibleContent, "catalog declares extra unused texture edge for SPN1", 0u,
                        declaredDeps[i].guid, static_cast<uint32_t>(i));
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
    size_t pageBytes = 0u;
    if (!CheckByteSize(spec.pages.Size(), kSpn1PageEntryBytes, pageBytes)) {
        return Result<size_t>::Failure(
            Error{ErrorCode::SizeOverflow, StringView::FromBytes("Spine.SPN1", 10),
                  StringView::FromBytes("page table size overflow", 24), 0u});
    }
    size_t bodySize = kSpn1HeaderBytes;
    if (!CheckAddSize(bodySize, spec.skeletonBytes.Size(), bodySize) ||
        !CheckAddSize(bodySize, spec.atlasBytes.Size(), bodySize) ||
        !CheckAddSize(bodySize, pageBytes, bodySize) ||
        !CheckAddSize(bodySize, kSpn1CapacityTableBytes, bodySize)) {
        return Result<size_t>::Failure(
            Error{ErrorCode::SizeOverflow, StringView::FromBytes("Spine.SPN1", 10),
                  StringView::FromBytes("SPN1 body size overflow", 23), 0u});
    }
    if (bodySize > UINT32_MAX) {
        return Result<size_t>::Failure(
            Error{ErrorCode::SizeOverflow, StringView::FromBytes("Spine.SPN1", 10),
                  StringView::FromBytes("SPN1 body exceeds u32", 21), 0u});
    }
    size_t total = bodySize;
    if (spec.prependNbl1Envelope && !CheckAddSize(total, kNbl1EnvelopeBytes, total)) {
        return Result<size_t>::Failure(
            Error{ErrorCode::SizeOverflow, StringView::FromBytes("Spine.SPN1", 10),
                  StringView::FromBytes("NBL1 size overflow", 18), 0u});
    }
    return Result<size_t>::Success(total);
}

[[nodiscard]] inline Result<size_t> EncodeSpn1Payload(const Spn1BuildSpec& spec, Span<uint8_t> outBuffer) noexcept {
    const Result<size_t> requiredRes = ComputeSpn1EncodedSize(spec);
    if (requiredRes.IsErr()) {
        return requiredRes;
    }
    const size_t totalBytes = requiredRes.Value();
    if (outBuffer.Data() == nullptr || outBuffer.Size() < totalBytes) {
        return Result<size_t>::Failure(
            Error{ErrorCode::BufferTooSmall, StringView::FromBytes("Spine.SPN1", 10),
                  StringView::FromBytes("output buffer too small for SPN1 payload", 40),
                  static_cast<uint32_t>(totalBytes)});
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
        memcpy(p + skelOffset, spec.skeletonBytes.Data(), skelSize);
    }
    if (atlasSize > 0u) {
        memcpy(p + atlasOffset, spec.atlasBytes.Data(), atlasSize);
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

#pragma once

// P01 Presentation Common Protocol - Asset Catalog (NPAC v1), NBL1 Envelope,
// PrefabTree (NPTR v1), SpriteMap (NSM1 v1), Atlas (NAT2), Effect (NEF1 v1),
// and Spine (SPN1) Wire Contracts & Validators.
//
// All wire layouts are explicitly little-endian, unpadded, field-by-field decoded.
// Zero STL containers/strings/algorithms (ADR-0012).

#include "tickets.hpp"

namespace nova::presentation::contract {

// ============================================================================
// Frozen FourCC Magics & Catalog Kind / Manager Type Mapping
// ============================================================================

inline constexpr uint32_t kMagicNpac = MakeFourCC('N', 'P', 'A', 'C');
inline constexpr uint32_t kMagicNbl1 = MakeFourCC('N', 'B', 'L', '1');
inline constexpr uint32_t kMagicNrg1 = MakeFourCC('N', 'R', 'G', '1');
inline constexpr uint32_t kMagicNat2 = MakeFourCC('N', 'A', 'T', '2');
inline constexpr uint32_t kMagicNsm1 = MakeFourCC('N', 'S', 'M', '1');
inline constexpr uint32_t kMagicNptr = MakeFourCC('N', 'P', 'T', 'R');
inline constexpr uint32_t kMagicNef1 = MakeFourCC('N', 'E', 'F', '1');
inline constexpr uint32_t kMagicSpn1 = MakeFourCC('S', 'P', 'N', '1');

// Exact kind values from docs/architecture/presentation/asset-catalog.md §2.
enum class CatalogKind : uint16_t {
    Invalid = 0u,
    TextureNrg1 = 1u,    // NRG1 -> Texture
    AtlasNat2 = 2u,      // NAT2 -> Texture
    SpriteMapNsm1 = 3u,  // NBL1 + NSM1 -> Blob
    PrefabTreeNptr = 4u, // NBL1 + NPTR -> Blob
    Material = 5u,       // NBL1 + Material -> Blob
    EffectNef1 = 6u,     // NBL1 + NEF1 -> Blob
    Mesh = 7u,           // NBL1 + Mesh -> Blob
    SpineSpn1 = 8u,      // NBL1 + SPN1 -> Blob (validated by P03 private bridge)
};

enum class CatalogManagerType : uint8_t {
    Unknown = 0u,
    Texture = 1u,
    Blob = 2u,
};

[[nodiscard]] constexpr bool IsValidCatalogKind(uint16_t rawKind) noexcept {
    return rawKind >= static_cast<uint16_t>(CatalogKind::TextureNrg1) &&
           rawKind <= static_cast<uint16_t>(CatalogKind::SpineSpn1);
}

[[nodiscard]] constexpr CatalogManagerType MapCatalogKindToManagerType(CatalogKind kind) noexcept {
    switch (kind) {
        case CatalogKind::TextureNrg1:
        case CatalogKind::AtlasNat2:
            return CatalogManagerType::Texture;
        case CatalogKind::SpriteMapNsm1:
        case CatalogKind::PrefabTreeNptr:
        case CatalogKind::Material:
        case CatalogKind::EffectNef1:
        case CatalogKind::Mesh:
        case CatalogKind::SpineSpn1:
            return CatalogManagerType::Blob;
        case CatalogKind::Invalid:
        default:
            return CatalogManagerType::Unknown;
    }
}

[[nodiscard]] constexpr bool RequiresNbl1Envelope(CatalogKind kind) noexcept {
    return MapCatalogKindToManagerType(kind) == CatalogManagerType::Blob;
}

// ============================================================================
// NBL1 Envelope (4-byte ASCII prefix wrapping kinds 3..8)
// ============================================================================

inline constexpr size_t kNbl1PrefixBytes = 4u;

[[nodiscard]] inline bool UnwrapNbl1Envelope(const uint8_t* payload,
                                             size_t payloadBytes,
                                             const uint8_t*& outBody,
                                             size_t& outBodyBytes,
                                             FirstError& outErr) noexcept {
    outBody = nullptr;
    outBodyBytes = 0u;
    if (payload == nullptr || payloadBytes <= kNbl1PrefixBytes) {
        outErr = FirstError::Make(ContractError::IncompatibleContent, ErrorStage::CatalogEnvelope, 0u, UINT32_MAX, 0u);
        return false;
    }
    if (ReadLe32(payload) != kMagicNbl1) {
        outErr = FirstError::Make(ContractError::IncompatibleContent, ErrorStage::CatalogEnvelope, 0u, UINT32_MAX, 0u);
        return false;
    }
    outBody = payload + kNbl1PrefixBytes;
    outBodyBytes = payloadBytes - kNbl1PrefixBytes;
    return true;
}

// ============================================================================
// NPAC v1 Catalog Wire Layout & Strict Validator (asset-catalog.md §2, §3, §5)
// ============================================================================

inline constexpr uint16_t kNpacMajorVersion = 1u;
inline constexpr uint16_t kNpacMinorVersion = 0u;
inline constexpr uint32_t kNpacHeaderBytes = 32u;
inline constexpr uint32_t kNpacRecordBytes = 80u;
inline constexpr uint32_t kNpacEdgeBytes = 4u;
inline constexpr uint32_t kNpacRootBytes = 4u;

inline constexpr uint32_t kNpacMaxRecords = 16384u;
inline constexpr uint32_t kNpacMaxEdges = 1048576u;
inline constexpr uint32_t kNpacMaxEdgesPerRecord = 4096u;
inline constexpr uint32_t kNpacMaxCatalogBytes = 32u * 1024u * 1024u;
inline constexpr uint32_t kNpacMaxSinglePayloadBytes = 128u * 1024u * 1024u;
inline constexpr uint64_t kNpacMaxTotalPayloadBytes = UINT64_C(1024) * 1024u * 1024u;

struct NpacHeader {
    uint32_t magic = kMagicNpac;
    uint16_t major = kNpacMajorVersion;
    uint16_t minor = kNpacMinorVersion;
    uint32_t featureBits = 0u;
    uint32_t recordCount = 0u;
    uint32_t edgeCount = 0u;
    uint32_t rootCount = 0u;
    uint32_t reserved0 = 0u;
    uint32_t reserved1 = 0u;
};

static_assert(sizeof(NpacHeader) == kNpacHeaderBytes);
static_assert(std::is_trivially_copyable_v<NpacHeader>);
static_assert(std::is_standard_layout_v<NpacHeader>);

struct NpacRecord {
    AssetGUID guid{};
    uint32_t variant = 0u;
    CatalogKind kind = CatalogKind::Invalid;
    uint16_t bodyVersion = 0u;
    uint64_t contentVersion = 0u;
    uint64_t payloadOffset = 0u;
    uint32_t payloadBytes = 0u;
    uint32_t edgeStart = 0u;
    uint32_t edgeCount = 0u;
    uint32_t reserved = 0u;
    Sha256Digest sha256{};
};

static_assert(sizeof(NpacRecord) == kNpacRecordBytes);
static_assert(std::is_trivially_copyable_v<NpacRecord>);
static_assert(std::is_standard_layout_v<NpacRecord>);

inline void EncodeNpacHeader(const NpacHeader& h, uint8_t out[kNpacHeaderBytes]) noexcept {
    WriteLe32(out + 0u, h.magic);
    WriteLe16(out + 4u, h.major);
    WriteLe16(out + 6u, h.minor);
    WriteLe32(out + 8u, h.featureBits);
    WriteLe32(out + 12u, h.recordCount);
    WriteLe32(out + 16u, h.edgeCount);
    WriteLe32(out + 20u, h.rootCount);
    WriteLe32(out + 24u, h.reserved0);
    WriteLe32(out + 28u, h.reserved1);
}

[[nodiscard]] inline NpacHeader DecodeNpacHeader(const uint8_t in[kNpacHeaderBytes]) noexcept {
    NpacHeader h{};
    h.magic = ReadLe32(in + 0u);
    h.major = ReadLe16(in + 4u);
    h.minor = ReadLe16(in + 6u);
    h.featureBits = ReadLe32(in + 8u);
    h.recordCount = ReadLe32(in + 12u);
    h.edgeCount = ReadLe32(in + 16u);
    h.rootCount = ReadLe32(in + 20u);
    h.reserved0 = ReadLe32(in + 24u);
    h.reserved1 = ReadLe32(in + 28u);
    return h;
}

inline void EncodeNpacRecord(const NpacRecord& r, uint8_t out[kNpacRecordBytes]) noexcept {
    WriteLe64(out + 0u, r.guid.value);
    WriteLe32(out + 8u, r.variant);
    WriteLe16(out + 12u, static_cast<uint16_t>(r.kind));
    WriteLe16(out + 14u, r.bodyVersion);
    WriteLe64(out + 16u, r.contentVersion);
    WriteLe64(out + 24u, r.payloadOffset);
    WriteLe32(out + 32u, r.payloadBytes);
    WriteLe32(out + 36u, r.edgeStart);
    WriteLe32(out + 40u, r.edgeCount);
    WriteLe32(out + 44u, r.reserved);
    memcpy(out + 48u, r.sha256.bytes, kSha256Bytes);
}

[[nodiscard]] inline NpacRecord DecodeNpacRecord(const uint8_t in[kNpacRecordBytes]) noexcept {
    NpacRecord r{};
    r.guid = AssetGUID{ReadLe64(in + 0u)};
    r.variant = ReadLe32(in + 8u);
    r.kind = static_cast<CatalogKind>(ReadLe16(in + 12u));
    r.bodyVersion = ReadLe16(in + 14u);
    r.contentVersion = ReadLe64(in + 16u);
    r.payloadOffset = ReadLe64(in + 24u);
    r.payloadBytes = ReadLe32(in + 32u);
    r.edgeStart = ReadLe32(in + 36u);
    r.edgeCount = ReadLe32(in + 40u);
    r.reserved = ReadLe32(in + 44u);
    memcpy(r.sha256.bytes, in + 48u, kSha256Bytes);
    return r;
}

struct NpacValidateOptions {
    bool allowEmpty = false;
    bool verifyPayloadSize = false;
    uint64_t totalPayloadBytes = 0u;
    uint32_t maxRecords = kNpacMaxRecords;
    uint32_t maxEdges = kNpacMaxEdges;
    uint32_t maxEdgesPerRecord = kNpacMaxEdgesPerRecord;
};

struct NpacValidatedView {
    const uint8_t* bytes = nullptr;
    size_t byteSize = 0u;
    NpacHeader header{};
    size_t recordsOffset = 0u;
    size_t edgesOffset = 0u;
    size_t rootsOffset = 0u;
    uint64_t expectedPayloadBytes = 0u;

    [[nodiscard]] NpacRecord RecordAt(uint32_t index) const noexcept {
        return DecodeNpacRecord(bytes + recordsOffset + static_cast<size_t>(index) * kNpacRecordBytes);
    }

    [[nodiscard]] uint32_t EdgeAt(uint32_t edgeIndex) const noexcept {
        return ReadLe32(bytes + edgesOffset + static_cast<size_t>(edgeIndex) * kNpacEdgeBytes);
    }

    [[nodiscard]] uint32_t RootAt(uint32_t rootIndex) const noexcept {
        return ReadLe32(bytes + rootsOffset + static_cast<size_t>(rootIndex) * kNpacRootBytes);
    }
};

// Validates NPAC v1 envelope, counts, total size, row ordering, payload contiguity,
// CSR edge bounds/uniqueness/no-self-loop, root uniqueness, reachability, and acyclicity.
// Caller supplies scratch buffers of at least `recordCount` entries for graph checks when
// `recordCount > 0` (if null, graph check uses an internal stack buffer up to 256 records).
[[nodiscard]] inline bool ValidateNpacCatalog(const uint8_t* data,
                                              size_t size,
                                              const NpacValidateOptions& opts,
                                              NpacValidatedView& outView,
                                              FirstError& outErr,
                                              uint8_t* visitScratch = nullptr,
                                              uint32_t* queueScratch = nullptr,
                                              size_t scratchCount = 0u) noexcept {
    outView = NpacValidatedView{};
    outErr = FirstError{};

    if (data == nullptr || size < kNpacHeaderBytes || size > kNpacMaxCatalogBytes) {
        outErr = FirstError::Make(ContractError::IncompatibleContent, ErrorStage::CatalogEnvelope, 0u, UINT32_MAX, 0u);
        return false;
    }

    const NpacHeader h = DecodeNpacHeader(data);
    if (h.magic != kMagicNpac) {
        outErr = FirstError::Make(ContractError::IncompatibleContent, ErrorStage::CatalogEnvelope, 0u, UINT32_MAX, 0u);
        return false;
    }
    if (h.major != kNpacMajorVersion || h.minor != kNpacMinorVersion) {
        outErr = FirstError::Make(ContractError::VersionMismatch, ErrorStage::CatalogEnvelope, 0u, UINT32_MAX, 4u);
        return false;
    }
    if (h.featureBits != 0u || h.reserved0 != 0u || h.reserved1 != 0u) {
        outErr = FirstError::Make(ContractError::IncompatibleContent, ErrorStage::CatalogEnvelope, 0u, UINT32_MAX, 8u);
        return false;
    }

    if (h.recordCount == 0u) {
        if (!opts.allowEmpty || h.edgeCount != 0u || h.rootCount != 0u || size != kNpacHeaderBytes) {
            outErr =
                FirstError::Make(ContractError::IncompatibleContent, ErrorStage::CatalogEnvelope, 0u, UINT32_MAX, 12u);
            return false;
        }
        if (opts.verifyPayloadSize && opts.totalPayloadBytes != 0u) {
            outErr =
                FirstError::Make(ContractError::IncompatibleContent, ErrorStage::CatalogEnvelope, 0u, UINT32_MAX, 0u);
            return false;
        }
        outView.bytes = data;
        outView.byteSize = size;
        outView.header = h;
        outView.recordsOffset = kNpacHeaderBytes;
        outView.edgesOffset = kNpacHeaderBytes;
        outView.rootsOffset = kNpacHeaderBytes;
        outView.expectedPayloadBytes = 0u;
        return true;
    }

    if (h.recordCount > opts.maxRecords || h.edgeCount > opts.maxEdges || h.rootCount == 0u ||
        h.rootCount > h.recordCount) {
        outErr = FirstError::Make(ContractError::OutOfCapacity, ErrorStage::CatalogEnvelope, 0u, UINT32_MAX, 12u, 0u,
                                  0u, h.recordCount, opts.maxRecords);
        return false;
    }

    // Checked 64-bit size: 32 + 80*N + 4*E + 4*R == size.
    uint64_t recBytes = 0u;
    uint64_t edgeBytes = 0u;
    uint64_t rootBytes = 0u;
    uint64_t expectedSize = kNpacHeaderBytes;
    if (!CheckedMulU64(h.recordCount, kNpacRecordBytes, recBytes) ||
        !CheckedMulU64(h.edgeCount, kNpacEdgeBytes, edgeBytes) ||
        !CheckedMulU64(h.rootCount, kNpacRootBytes, rootBytes) ||
        !CheckedAddU64(expectedSize, recBytes, expectedSize) ||
        !CheckedAddU64(expectedSize, edgeBytes, expectedSize) ||
        !CheckedAddU64(expectedSize, rootBytes, expectedSize)) {
        outErr = FirstError::Make(ContractError::SizeOverflow, ErrorStage::CatalogEnvelope, 0u, UINT32_MAX, 12u);
        return false;
    }
    if (expectedSize != static_cast<uint64_t>(size)) {
        outErr = FirstError::Make(ContractError::IncompatibleContent, ErrorStage::CatalogEnvelope, 0u, UINT32_MAX, 12u);
        return false;
    }

    const size_t recordsOff = kNpacHeaderBytes;
    const size_t edgesOff = recordsOff + static_cast<size_t>(recBytes);
    const size_t rootsOff = edgesOff + static_cast<size_t>(edgeBytes);

    uint64_t expectedPayloadCursor = 0u;
    uint32_t expectedEdgeCursor = 0u;
    AssetKey prevKey{};
    bool hasPrevKey = false;

    for (uint32_t i = 0u; i < h.recordCount; ++i) {
        const size_t rowOff = recordsOff + static_cast<size_t>(i) * kNpacRecordBytes;
        const NpacRecord r = DecodeNpacRecord(data + rowOff);

        if (!r.guid.IsValid()) {
            outErr = FirstError::Make(ContractError::InvalidArgument, ErrorStage::CatalogEnvelope, 0u, i,
                                      static_cast<uint32_t>(rowOff), 0u);
            return false;
        }
        const AssetKey curKey{r.guid, r.variant, 0u};
        if (hasPrevKey) {
            if (curKey == prevKey) {
                outErr = FirstError::Make(ContractError::DuplicateKey, ErrorStage::CatalogEnvelope, 0u, i,
                                          static_cast<uint32_t>(rowOff), r.guid.value);
                return false;
            }
            if (!prevKey.Before(curKey)) {
                outErr = FirstError::Make(ContractError::InvalidEncoding, ErrorStage::CatalogEnvelope, 0u, i,
                                          static_cast<uint32_t>(rowOff), r.guid.value);
                return false;
            }
        }
        prevKey = curKey;
        hasPrevKey = true;

        if (!IsValidCatalogKind(static_cast<uint16_t>(r.kind)) || r.bodyVersion == 0u || r.contentVersion == 0u ||
            r.reserved != 0u) {
            outErr = FirstError::Make(ContractError::IncompatibleContent, ErrorStage::CatalogEnvelope, 0u, i,
                                      static_cast<uint32_t>(rowOff + 12u), r.guid.value);
            return false;
        }
        if (r.payloadBytes == 0u || r.payloadBytes > kNpacMaxSinglePayloadBytes) {
            outErr = FirstError::Make(ContractError::OutOfCapacity, ErrorStage::CatalogEnvelope, 0u, i,
                                      static_cast<uint32_t>(rowOff + 32u), r.guid.value, 0u, r.payloadBytes,
                                      kNpacMaxSinglePayloadBytes);
            return false;
        }
        if (r.payloadOffset != expectedPayloadCursor) {
            outErr = FirstError::Make(ContractError::InvalidEncoding, ErrorStage::CatalogEnvelope, 0u, i,
                                      static_cast<uint32_t>(rowOff + 24u), r.guid.value);
            return false;
        }
        if (!CheckedAddU64(expectedPayloadCursor, r.payloadBytes, expectedPayloadCursor) ||
            expectedPayloadCursor > kNpacMaxTotalPayloadBytes) {
            outErr = FirstError::Make(ContractError::SizeOverflow, ErrorStage::CatalogEnvelope, 0u, i,
                                      static_cast<uint32_t>(rowOff + 32u), r.guid.value);
            return false;
        }
        if (opts.verifyPayloadSize && (r.payloadOffset > opts.totalPayloadBytes ||
                                       r.payloadBytes > opts.totalPayloadBytes - r.payloadOffset)) {
            outErr = FirstError::Make(ContractError::OutOfCapacity, ErrorStage::CatalogEnvelope, 0u, i,
                                      static_cast<uint32_t>(rowOff + 24u), r.guid.value);
            return false;
        }

        if (r.edgeStart != expectedEdgeCursor || r.edgeCount > opts.maxEdgesPerRecord ||
            CheckIndexSpan(h.edgeCount, r.edgeStart, r.edgeCount) != RangeCheckStatus::Ok) {
            outErr = FirstError::Make(ContractError::InvalidEncoding, ErrorStage::CatalogGraph, 0u, i,
                                      static_cast<uint32_t>(rowOff + 36u), r.guid.value);
            return false;
        }

        // Verify per-row edges: strictly ascending, in [0, N), no self-loop.
        uint32_t prevDep = 0u;
        for (uint32_t e = 0u; e < r.edgeCount; ++e) {
            const size_t eOff = edgesOff + static_cast<size_t>(r.edgeStart + e) * kNpacEdgeBytes;
            const uint32_t dep = ReadLe32(data + eOff);
            if (dep >= h.recordCount) {
                outErr = FirstError::Make(ContractError::MissingDependency, ErrorStage::CatalogGraph, 0u, i,
                                          static_cast<uint32_t>(eOff), r.guid.value);
                return false;
            }
            if (dep == i) {
                outErr = FirstError::Make(ContractError::CyclicDependency, ErrorStage::CatalogGraph, 0u, i,
                                          static_cast<uint32_t>(eOff), r.guid.value);
                return false;
            }
            if (e > 0u && dep <= prevDep) {
                outErr = FirstError::Make(ContractError::DuplicateKey, ErrorStage::CatalogGraph, 0u, i,
                                          static_cast<uint32_t>(eOff), r.guid.value);
                return false;
            }
            prevDep = dep;
        }
        expectedEdgeCursor += r.edgeCount;
    }

    if (expectedEdgeCursor != h.edgeCount) {
        outErr = FirstError::Make(ContractError::InvalidEncoding, ErrorStage::CatalogGraph, 0u, UINT32_MAX,
                                  static_cast<uint32_t>(edgesOff));
        return false;
    }
    if (opts.verifyPayloadSize && expectedPayloadCursor != opts.totalPayloadBytes) {
        outErr = FirstError::Make(ContractError::IncompatibleContent, ErrorStage::CatalogEnvelope, 0u, UINT32_MAX, 0u);
        return false;
    }

    // Verify roots: strictly ascending, in [0, N).
    uint32_t prevRoot = 0u;
    for (uint32_t r = 0u; r < h.rootCount; ++r) {
        const size_t rOff = rootsOff + static_cast<size_t>(r) * kNpacRootBytes;
        const uint32_t rootIdx = ReadLe32(data + rOff);
        if (rootIdx >= h.recordCount) {
            outErr = FirstError::Make(ContractError::MissingDependency, ErrorStage::CatalogGraph, 0u, rootIdx,
                                      static_cast<uint32_t>(rOff));
            return false;
        }
        if (r > 0u && rootIdx <= prevRoot) {
            outErr = FirstError::Make(ContractError::DuplicateKey, ErrorStage::CatalogGraph, 0u, rootIdx,
                                      static_cast<uint32_t>(rOff));
            return false;
        }
        prevRoot = rootIdx;
    }

    // Graph reachability & acyclicity check (iterative DFS with bounded scratch).
    constexpr size_t kInlineGraphMax = 256u;
    uint8_t inlineState[kInlineGraphMax]{};
    uint32_t inlineStack[kInlineGraphMax]{};
    uint8_t* state = visitScratch;
    uint32_t* stack = queueScratch;
    if (state == nullptr || stack == nullptr || scratchCount < h.recordCount) {
        if (h.recordCount > kInlineGraphMax) {
            outErr = FirstError::Make(ContractError::BufferTooSmall, ErrorStage::CatalogGraph, 0u, UINT32_MAX, 0u, 0u,
                                      0u, h.recordCount, static_cast<uint32_t>(kInlineGraphMax));
            return false;
        }
        state = inlineState;
        stack = inlineStack;
    }

    // 1. Cycle detection via Kahn's algorithm or iterative 3-color DFS (0=unvisited, 1=visiting, 2=done).
    //    Also track reachability from roots via bit 4 (0x10).
    for (uint32_t i = 0u; i < h.recordCount; ++i) {
        state[i] = 0u;
    }

    // BFS reachability from roots first.
    uint32_t qHead = 0u;
    uint32_t qTail = 0u;
    for (uint32_t r = 0u; r < h.rootCount; ++r) {
        const uint32_t rootIdx = ReadLe32(data + rootsOff + static_cast<size_t>(r) * kNpacRootBytes);
        if ((state[rootIdx] & 0x10u) == 0u) {
            state[rootIdx] |= 0x10u;
            stack[qTail++] = rootIdx;
        }
    }
    while (qHead < qTail) {
        const uint32_t u = stack[qHead++];
        const NpacRecord rec = DecodeNpacRecord(data + recordsOff + static_cast<size_t>(u) * kNpacRecordBytes);
        for (uint32_t e = 0u; e < rec.edgeCount; ++e) {
            const uint32_t v = ReadLe32(data + edgesOff + static_cast<size_t>(rec.edgeStart + e) * kNpacEdgeBytes);
            if ((state[v] & 0x10u) == 0u) {
                state[v] |= 0x10u;
                stack[qTail++] = v;
            }
        }
    }
    for (uint32_t i = 0u; i < h.recordCount; ++i) {
        if ((state[i] & 0x10u) == 0u) {
            const NpacRecord rec = DecodeNpacRecord(data + recordsOff + static_cast<size_t>(i) * kNpacRecordBytes);
            outErr = FirstError::Make(ContractError::IncompatibleContent, ErrorStage::CatalogGraph, 0u, i,
                                      static_cast<uint32_t>(recordsOff + static_cast<size_t>(i) * kNpacRecordBytes),
                                      rec.guid.value);
            return false;
        }
    }

    // Cycle check: iterative topological peel using remaining out-degree in stack[].
    for (uint32_t i = 0u; i < h.recordCount; ++i) {
        state[i] = 0u; // 0 = unvisited, 1 = on-stack, 2 = done
    }
    for (uint32_t start = 0u; start < h.recordCount; ++start) {
        if (state[start] != 0u) {
            continue;
        }
        uint32_t sp = 0u;
        stack[sp++] = start;
        while (sp > 0u) {
            const uint32_t u = stack[sp - 1u];
            if (state[u] == 2u) {
                --sp;
                continue;
            }
            if (state[u] == 0u) {
                state[u] = 1u;
            }
            const NpacRecord rec = DecodeNpacRecord(data + recordsOff + static_cast<size_t>(u) * kNpacRecordBytes);
            bool pushedChild = false;
            for (uint32_t e = 0u; e < rec.edgeCount; ++e) {
                const uint32_t v = ReadLe32(data + edgesOff + static_cast<size_t>(rec.edgeStart + e) * kNpacEdgeBytes);
                if (state[v] == 1u) {
                    outErr = FirstError::Make(ContractError::CyclicDependency, ErrorStage::CatalogGraph, 0u, u,
                                              static_cast<uint32_t>(edgesOff + static_cast<size_t>(rec.edgeStart + e) *
                                                                                   kNpacEdgeBytes),
                                              rec.guid.value);
                    return false;
                }
                if (state[v] == 0u) {
                    stack[sp++] = v;
                    pushedChild = true;
                    break;
                }
            }
            if (!pushedChild) {
                state[u] = 2u;
                --sp;
            }
        }
    }

    outView.bytes = data;
    outView.byteSize = size;
    outView.header = h;
    outView.recordsOffset = recordsOff;
    outView.edgesOffset = edgesOff;
    outView.rootsOffset = rootsOff;
    outView.expectedPayloadBytes = expectedPayloadCursor;
    return true;
}

// Computes NPAC-closure-v1 SHA-256 digest for one record given already-computed child closure digests
// in edge order (asset-catalog.md §3.4).
[[nodiscard]] inline Sha256Digest ComputeNpacClosureDigest(const NpacRecord& rec,
                                                           const Sha256Digest* childClosureDigests,
                                                           uint32_t childCount) noexcept {
    static constexpr char kTag[15] = {'N', 'P', 'A', 'C', '-', 'c', 'l', 'o', 's', 'u', 'r', 'e', '-', 'v', '1'};
    uint8_t recWire[kNpacRecordBytes]{};
    EncodeNpacRecord(rec, recWire);

    Sha256Hasher h;
    h.Update(kTag, sizeof(kTag));
    h.Update(recWire, 24u); // First 24 bytes: guid(8), variant(4), kind(2), bodyVersion(2), contentVersion(8)
    h.Update(rec.sha256.bytes, kSha256Bytes);
    h.UpdateU32Le(childCount);
    if (childClosureDigests != nullptr) {
        for (uint32_t i = 0u; i < childCount; ++i) {
            h.Update(childClosureDigests[i].bytes, kSha256Bytes);
        }
    }
    return h.Finish();
}

// ============================================================================
// PrefabTree NPTR v1 Wire Contract (components.md §版本 1 正文候选布局)
// ============================================================================

inline constexpr uint16_t kNptrVersion = 1u;
inline constexpr uint16_t kNptrHeaderBytes = 64u;
inline constexpr uint32_t kNptrSiteBytes = 16u;
inline constexpr uint32_t kNptrNodeBytes = 64u;
inline constexpr uint32_t kNptrComponentBytes = 40u;
inline constexpr uint32_t kNptrFieldBytes = 24u;
inline constexpr uint32_t kNptrRefBytes = 32u;

enum class PrefabFieldType : uint16_t {
    BoolU8 = 1u,
    Int64 = 2u,
    Float64 = 3u,
    Utf8String = 4u,
    RgbaF32 = 5u,
    RefIndex = 6u,
    AssetRef = 7u, // AssetGUID(8) + variant(4) = 12 bytes
};

enum class PrefabRefDomain : uint32_t {
    Internal = 0u,
    ExternalScene = 1u,
};

struct NptrSection {
    uint32_t offset = 0u;
    uint32_t count = 0u;
};

struct NptrHeader {
    uint32_t magic = kMagicNptr;
    uint16_t version = kNptrVersion;
    uint16_t headerBytes = kNptrHeaderBytes;
    uint32_t bodyBytes = 0u;
    uint32_t reserved = 0u;
    NptrSection sites{};
    NptrSection nodes{};
    NptrSection components{};
    NptrSection fields{};
    NptrSection refs{};
    NptrSection values{};
};

static_assert(sizeof(NptrHeader) == kNptrHeaderBytes);
static_assert(std::is_trivially_copyable_v<NptrHeader>);
static_assert(std::is_standard_layout_v<NptrHeader>);

struct NptrNode {
    EntityUUID uuid{};
    uint32_t siteStart = 0u;
    uint32_t siteCount = 0u;
    uint32_t parentIndex = UINT32_MAX;
    uint32_t siblingOrder = 0u;
    float affine[6]{1.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f};
    uint32_t flags = 0x3u; // bit 0: active, bit 1: visible
    uint32_t reserved = 0u;
};

static_assert(sizeof(NptrNode) == kNptrNodeBytes);
static_assert(std::is_trivially_copyable_v<NptrNode>);
static_assert(std::is_standard_layout_v<NptrNode>);

struct NptrComponent {
    uint32_t nodeIndex = 0u;
    uint32_t authorOrder = 0u;
    ComponentStableKey componentKey = 0u;
    TypeGUID typeGuid = 0u;
    uint32_t schemaVersion = 0u;
    uint32_t flags = 0x1u; // bit 0: enabled
    uint32_t fieldStart = 0u;
    uint32_t fieldCount = 0u;
};

static_assert(sizeof(NptrComponent) == kNptrComponentBytes);
static_assert(std::is_trivially_copyable_v<NptrComponent>);
static_assert(std::is_standard_layout_v<NptrComponent>);

struct NptrField {
    StableFieldId fieldId = 0u;
    PrefabFieldType valueType = PrefabFieldType::BoolU8;
    uint16_t reserved0 = 0u;
    uint32_t valueOffset = 0u;
    uint32_t valueBytes = 0u;
    uint32_t reserved1 = 0u;
};

static_assert(sizeof(NptrField) == kNptrFieldBytes);
static_assert(std::is_trivially_copyable_v<NptrField>);
static_assert(std::is_standard_layout_v<NptrField>);

struct NptrRef {
    PrefabRefDomain domain = PrefabRefDomain::Internal;
    uint32_t internalNodeIndex = UINT32_MAX;
    ComponentStableKey componentKey = 0u;
    EntityUUID externalUuid{};
};

static_assert(sizeof(NptrRef) == kNptrRefBytes);
static_assert(std::is_trivially_copyable_v<NptrRef>);
static_assert(std::is_standard_layout_v<NptrRef>);

[[nodiscard]] inline bool ValidateNptrBody(const uint8_t* body,
                                           size_t bodySize,
                                           uint16_t expectedBodyVersion,
                                           NptrHeader& outHeader,
                                           FirstError& outErr) noexcept {
    outHeader = NptrHeader{};
    outErr = FirstError{};

    if (body == nullptr || bodySize < kNptrHeaderBytes) {
        outErr = FirstError::Make(ContractError::IncompatibleContent, ErrorStage::PayloadDecode, 0u, UINT32_MAX, 0u);
        return false;
    }
    NptrHeader h{};
    h.magic = ReadLe32(body + 0u);
    h.version = ReadLe16(body + 4u);
    h.headerBytes = ReadLe16(body + 6u);
    h.bodyBytes = ReadLe32(body + 8u);
    h.reserved = ReadLe32(body + 12u);
    h.sites = {ReadLe32(body + 16u), ReadLe32(body + 20u)};
    h.nodes = {ReadLe32(body + 24u), ReadLe32(body + 28u)};
    h.components = {ReadLe32(body + 32u), ReadLe32(body + 36u)};
    h.fields = {ReadLe32(body + 40u), ReadLe32(body + 44u)};
    h.refs = {ReadLe32(body + 48u), ReadLe32(body + 52u)};
    h.values = {ReadLe32(body + 56u), ReadLe32(body + 60u)};

    if (h.magic != kMagicNptr || h.headerBytes != kNptrHeaderBytes || h.reserved != 0u) {
        outErr = FirstError::Make(ContractError::IncompatibleContent, ErrorStage::PayloadDecode, 0u, UINT32_MAX, 0u);
        return false;
    }
    if (h.version != kNptrVersion || (expectedBodyVersion != 0u && h.version != expectedBodyVersion)) {
        outErr = FirstError::Make(ContractError::VersionMismatch, ErrorStage::PayloadDecode, 0u, UINT32_MAX, 4u);
        return false;
    }
    if (h.bodyBytes != bodySize || h.nodes.count == 0u) {
        outErr = FirstError::Make(ContractError::IncompatibleContent, ErrorStage::PayloadDecode, 0u, UINT32_MAX, 8u);
        return false;
    }

    // Verify contiguous non-overlapping section layout starting at 64.
    const NptrSection secs[6] = {h.sites, h.nodes, h.components, h.fields, h.refs, h.values};
    const uint32_t strides[6] = {kNptrSiteBytes, kNptrNodeBytes, kNptrComponentBytes,
                                 kNptrFieldBytes, kNptrRefBytes, 1u};
    size_t cursor = kNptrHeaderBytes;
    for (size_t s = 0u; s < 6u; ++s) {
        if (secs[s].offset != cursor ||
            CheckStridedRange(bodySize, secs[s].offset, secs[s].count, strides[s]) != RangeCheckStatus::Ok) {
            outErr = FirstError::Make(ContractError::InvalidEncoding, ErrorStage::PayloadDecode, 0u,
                                      static_cast<uint32_t>(s), static_cast<uint32_t>(16u + s * 8u));
            return false;
        }
        cursor += static_cast<size_t>(secs[s].count) * strides[s];
    }
    if (cursor != bodySize) {
        outErr = FirstError::Make(ContractError::InvalidEncoding, ErrorStage::PayloadDecode, 0u, UINT32_MAX, 8u);
        return false;
    }

    // Validate nodes (root at 0 with parent UINT32_MAX, all others have parent < nodeIdx, finite affine, known flags).
    uint32_t siteCursor = 0u;
    for (uint32_t i = 0u; i < h.nodes.count; ++i) {
        const size_t off = h.nodes.offset + static_cast<size_t>(i) * kNptrNodeBytes;
        const EntityUUID id{ReadLe64(body + off), ReadLe64(body + off + 8u)};
        const uint32_t siteStart = ReadLe32(body + off + 16u);
        const uint32_t siteCount = ReadLe32(body + off + 20u);
        const uint32_t parentIdx = ReadLe32(body + off + 24u);
        const uint32_t flags = ReadLe32(body + off + 56u);
        const uint32_t reserved = ReadLe32(body + off + 60u);
        if (!id.IsValid() || reserved != 0u || (flags & ~0x3u) != 0u) {
            outErr = FirstError::Make(ContractError::InvalidEncoding, ErrorStage::PayloadDecode, 0u, i,
                                      static_cast<uint32_t>(off));
            return false;
        }
        if (siteStart != siteCursor || CheckIndexSpan(h.sites.count, siteStart, siteCount) != RangeCheckStatus::Ok) {
            outErr = FirstError::Make(ContractError::InvalidEncoding, ErrorStage::PayloadDecode, 0u, i,
                                      static_cast<uint32_t>(off + 16u));
            return false;
        }
        siteCursor += siteCount;
        if (i == 0u) {
            if (parentIdx != UINT32_MAX) {
                outErr = FirstError::Make(ContractError::InvalidEncoding, ErrorStage::PayloadDecode, 0u, i,
                                          static_cast<uint32_t>(off + 24u));
                return false;
            }
        } else if (parentIdx >= i) {
            // Reject forward parent index, self-parent, or extra root.
            outErr = FirstError::Make(ContractError::CyclicDependency, ErrorStage::PayloadDecode, 0u, i,
                                      static_cast<uint32_t>(off + 24u));
            return false;
        }
        for (uint32_t m = 0u; m < 6u; ++m) {
            if (!IsFiniteF32(ReadLeF32(body + off + 32u + m * 4u))) {
                outErr = FirstError::Make(ContractError::InvalidArgument, ErrorStage::PayloadDecode, 0u, i,
                                          static_cast<uint32_t>(off + 32u + m * 4u));
                return false;
            }
        }
    }
    if (siteCursor != h.sites.count) {
        outErr = FirstError::Make(ContractError::InvalidEncoding, ErrorStage::PayloadDecode, 0u, UINT32_MAX,
                                  h.sites.offset);
        return false;
    }

    // Validate components & field spans.
    uint32_t fieldCursor = 0u;
    for (uint32_t i = 0u; i < h.components.count; ++i) {
        const size_t off = h.components.offset + static_cast<size_t>(i) * kNptrComponentBytes;
        const uint32_t nodeIdx = ReadLe32(body + off + 0u);
        const uint64_t compKey = ReadLe64(body + off + 8u);
        const uint64_t typeGuid = ReadLe64(body + off + 16u);
        const uint32_t schema = ReadLe32(body + off + 24u);
        const uint32_t flags = ReadLe32(body + off + 28u);
        const uint32_t fStart = ReadLe32(body + off + 32u);
        const uint32_t fCount = ReadLe32(body + off + 36u);
        if (nodeIdx >= h.nodes.count || compKey == 0u || typeGuid == 0u || schema == 0u || (flags & ~0x1u) != 0u) {
            outErr = FirstError::Make(ContractError::InvalidEncoding, ErrorStage::PayloadDecode, 0u, i,
                                      static_cast<uint32_t>(off));
            return false;
        }
        if (fStart != fieldCursor || CheckIndexSpan(h.fields.count, fStart, fCount) != RangeCheckStatus::Ok) {
            outErr = FirstError::Make(ContractError::InvalidEncoding, ErrorStage::PayloadDecode, 0u, i,
                                      static_cast<uint32_t>(off + 32u));
            return false;
        }
        fieldCursor += fCount;
    }
    if (fieldCursor != h.fields.count) {
        outErr = FirstError::Make(ContractError::InvalidEncoding, ErrorStage::PayloadDecode, 0u, UINT32_MAX,
                                  h.fields.offset);
        return false;
    }

    // Validate fields & value pool consumption.
    uint32_t valueCursor = 0u;
    for (uint32_t i = 0u; i < h.fields.count; ++i) {
        const size_t off = h.fields.offset + static_cast<size_t>(i) * kNptrFieldBytes;
        const uint64_t fieldId = ReadLe64(body + off + 0u);
        const uint16_t valueType = ReadLe16(body + off + 8u);
        const uint16_t res0 = ReadLe16(body + off + 10u);
        const uint32_t valOff = ReadLe32(body + off + 12u);
        const uint32_t valLen = ReadLe32(body + off + 16u);
        const uint32_t res1 = ReadLe32(body + off + 20u);
        if (fieldId == 0u || res0 != 0u || res1 != 0u || valOff != valueCursor ||
            CheckByteRange(h.values.count, valOff, valLen) != RangeCheckStatus::Ok) {
            outErr = FirstError::Make(ContractError::InvalidEncoding, ErrorStage::PayloadDecode, 0u, i,
                                      static_cast<uint32_t>(off), 0u, fieldId);
            return false;
        }
        const uint8_t* vp = body + h.values.offset + valOff;
        switch (static_cast<PrefabFieldType>(valueType)) {
            case PrefabFieldType::BoolU8:
                if (valLen != 1u || (vp[0] != 0u && vp[0] != 1u)) {
                    outErr = FirstError::Make(ContractError::InvalidArgument, ErrorStage::PayloadDecode, 0u, i,
                                              h.values.offset + valOff, 0u, fieldId);
                    return false;
                }
                break;
            case PrefabFieldType::Int64:
                if (valLen != 8u) {
                    outErr = FirstError::Make(ContractError::InvalidEncoding, ErrorStage::PayloadDecode, 0u, i,
                                              static_cast<uint32_t>(off), 0u, fieldId);
                    return false;
                }
                break;
            case PrefabFieldType::Float64:
                if (valLen != 8u || !IsFiniteF64(ReadLeF64(vp))) {
                    outErr = FirstError::Make(ContractError::InvalidArgument, ErrorStage::PayloadDecode, 0u, i,
                                              h.values.offset + valOff, 0u, fieldId);
                    return false;
                }
                break;
            case PrefabFieldType::Utf8String:
                if (!IsValidUtf8(vp, valLen)) {
                    outErr = FirstError::Make(ContractError::InvalidEncoding, ErrorStage::PayloadDecode, 0u, i,
                                              h.values.offset + valOff, 0u, fieldId);
                    return false;
                }
                break;
            case PrefabFieldType::RgbaF32:
                if (valLen != 16u) {
                    outErr = FirstError::Make(ContractError::InvalidEncoding, ErrorStage::PayloadDecode, 0u, i,
                                              static_cast<uint32_t>(off), 0u, fieldId);
                    return false;
                }
                for (uint32_t c = 0u; c < 4u; ++c) {
                    if (!IsFiniteF32(ReadLeF32(vp + c * 4u))) {
                        outErr = FirstError::Make(ContractError::InvalidArgument, ErrorStage::PayloadDecode, 0u, i,
                                                  h.values.offset + valOff + c * 4u, 0u, fieldId);
                        return false;
                    }
                }
                break;
            case PrefabFieldType::RefIndex: {
                if (valLen != 4u || ReadLe32(vp) >= h.refs.count) {
                    outErr = FirstError::Make(ContractError::InvalidHandle, ErrorStage::PayloadDecode, 0u, i,
                                              h.values.offset + valOff, 0u, fieldId);
                    return false;
                }
                break;
            }
            case PrefabFieldType::AssetRef:
                if (valLen != 12u || ReadLe64(vp) == 0u) {
                    outErr = FirstError::Make(ContractError::InvalidArgument, ErrorStage::PayloadDecode, 0u, i,
                                              h.values.offset + valOff, 0u, fieldId);
                    return false;
                }
                break;
            default:
                outErr = FirstError::Make(ContractError::IncompatibleContent, ErrorStage::PayloadDecode, 0u, i,
                                          static_cast<uint32_t>(off + 8u), 0u, fieldId);
                return false;
        }
        valueCursor += valLen;
    }
    if (valueCursor != h.values.count) {
        outErr = FirstError::Make(ContractError::InvalidEncoding, ErrorStage::PayloadDecode, 0u, UINT32_MAX,
                                  h.values.offset);
        return false;
    }

    // Validate references table.
    for (uint32_t i = 0u; i < h.refs.count; ++i) {
        const size_t off = h.refs.offset + static_cast<size_t>(i) * kNptrRefBytes;
        const uint32_t dom = ReadLe32(body + off + 0u);
        const uint32_t internalIdx = ReadLe32(body + off + 4u);
        const EntityUUID extId{ReadLe64(body + off + 16u), ReadLe64(body + off + 24u)};
        if (dom == static_cast<uint32_t>(PrefabRefDomain::Internal)) {
            if (internalIdx >= h.nodes.count || extId.IsValid()) {
                outErr = FirstError::Make(ContractError::InvalidHandle, ErrorStage::PayloadDecode, 0u, i,
                                          static_cast<uint32_t>(off));
                return false;
            }
        } else if (dom == static_cast<uint32_t>(PrefabRefDomain::ExternalScene)) {
            if (internalIdx != UINT32_MAX || !extId.IsValid()) {
                outErr = FirstError::Make(ContractError::InvalidHandle, ErrorStage::PayloadDecode, 0u, i,
                                          static_cast<uint32_t>(off));
                return false;
            }
        } else {
            outErr = FirstError::Make(ContractError::IncompatibleContent, ErrorStage::PayloadDecode, 0u, i,
                                      static_cast<uint32_t>(off));
            return false;
        }
    }

    outHeader = h;
    return true;
}

// ============================================================================
// Atlas NAT2 & SpriteMap NSM1 v1 Wire Contracts (sprite.md §2.1, §2.2)
// ============================================================================

inline constexpr uint32_t kNat2HeaderBytes = 20u;
inline constexpr uint32_t kNat2PageBytes = 16u;
inline constexpr uint32_t kNat2EntryBytes = 20u;
inline constexpr uint32_t kNat2MaxPages = 64u;
inline constexpr uint32_t kNat2MaxEntries = 4096u;
inline constexpr uint16_t kNat2MinPageDim = 3u;
inline constexpr uint16_t kNat2MaxPageDim = 4096u;

inline constexpr uint16_t kNsm1Version = 1u;
inline constexpr uint32_t kNsm1HeaderBytes = 64u;
inline constexpr uint32_t kNsm1RowBytes = 80u;
inline constexpr uint32_t kNsm1MaxRows = 4096u;
inline constexpr uint32_t kNsm1FlagRotated90Cw = 0x1u;
inline constexpr uint32_t kNsm1FlagFullyTransparent = 0x2u;

struct Nat2Header {
    uint32_t magic = kMagicNat2;
    uint32_t flags = 0u; // bit 0: premultiplied, bit 1: extruded
    uint32_t pageCount = 0u;
    uint32_t entryCount = 0u;
    uint32_t reserved = 0u;
};

static_assert(sizeof(Nat2Header) == kNat2HeaderBytes);
static_assert(std::is_trivially_copyable_v<Nat2Header>);
static_assert(std::is_standard_layout_v<Nat2Header>);

struct Nsm1Header {
    uint32_t magic = kMagicNsm1;
    uint16_t version = kNsm1Version;
    uint16_t rowBytes = static_cast<uint16_t>(kNsm1RowBytes);
    uint32_t variant = 0u;
    uint32_t rowCount = 0u;
    AssetGUID atlasGuid{};
    Sha256Digest nat2Sha256{};
    uint32_t contourBytes = 0u;
    uint32_t reserved = 0u;
};

static_assert(sizeof(Nsm1Header) == kNsm1HeaderBytes);
static_assert(std::is_trivially_copyable_v<Nsm1Header>);
static_assert(std::is_standard_layout_v<Nsm1Header>);

[[nodiscard]] inline bool ValidateNat2Payload(const uint8_t* data,
                                              size_t size,
                                              Nat2Header& outHeader,
                                              FirstError& outErr) noexcept {
    outHeader = Nat2Header{};
    outErr = FirstError{};

    if (data == nullptr || size < kNat2HeaderBytes) {
        outErr = FirstError::Make(ContractError::IncompatibleContent, ErrorStage::PayloadDecode, 0u, UINT32_MAX, 0u);
        return false;
    }
    Nat2Header h{};
    h.magic = ReadLe32(data + 0u);
    h.flags = ReadLe32(data + 4u);
    h.pageCount = ReadLe32(data + 8u);
    h.entryCount = ReadLe32(data + 12u);
    h.reserved = ReadLe32(data + 16u);
    if (h.magic != kMagicNat2 || (h.flags & ~0x3u) != 0u || h.reserved != 0u || h.pageCount == 0u ||
        h.pageCount > kNat2MaxPages || h.entryCount == 0u || h.entryCount > kNat2MaxEntries) {
        outErr = FirstError::Make(ContractError::IncompatibleContent, ErrorStage::PayloadDecode, 0u, UINT32_MAX, 0u);
        return false;
    }

    const size_t pagesOff = kNat2HeaderBytes;
    if (CheckStridedRange(size, pagesOff, h.pageCount, kNat2PageBytes) != RangeCheckStatus::Ok) {
        outErr = FirstError::Make(ContractError::InvalidEncoding, ErrorStage::PayloadDecode, 0u, UINT32_MAX, 8u);
        return false;
    }
    const size_t entriesOff = pagesOff + static_cast<size_t>(h.pageCount) * kNat2PageBytes;
    if (CheckStridedRange(size, entriesOff, h.entryCount, kNat2EntryBytes) != RangeCheckStatus::Ok) {
        outErr = FirstError::Make(ContractError::InvalidEncoding, ErrorStage::PayloadDecode, 0u, UINT32_MAX, 12u);
        return false;
    }
    const size_t pixelsStart = entriesOff + static_cast<size_t>(h.entryCount) * kNat2EntryBytes;

    // Validate pages & contiguous pixel placement.
    uint16_t pageW[kNat2MaxPages]{};
    uint16_t pageH[kNat2MaxPages]{};
    size_t pixelCursor = pixelsStart;
    for (uint32_t p = 0u; p < h.pageCount; ++p) {
        const size_t off = pagesOff + static_cast<size_t>(p) * kNat2PageBytes;
        const uint16_t w = ReadLe16(data + off + 0u);
        const uint16_t ht = ReadLe16(data + off + 2u);
        const uint32_t pixOff = ReadLe32(data + off + 4u);
        const uint32_t pixBytes = ReadLe32(data + off + 8u);
        const uint32_t res = ReadLe32(data + off + 12u);
        if (w < kNat2MinPageDim || w > kNat2MaxPageDim || ht < kNat2MinPageDim || ht > kNat2MaxPageDim || res != 0u) {
            outErr = FirstError::Make(ContractError::InvalidArgument, ErrorStage::PayloadDecode, 0u, p,
                                      static_cast<uint32_t>(off));
            return false;
        }
        const uint64_t expectedPixBytes = static_cast<uint64_t>(w) * static_cast<uint64_t>(ht) * 4u;
        if (pixBytes != expectedPixBytes || pixOff != pixelCursor ||
            CheckByteRange(size, pixOff, pixBytes) != RangeCheckStatus::Ok) {
            outErr = FirstError::Make(ContractError::InvalidEncoding, ErrorStage::PayloadDecode, 0u, p,
                                      static_cast<uint32_t>(off + 4u));
            return false;
        }
        pageW[p] = w;
        pageH[p] = ht;
        pixelCursor += pixBytes;
    }
    if (pixelCursor != size) {
        outErr = FirstError::Make(ContractError::InvalidEncoding, ErrorStage::PayloadDecode, 0u, UINT32_MAX,
                                  static_cast<uint32_t>(pixelCursor));
        return false;
    }

    // Validate entries: non-zero strictly ascending GUID, valid pageIndex, 1px margin around content rect.
    uint64_t prevGuid = 0u;
    for (uint32_t i = 0u; i < h.entryCount; ++i) {
        const size_t off = entriesOff + static_cast<size_t>(i) * kNat2EntryBytes;
        const uint64_t guid = ReadLe64(data + off + 0u);
        const uint16_t x = ReadLe16(data + off + 8u);
        const uint16_t y = ReadLe16(data + off + 10u);
        const uint16_t w = ReadLe16(data + off + 12u);
        const uint16_t ht = ReadLe16(data + off + 14u);
        const uint16_t pageIdx = ReadLe16(data + off + 16u);
        const uint16_t res = ReadLe16(data + off + 18u);
        if (guid == 0u || res != 0u) {
            outErr = FirstError::Make(ContractError::InvalidArgument, ErrorStage::PayloadDecode, 0u, i,
                                      static_cast<uint32_t>(off), guid);
            return false;
        }
        if (i > 0u && guid <= prevGuid) {
            outErr = FirstError::Make(ContractError::DuplicateKey, ErrorStage::PayloadDecode, 0u, i,
                                      static_cast<uint32_t>(off), guid);
            return false;
        }
        prevGuid = guid;
        if (pageIdx >= h.pageCount || w == 0u || ht == 0u) {
            outErr = FirstError::Make(ContractError::InvalidArgument, ErrorStage::PayloadDecode, 0u, i,
                                      static_cast<uint32_t>(off + 16u), guid);
            return false;
        }
        if (x < 1u || y < 1u || static_cast<uint32_t>(x) + w + 1u > pageW[pageIdx] ||
            static_cast<uint32_t>(y) + ht + 1u > pageH[pageIdx]) {
            outErr = FirstError::Make(ContractError::InvalidArgument, ErrorStage::PayloadDecode, 0u, i,
                                      static_cast<uint32_t>(off + 8u), guid);
            return false;
        }
    }

    outHeader = h;
    return true;
}

[[nodiscard]] inline bool ValidateNsm1Body(const uint8_t* body,
                                           size_t bodySize,
                                           uint16_t expectedBodyVersion,
                                           Nsm1Header& outHeader,
                                           FirstError& outErr) noexcept {
    outHeader = Nsm1Header{};
    outErr = FirstError{};
    if (body == nullptr || bodySize < kNsm1HeaderBytes) {
        outErr = FirstError::Make(ContractError::IncompatibleContent, ErrorStage::PayloadDecode, 0u, UINT32_MAX, 0u);
        return false;
    }
    Nsm1Header h{};
    h.magic = ReadLe32(body + 0u);
    h.version = ReadLe16(body + 4u);
    h.rowBytes = ReadLe16(body + 6u);
    h.variant = ReadLe32(body + 8u);
    h.rowCount = ReadLe32(body + 12u);
    h.atlasGuid = AssetGUID{ReadLe64(body + 16u)};
    memcpy(h.nat2Sha256.bytes, body + 24u, kSha256Bytes);
    h.contourBytes = ReadLe32(body + 56u);
    h.reserved = ReadLe32(body + 60u);

    if (h.magic != kMagicNsm1 || h.rowBytes != kNsm1RowBytes || h.reserved != 0u) {
        outErr = FirstError::Make(ContractError::IncompatibleContent, ErrorStage::PayloadDecode, 0u, UINT32_MAX, 0u);
        return false;
    }
    if (h.version != kNsm1Version || (expectedBodyVersion != 0u && h.version != expectedBodyVersion)) {
        outErr = FirstError::Make(ContractError::VersionMismatch, ErrorStage::PayloadDecode, 0u, UINT32_MAX, 4u);
        return false;
    }
    if (h.rowCount == 0u || h.rowCount > kNsm1MaxRows) {
        outErr = FirstError::Make(ContractError::OutOfCapacity, ErrorStage::PayloadDecode, 0u, UINT32_MAX, 12u, 0u, 0u,
                                  h.rowCount, kNsm1MaxRows);
        return false;
    }
    if (CheckStridedRange(bodySize, kNsm1HeaderBytes, h.rowCount, kNsm1RowBytes) != RangeCheckStatus::Ok) {
        outErr = FirstError::Make(ContractError::InvalidEncoding, ErrorStage::PayloadDecode, 0u, UINT32_MAX, 12u);
        return false;
    }
    const size_t contourOff = kNsm1HeaderBytes + static_cast<size_t>(h.rowCount) * kNsm1RowBytes;
    if (CheckByteRange(bodySize, contourOff, h.contourBytes) != RangeCheckStatus::Ok ||
        contourOff + h.contourBytes != bodySize) {
        outErr = FirstError::Make(ContractError::InvalidEncoding, ErrorStage::PayloadDecode, 0u, UINT32_MAX, 56u);
        return false;
    }

    uint64_t prevGuid = 0u;
    bool anyOpaque = false;
    for (uint32_t i = 0u; i < h.rowCount; ++i) {
        const size_t off = kNsm1HeaderBytes + static_cast<size_t>(i) * kNsm1RowBytes;
        const uint64_t spriteGuid = ReadLe64(body + off + 0u);
        const uint64_t srcGuid = ReadLe64(body + off + 8u);
        const uint16_t srcW = ReadLe16(body + off + 20u);
        const uint16_t srcH = ReadLe16(body + off + 22u);
        const uint16_t cropX = ReadLe16(body + off + 24u);
        const uint16_t cropY = ReadLe16(body + off + 26u);
        const uint16_t cropW = ReadLe16(body + off + 28u);
        const uint16_t cropH = ReadLe16(body + off + 30u);
        const float ppu = ReadLeF32(body + off + 32u);
        const float pivotX = ReadLeF32(body + off + 36u);
        const float pivotY = ReadLeF32(body + off + 40u);
        const uint16_t bL = ReadLe16(body + off + 44u);
        const uint16_t bT = ReadLe16(body + off + 46u);
        const uint16_t bR = ReadLe16(body + off + 48u);
        const uint16_t bB = ReadLe16(body + off + 50u);
        const uint32_t flags = ReadLe32(body + off + 52u);
        const uint32_t scaleNum = ReadLe32(body + off + 56u);
        const uint32_t scaleDen = ReadLe32(body + off + 60u);
        const uint32_t cOff = ReadLe32(body + off + 64u);
        const uint32_t vCount = ReadLe32(body + off + 68u);
        const uint32_t iCount = ReadLe32(body + off + 72u);
        const uint32_t res = ReadLe32(body + off + 76u);

        if (spriteGuid == 0u || srcGuid == 0u || res != 0u ||
            (flags & ~(kNsm1FlagRotated90Cw | kNsm1FlagFullyTransparent)) != 0u) {
            outErr = FirstError::Make(ContractError::InvalidArgument, ErrorStage::PayloadDecode, 0u, i,
                                      static_cast<uint32_t>(off), spriteGuid);
            return false;
        }
        if (i > 0u && spriteGuid <= prevGuid) {
            outErr = FirstError::Make(ContractError::DuplicateKey, ErrorStage::PayloadDecode, 0u, i,
                                      static_cast<uint32_t>(off), spriteGuid);
            return false;
        }
        prevGuid = spriteGuid;

        if (srcW == 0u || srcH == 0u || !IsFiniteF32(ppu) || ppu <= 0.0f || !IsFiniteF32(pivotX) ||
            !IsFiniteF32(pivotY) || static_cast<uint32_t>(bL) + bR > srcW || static_cast<uint32_t>(bT) + bB > srcH ||
            scaleNum == 0u || scaleDen == 0u) {
            outErr = FirstError::Make(ContractError::InvalidArgument, ErrorStage::PayloadDecode, 0u, i,
                                      static_cast<uint32_t>(off + 20u), spriteGuid);
            return false;
        }
        const bool transparent = (flags & kNsm1FlagFullyTransparent) != 0u;
        if (transparent) {
            if (cropX != 0u || cropY != 0u || cropW != 0u || cropH != 0u || (flags & kNsm1FlagRotated90Cw) != 0u ||
                cOff != 0u || vCount != 0u || iCount != 0u) {
                outErr = FirstError::Make(ContractError::InvalidArgument, ErrorStage::PayloadDecode, 0u, i,
                                          static_cast<uint32_t>(off + 24u), spriteGuid);
                return false;
            }
        } else {
            anyOpaque = true;
            if (cropW == 0u || cropH == 0u || static_cast<uint32_t>(cropX) + cropW > srcW ||
                static_cast<uint32_t>(cropY) + cropH > srcH) {
                outErr = FirstError::Make(ContractError::InvalidArgument, ErrorStage::PayloadDecode, 0u, i,
                                          static_cast<uint32_t>(off + 24u), spriteGuid);
                return false;
            }
            if (vCount != 0u || iCount != 0u) {
                if (vCount < 3u || iCount < 3u || (iCount % 3u) != 0u) {
                    outErr = FirstError::Make(ContractError::InvalidEncoding, ErrorStage::PayloadDecode, 0u, i,
                                              static_cast<uint32_t>(off + 64u), spriteGuid);
                    return false;
                }
                uint64_t vertBytes = 0u;
                uint64_t idxBytes = 0u;
                uint64_t totalContour = 0u;
                // Compare in 64-bit before narrowing so 32-bit size_t (wasm32) cannot truncate totalContour.
                if (!CheckedMulU64(vCount, 8u, vertBytes) || !CheckedMulU64(iCount, 4u, idxBytes) ||
                    !CheckedAddU64(vertBytes, idxBytes, totalContour) || cOff > h.contourBytes ||
                    totalContour > static_cast<uint64_t>(h.contourBytes - cOff)) {
                    outErr = FirstError::Make(ContractError::InvalidEncoding, ErrorStage::PayloadDecode, 0u, i,
                                              static_cast<uint32_t>(off + 64u), spriteGuid);
                    return false;
                }
            }
        }
    }

    if (anyOpaque) {
        if (!h.atlasGuid.IsValid() || h.nat2Sha256.IsZero()) {
            outErr = FirstError::Make(ContractError::MissingDependency, ErrorStage::PayloadDecode, 0u, UINT32_MAX, 16u);
            return false;
        }
    } else {
        if (h.atlasGuid.IsValid() || !h.nat2Sha256.IsZero()) {
            outErr =
                FirstError::Make(ContractError::IncompatibleContent, ErrorStage::PayloadDecode, 0u, UINT32_MAX, 16u);
            return false;
        }
    }

    outHeader = h;
    return true;
}

// ============================================================================
// Effect NEF1 v1 Wire Contract & Structural/Semantic Validator (effect-cook.md)
// ============================================================================

inline constexpr uint16_t kNef1Version = 1u;
inline constexpr uint16_t kNef1HeaderBytes = 144u;
inline constexpr uint16_t kNef1SourceSchema = 2u;

inline constexpr uint32_t kNef1GroupBytes = 24u;
inline constexpr uint32_t kNef1NodeBytes = 80u;
inline constexpr uint32_t kNef1BurstBytes = 16u;
inline constexpr uint32_t kNef1DeathEdgeBytes = 16u;
inline constexpr uint32_t kNef1AlphaKeyBytes = 8u;
inline constexpr uint32_t kNef1OutputBytes = 32u;
inline constexpr uint32_t kNef1HistoryBytes = 24u;
inline constexpr uint32_t kNef1DepBytes = 16u;
inline constexpr uint32_t kNef1VariantBytes = 40u;

inline constexpr uint32_t kNef1MaxNodes = 16u;
inline constexpr uint32_t kNef1MaxBurstsPerNode = 8u;
inline constexpr uint32_t kNef1MaxOutputsPerNode = 4u;
inline constexpr uint32_t kNef1MaxAlphaKeysPerNode = 8u;
inline constexpr uint32_t kNef1MaxCascadeDepth = 2u;
inline constexpr uint32_t kNef1MaxParentEventsPerStep = 64u;

enum class VfxQualityTier : uint8_t { High = 0u, Medium = 1u, Low = 2u, Minimal = 3u };
enum class VfxClockMode : uint8_t { Visual = 0u, UiUnscaled = 1u };
enum class VfxExecutionMode : uint8_t { CpuOnly = 0u, Auto = 1u, ForceGpu = 2u };
enum class VfxRecoveryPolicy : uint8_t { None = 0u, Continuous = 1u, Restartable = 2u };
enum class VfxSpace : uint8_t { World = 0u, Local = 1u };
enum class VfxOutputKind : uint8_t { Quad = 0u, Trail = 1u };

inline constexpr uint8_t kVfxPathCpu = 0x1u;
inline constexpr uint8_t kVfxPathVertexAnalytic = 0x2u;
inline constexpr uint8_t kVfxPathCompute = 0x4u;
inline constexpr uint8_t kVfxPathAllMask = kVfxPathCpu | kVfxPathVertexAnalytic | kVfxPathCompute;

inline constexpr uint32_t kVfxFeatureAlphaCurve = 0x1u;
inline constexpr uint32_t kVfxFeatureSpeedLimit = 0x2u;
inline constexpr uint32_t kVfxFeatureDeathInherit = 0x4u;
inline constexpr uint32_t kVfxFeatureTrailHistory = 0x8u;
inline constexpr uint32_t kVfxFeatureAllMask = 0xFu;

inline constexpr uint32_t kVfxNeedBirthIdentityTime = 0x1u;
inline constexpr uint32_t kVfxNeedMotionInitial = 0x2u;
inline constexpr uint32_t kVfxNeedParentDeathSnapshot = 0x4u;
inline constexpr uint32_t kVfxNeedTrailHistory = 0x8u;

struct Nef1Section {
    uint32_t offset = 0u;
    uint32_t count = 0u;
};

struct Nef1Header {
    uint32_t magic = kMagicNef1;
    uint16_t bodyVersion = kNef1Version;
    uint16_t headerBytes = kNef1HeaderBytes;
    uint32_t bodyBytes = 0u;
    uint16_t sourceSchema = kNef1SourceSchema;
    VfxQualityTier qualityTier = VfxQualityTier::High;
    VfxClockMode clockMode = VfxClockMode::Visual;
    AssetGUID assetGuid{};
    uint64_t defaultSeed = 0u;
    uint32_t variant = 0u;
    uint16_t stepHz = 0u;
    VfxExecutionMode mode = VfxExecutionMode::Auto;
    VfxRecoveryPolicy recovery = VfxRecoveryPolicy::Continuous;
    uint32_t featureBits = 0u;
    uint32_t maxAliveSlots = 0u;
    uint32_t maxHistoryPoints = 0u;
    uint32_t maxParentEventsPerStep = 0u;
    uint32_t maxCascadeBirthsPerStep = 0u;
    uint32_t reserved0 = 0u;
    Nef1Section groups{};     // G (offset 64)
    Nef1Section nodes{};      // N (offset 72)
    Nef1Section bursts{};     // B (offset 80)
    Nef1Section deathEdges{}; // E (offset 88)
    Nef1Section alphaKeys{};  // K (offset 96)
    Nef1Section outputs{};    // O (offset 104)
    Nef1Section histories{};  // H (offset 112)
    Nef1Section deps{};       // D (offset 120)
    Nef1Section variants{};   // V (offset 128; count at offset 132)
    uint32_t reserved1 = 0u;
    uint32_t reserved2 = 0u;
};

static_assert(sizeof(Nef1Header) == kNef1HeaderBytes);
static_assert(offsetof(Nef1Header, variants) == 128u);
static_assert(std::is_trivially_copyable_v<Nef1Header>);
static_assert(std::is_standard_layout_v<Nef1Header>);

[[nodiscard]] inline bool ValidateNef1Body(const uint8_t* body,
                                           size_t bodySize,
                                           uint16_t expectedBodyVersion,
                                           Nef1Header& outHeader,
                                           FirstError& outErr) noexcept {
    outHeader = Nef1Header{};
    outErr = FirstError{};

    if (body == nullptr || bodySize < kNef1HeaderBytes) {
        outErr = FirstError::Make(ContractError::IncompatibleContent, ErrorStage::PayloadDecode, 0u, UINT32_MAX, 0u);
        return false;
    }

    Nef1Header h{};
    h.magic = ReadLe32(body + 0u);
    h.bodyVersion = ReadLe16(body + 4u);
    h.headerBytes = ReadLe16(body + 6u);
    h.bodyBytes = ReadLe32(body + 8u);
    h.sourceSchema = ReadLe16(body + 12u);
    h.qualityTier = static_cast<VfxQualityTier>(body[14u]);
    h.clockMode = static_cast<VfxClockMode>(body[15u]);
    h.assetGuid = AssetGUID{ReadLe64(body + 16u)};
    h.defaultSeed = ReadLe64(body + 24u);
    h.variant = ReadLe32(body + 32u);
    h.stepHz = ReadLe16(body + 36u);
    h.mode = static_cast<VfxExecutionMode>(body[38u]);
    h.recovery = static_cast<VfxRecoveryPolicy>(body[39u]);
    h.featureBits = ReadLe32(body + 40u);
    h.maxAliveSlots = ReadLe32(body + 44u);
    h.maxHistoryPoints = ReadLe32(body + 48u);
    h.maxParentEventsPerStep = ReadLe32(body + 52u);
    h.maxCascadeBirthsPerStep = ReadLe32(body + 56u);
    h.reserved0 = ReadLe32(body + 60u);
    h.groups = {ReadLe32(body + 64u), ReadLe32(body + 68u)};
    h.nodes = {ReadLe32(body + 72u), ReadLe32(body + 76u)};
    h.bursts = {ReadLe32(body + 80u), ReadLe32(body + 84u)};
    h.deathEdges = {ReadLe32(body + 88u), ReadLe32(body + 92u)};
    h.alphaKeys = {ReadLe32(body + 96u), ReadLe32(body + 100u)};
    h.outputs = {ReadLe32(body + 104u), ReadLe32(body + 108u)};
    h.histories = {ReadLe32(body + 112u), ReadLe32(body + 116u)};
    h.deps = {ReadLe32(body + 120u), ReadLe32(body + 124u)};
    h.variants = {ReadLe32(body + 128u), ReadLe32(body + 132u)};
    h.reserved1 = ReadLe32(body + 136u);
    h.reserved2 = ReadLe32(body + 140u);

    if (h.magic != kMagicNef1 || h.headerBytes != kNef1HeaderBytes || h.reserved0 != 0u || h.reserved1 != 0u ||
        h.reserved2 != 0u) {
        outErr = FirstError::Make(ContractError::IncompatibleContent, ErrorStage::PayloadDecode, 0u, UINT32_MAX, 0u,
                                  h.assetGuid.value);
        return false;
    }
    if (h.bodyVersion != kNef1Version || h.sourceSchema != kNef1SourceSchema ||
        (expectedBodyVersion != 0u && h.bodyVersion != expectedBodyVersion)) {
        outErr = FirstError::Make(ContractError::VersionMismatch, ErrorStage::PayloadDecode, 0u, UINT32_MAX, 4u,
                                  h.assetGuid.value);
        return false;
    }
    if (h.bodyBytes != bodySize || !h.assetGuid.IsValid() || h.stepHz == 0u ||
        static_cast<uint8_t>(h.qualityTier) > 3u || static_cast<uint8_t>(h.clockMode) > 1u ||
        static_cast<uint8_t>(h.mode) > 2u || static_cast<uint8_t>(h.recovery) > 2u ||
        (h.featureBits & ~kVfxFeatureAllMask) != 0u || h.maxParentEventsPerStep > kNef1MaxParentEventsPerStep) {
        outErr = FirstError::Make(ContractError::InvalidArgument, ErrorStage::PayloadDecode, 0u, UINT32_MAX, 8u,
                                  h.assetGuid.value);
        return false;
    }

    // Count bounds (effect-cook.md §3.3).
    const uint32_t n = h.nodes.count;
    if (n == 0u || n > kNef1MaxNodes || h.groups.count == 0u || h.groups.count > n ||
        h.bursts.count > kNef1MaxBurstsPerNode * n || h.deathEdges.count > n ||
        h.alphaKeys.count > kNef1MaxAlphaKeysPerNode * n || h.outputs.count < n ||
        h.outputs.count > kNef1MaxOutputsPerNode * n || h.histories.count > h.outputs.count ||
        h.deps.count > 2u * h.outputs.count || h.variants.count < h.outputs.count ||
        h.variants.count > 3u * h.outputs.count) {
        outErr = FirstError::Make(ContractError::OutOfCapacity, ErrorStage::PayloadDecode, 0u, UINT32_MAX, 64u,
                                  h.assetGuid.value);
        return false;
    }

    // Verify all 9 sections tightly packed from offset 144 to bodySize.
    const Nef1Section secs[9] = {h.groups,  h.nodes,     h.bursts, h.deathEdges, h.alphaKeys,
                                 h.outputs, h.histories, h.deps,   h.variants};
    const uint32_t strides[9] = {kNef1GroupBytes,  kNef1NodeBytes,    kNef1BurstBytes,
                                 kNef1DeathEdgeBytes, kNef1AlphaKeyBytes, kNef1OutputBytes,
                                 kNef1HistoryBytes, kNef1DepBytes,     kNef1VariantBytes};
    size_t cursor = kNef1HeaderBytes;
    for (size_t s = 0u; s < 9u; ++s) {
        if (secs[s].offset != cursor ||
            CheckStridedRange(bodySize, secs[s].offset, secs[s].count, strides[s]) != RangeCheckStatus::Ok) {
            outErr = FirstError::Make(ContractError::InvalidEncoding, ErrorStage::PayloadDecode, 0u,
                                      static_cast<uint32_t>(s), static_cast<uint32_t>(64u + s * 8u), h.assetGuid.value);
            return false;
        }
        cursor += static_cast<size_t>(secs[s].count) * strides[s];
    }
    if (cursor != bodySize) {
        outErr = FirstError::Make(ContractError::InvalidEncoding, ErrorStage::PayloadDecode, 0u, UINT32_MAX, 8u,
                                  h.assetGuid.value);
        return false;
    }

    // Validate D (dependencies): strictly ascending by (guid, variant), valid kind, reserved=0.
    AssetKey prevDep{};
    for (uint32_t d = 0u; d < h.deps.count; ++d) {
        const size_t off = h.deps.offset + static_cast<size_t>(d) * kNef1DepBytes;
        const AssetGUID dg{ReadLe64(body + off + 0u)};
        const uint32_t dv = ReadLe32(body + off + 8u);
        const uint16_t dk = ReadLe16(body + off + 12u);
        const uint16_t dres = ReadLe16(body + off + 14u);
        if (!dg.IsValid() || !IsValidCatalogKind(dk) || dres != 0u) {
            outErr = FirstError::Make(ContractError::InvalidArgument, ErrorStage::PayloadDecode, 0u, d,
                                      static_cast<uint32_t>(off), h.assetGuid.value);
            return false;
        }
        const AssetKey cur{dg, dv, 0u};
        if (d > 0u && !prevDep.Before(cur)) {
            outErr = FirstError::Make(ContractError::DuplicateKey, ErrorStage::PayloadDecode, 0u, d,
                                      static_cast<uint32_t>(off), h.assetGuid.value);
            return false;
        }
        prevDep = cur;
    }

    // Validate nodes (N), segments B/E/K/O, and collect group memberships & semantic constraints.
    uint32_t emitterIds[kNef1MaxNodes]{};
    uint16_t nodeGroup[kNef1MaxNodes]{};
    uint32_t nodeMaxParticles[kNef1MaxNodes]{};
    uint8_t nodeFeatures[kNef1MaxNodes]{};
    uint32_t nodeNeeds[kNef1MaxNodes]{};
    uint16_t groupMemberMask[kNef1MaxNodes]{};
    uint32_t groupMinEmitter[kNef1MaxNodes]{};
    uint8_t groupComputedSemantic[kNef1MaxNodes]{};
    uint8_t groupComputedPackaged[kNef1MaxNodes]{};
    uint32_t groupAliveSum[kNef1MaxNodes]{};
    for (uint32_t g = 0u; g < h.groups.count; ++g) {
        groupMinEmitter[g] = UINT32_MAX;
        groupComputedSemantic[g] = kVfxPathAllMask;
        groupComputedPackaged[g] = kVfxPathAllMask;
        groupAliveSum[g] = 0u;
    }

    uint32_t bCursor = 0u;
    uint32_t eCursor = 0u;
    uint32_t kCursor = 0u;
    uint32_t oCursor = 0u;
    uint32_t hCursor = 0u;
    uint32_t vCursor = 0u;
    uint32_t unionFeatures = 0u;
    uint32_t sumAlive = 0u;

    for (uint32_t i = 0u; i < n; ++i) {
        const size_t off = h.nodes.offset + static_cast<size_t>(i) * kNef1NodeBytes;
        const uint32_t emitterId = ReadLe32(body + off + 0u);
        const uint16_t grpRow = ReadLe16(body + off + 4u);
        const uint8_t space = body[off + 6u];
        const uint8_t feat = body[off + 7u];
        const uint32_t maxP = ReadLe32(body + off + 8u);
        const uint32_t needs = ReadLe32(body + off + 12u);
        const uint64_t lifeNs = ReadLe64(body + off + 16u);
        const float sizeX = ReadLeF32(body + off + 24u);
        const float sizeY = ReadLeF32(body + off + 28u);
        const float velX = ReadLeF32(body + off + 32u);
        const float velY = ReadLeF32(body + off + 36u);
        const float angVel = ReadLeF32(body + off + 40u);
        const float speedLimit = ReadLeF32(body + off + 44u);
        const uint32_t bStart = ReadLe32(body + off + 48u);
        const uint32_t bCount = ReadLe32(body + off + 52u);
        const uint32_t eStart = ReadLe32(body + off + 56u);
        const uint32_t eCount = ReadLe32(body + off + 60u);
        const uint32_t kStart = ReadLe32(body + off + 64u);
        const uint32_t kCount = ReadLe32(body + off + 68u);
        const uint32_t oStart = ReadLe32(body + off + 72u);
        const uint32_t oCount = ReadLe32(body + off + 76u);

        if (emitterId == 0u || grpRow >= h.groups.count || space > 1u || (feat & ~kVfxFeatureAllMask) != 0u ||
            maxP == 0u || lifeNs == 0u || !IsFiniteF32(sizeX) || !IsFiniteF32(sizeY) || sizeX <= 0.0f ||
            sizeY <= 0.0f || !IsFiniteF32(velX) || !IsFiniteF32(velY) || !IsFiniteF32(angVel) ||
            !IsFiniteF32(speedLimit) || speedLimit < 0.0f) {
            outErr = FirstError::Make(ContractError::InvalidArgument, ErrorStage::PayloadDecode, 0u, i,
                                      static_cast<uint32_t>(off), h.assetGuid.value, emitterId);
            return false;
        }
        // Check duplicate emitterId.
        for (uint32_t j = 0u; j < i; ++j) {
            if (emitterIds[j] == emitterId) {
                outErr = FirstError::Make(ContractError::DuplicateKey, ErrorStage::SemanticValidate, 0u, i,
                                          static_cast<uint32_t>(off), h.assetGuid.value, emitterId);
                return false;
            }
        }
        emitterIds[i] = emitterId;
        nodeGroup[i] = grpRow;
        nodeMaxParticles[i] = maxP;
        nodeFeatures[i] = feat;
        nodeNeeds[i] = needs;
        if (!CheckedAddU32(sumAlive, maxP, sumAlive) ||
            !CheckedAddU32(groupAliveSum[grpRow], maxP, groupAliveSum[grpRow])) {
            outErr = FirstError::Make(ContractError::SizeOverflow, ErrorStage::SemanticValidate, 0u, i,
                                      static_cast<uint32_t>(off + 8u), h.assetGuid.value, emitterId);
            return false;
        }
        unionFeatures |= feat;
        groupMemberMask[grpRow] = static_cast<uint16_t>(groupMemberMask[grpRow] | (1u << i));
        if (emitterId < groupMinEmitter[grpRow]) {
            groupMinEmitter[grpRow] = emitterId;
        }

        // Bursts XOR DeathEdge (effect-cook.md §3.4).
        const bool hasBursts = bCount > 0u;
        const bool hasDeath = eCount > 0u;
        if (hasBursts == hasDeath || bCount > kNef1MaxBurstsPerNode || eCount > 1u || oCount == 0u ||
            oCount > kNef1MaxOutputsPerNode || (kCount != 0u && (kCount < 2u || kCount > kNef1MaxAlphaKeysPerNode))) {
            outErr = FirstError::Make(ContractError::InvalidArgument, ErrorStage::SemanticValidate, 0u, i,
                                      static_cast<uint32_t>(off + 48u), h.assetGuid.value, emitterId);
            return false;
        }
        if (bStart != bCursor || CheckIndexSpan(h.bursts.count, bStart, bCount) != RangeCheckStatus::Ok ||
            eStart != eCursor || CheckIndexSpan(h.deathEdges.count, eStart, eCount) != RangeCheckStatus::Ok ||
            kStart != kCursor || CheckIndexSpan(h.alphaKeys.count, kStart, kCount) != RangeCheckStatus::Ok ||
            oStart != oCursor || CheckIndexSpan(h.outputs.count, oStart, oCount) != RangeCheckStatus::Ok) {
            outErr = FirstError::Make(ContractError::InvalidEncoding, ErrorStage::PayloadDecode, 0u, i,
                                      static_cast<uint32_t>(off + 48u), h.assetGuid.value, emitterId);
            return false;
        }

        // Validate bursts ordering.
        uint64_t prevTime = 0u;
        uint32_t prevDecl = 0u;
        for (uint32_t b = 0u; b < bCount; ++b) {
            const size_t bOff = h.bursts.offset + static_cast<size_t>(bStart + b) * kNef1BurstBytes;
            const uint64_t tNs = ReadLe64(body + bOff + 0u);
            const uint32_t cnt = ReadLe32(body + bOff + 8u);
            const uint32_t decl = ReadLe32(body + bOff + 12u);
            if (cnt == 0u || (b > 0u && (tNs < prevTime || (tNs == prevTime && decl <= prevDecl)))) {
                outErr = FirstError::Make(ContractError::InvalidArgument, ErrorStage::PayloadDecode, 0u, bStart + b,
                                          static_cast<uint32_t>(bOff), h.assetGuid.value, emitterId);
                return false;
            }
            prevTime = tNs;
            prevDecl = decl;
        }

        // Validate death edge: parentRow < childRow (topological order), same group.
        for (uint32_t e = 0u; e < eCount; ++e) {
            const size_t eOff = h.deathEdges.offset + static_cast<size_t>(eStart + e) * kNef1DeathEdgeBytes;
            const uint16_t parentRow = ReadLe16(body + eOff + 0u);
            const uint16_t childRow = ReadLe16(body + eOff + 2u);
            const uint32_t childCount = ReadLe32(body + eOff + 4u);
            const float inheritVel = ReadLeF32(body + eOff + 8u);
            const uint32_t eres = ReadLe32(body + eOff + 12u);
            if (childRow != i || parentRow >= i || childCount == 0u || !IsFiniteF32(inheritVel) || eres != 0u) {
                outErr = FirstError::Make(ContractError::InvalidEncoding, ErrorStage::SemanticValidate, 0u, eStart + e,
                                          static_cast<uint32_t>(eOff), h.assetGuid.value, emitterId);
                return false;
            }
            if (nodeGroup[parentRow] != grpRow) {
                outErr = FirstError::Make(ContractError::IncompatibleContent, ErrorStage::SemanticValidate, 0u,
                                          eStart + e, static_cast<uint32_t>(eOff), h.assetGuid.value, emitterId);
                return false;
            }
        }

        // Validate alpha curve keys: cover [0, 1], strictly increasing, non-negative finite multipliers.
        if (kCount > 0u) {
            float prevAge = -1.0f;
            for (uint32_t k = 0u; k < kCount; ++k) {
                const size_t kOff = h.alphaKeys.offset + static_cast<size_t>(kStart + k) * kNef1AlphaKeyBytes;
                const float age = ReadLeF32(body + kOff + 0u);
                const float mult = ReadLeF32(body + kOff + 4u);
                if (!IsFiniteF32(age) || !IsFiniteF32(mult) || mult < 0.0f) {
                    outErr = FirstError::Make(ContractError::InvalidArgument, ErrorStage::PayloadDecode, 0u, kStart + k,
                                              static_cast<uint32_t>(kOff), h.assetGuid.value, emitterId);
                    return false;
                }
                if (k == 0u && age != 0.0f) {
                    outErr = FirstError::Make(ContractError::InvalidArgument, ErrorStage::SemanticValidate, 0u,
                                              kStart + k, static_cast<uint32_t>(kOff), h.assetGuid.value, emitterId);
                    return false;
                }
                if (k + 1u == kCount && age != 1.0f) {
                    outErr = FirstError::Make(ContractError::InvalidArgument, ErrorStage::SemanticValidate, 0u,
                                              kStart + k, static_cast<uint32_t>(kOff), h.assetGuid.value, emitterId);
                    return false;
                }
                if (k > 0u && age <= prevAge) {
                    outErr = FirstError::Make(ContractError::InvalidArgument, ErrorStage::SemanticValidate, 0u,
                                              kStart + k, static_cast<uint32_t>(kOff), h.assetGuid.value, emitterId);
                    return false;
                }
                prevAge = age;
            }
        }

        // Validate outputs (O), histories (H), and variants (V) owned by this node.
        bool nodeHasTrail = false;
        for (uint32_t o = 0u; o < oCount; ++o) {
            const uint32_t outRow = oStart + o;
            const size_t oOff = h.outputs.offset + static_cast<size_t>(outRow) * kNef1OutputBytes;
            const uint16_t ownerNode = ReadLe16(body + oOff + 0u);
            const uint8_t kind = body[oOff + 2u];
            const uint8_t canvas = body[oOff + 3u];
            const uint16_t matDep = ReadLe16(body + oOff + 8u);
            const uint16_t texDep = ReadLe16(body + oOff + 10u);
            const int32_t histRow = ReadLeI32(body + oOff + 12u);
            const uint32_t vStart = ReadLe32(body + oOff + 16u);
            const uint32_t vCount = ReadLe32(body + oOff + 20u);
            const uint16_t sortRule = ReadLe16(body + oOff + 24u);
            const uint16_t paramSrc = ReadLe16(body + oOff + 26u);
            const uint32_t outPackaged = ReadLe32(body + oOff + 28u);

            if (ownerNode != i || kind > 1u || canvas != 0u || matDep >= h.deps.count || texDep >= h.deps.count ||
                sortRule != 0u || paramSrc != 0u || outPackaged == 0u || (outPackaged & ~kVfxPathAllMask) != 0u) {
                outErr = FirstError::Make(ContractError::InvalidEncoding, ErrorStage::PayloadDecode, 0u, outRow,
                                          static_cast<uint32_t>(oOff), h.assetGuid.value, emitterId);
                return false;
            }
            if (kind == static_cast<uint8_t>(VfxOutputKind::Quad)) {
                if (histRow != -1) {
                    outErr = FirstError::Make(ContractError::InvalidEncoding, ErrorStage::PayloadDecode, 0u, outRow,
                                              static_cast<uint32_t>(oOff + 12u), h.assetGuid.value, emitterId);
                    return false;
                }
            } else {
                nodeHasTrail = true;
                if (histRow < 0 || static_cast<uint32_t>(histRow) != hCursor ||
                    static_cast<uint32_t>(histRow) >= h.histories.count) {
                    outErr = FirstError::Make(ContractError::InvalidEncoding, ErrorStage::PayloadDecode, 0u, outRow,
                                              static_cast<uint32_t>(oOff + 12u), h.assetGuid.value, emitterId);
                    return false;
                }
                const size_t hOff = h.histories.offset + static_cast<size_t>(hCursor) * kNef1HistoryBytes;
                const uint32_t hCap = ReadLe32(body + hOff + 0u);
                const uint32_t hFlags = ReadLe32(body + hOff + 4u);
                const uint64_t hLife = ReadLe64(body + hOff + 8u);
                const float hSpacing = ReadLeF32(body + hOff + 16u);
                const float hWidth = ReadLeF32(body + hOff + 20u);
                if (hCap == 0u || (hFlags & ~0x1u) != 0u || hLife == 0u || !IsFiniteF32(hSpacing) || hSpacing < 0.0f ||
                    !IsFiniteF32(hWidth) || hWidth <= 0.0f) {
                    outErr = FirstError::Make(ContractError::InvalidArgument, ErrorStage::PayloadDecode, 0u, hCursor,
                                              static_cast<uint32_t>(hOff), h.assetGuid.value, emitterId);
                    return false;
                }
                ++hCursor;
            }

            if (vCount == 0u || vStart != vCursor ||
                CheckIndexSpan(h.variants.count, vStart, vCount) != RangeCheckStatus::Ok) {
                outErr = FirstError::Make(ContractError::InvalidEncoding, ErrorStage::PayloadDecode, 0u, outRow,
                                          static_cast<uint32_t>(oOff + 16u), h.assetGuid.value, emitterId);
                return false;
            }
            uint8_t prevPathBit = 0u;
            uint32_t seenPathMask = 0u;
            for (uint32_t v = 0u; v < vCount; ++v) {
                const size_t vOff = h.variants.offset + static_cast<size_t>(vStart + v) * kNef1VariantBytes;
                const uint16_t vOwnerOut = ReadLe16(body + vOff + 0u);
                const uint8_t pathBit = body[vOff + 2u];
                const uint8_t vres = body[vOff + 3u];
                const uint32_t layoutId = ReadLe32(body + vOff + 4u);
                const bool singleValidBit =
                    (pathBit == kVfxPathCpu || pathBit == kVfxPathVertexAnalytic || pathBit == kVfxPathCompute);
                if (vOwnerOut != outRow || !singleValidBit || vres != 0u || layoutId == 0u || pathBit <= prevPathBit) {
                    outErr = FirstError::Make(ContractError::InvalidEncoding, ErrorStage::PayloadDecode, 0u, vStart + v,
                                              static_cast<uint32_t>(vOff), h.assetGuid.value, emitterId);
                    return false;
                }
                prevPathBit = pathBit;
                seenPathMask |= pathBit;
            }
            if (seenPathMask != outPackaged) {
                outErr = FirstError::Make(ContractError::IncompatibleContent, ErrorStage::SemanticValidate, 0u, outRow,
                                          static_cast<uint32_t>(oOff + 28u), h.assetGuid.value, emitterId);
                return false;
            }
            groupComputedPackaged[grpRow] = static_cast<uint8_t>(groupComputedPackaged[grpRow] & outPackaged);
            vCursor += vCount;
        }

        // Recompute expected feature bits & semantic path intersection for this node (effect-cook.md §3).
        uint8_t expectedFeat = 0u;
        if (kCount > 0u) expectedFeat |= static_cast<uint8_t>(kVfxFeatureAlphaCurve);
        if (speedLimit > 0.0f) expectedFeat |= static_cast<uint8_t>(kVfxFeatureSpeedLimit);
        if (eCount > 0u) expectedFeat |= static_cast<uint8_t>(kVfxFeatureDeathInherit);
        if (nodeHasTrail) expectedFeat |= static_cast<uint8_t>(kVfxFeatureTrailHistory);
        if (feat != expectedFeat) {
            outErr = FirstError::Make(ContractError::IncompatibleContent, ErrorStage::SemanticValidate, 0u, i,
                                      static_cast<uint32_t>(off + 7u), h.assetGuid.value, emitterId);
            return false;
        }
        // Speed limit, death inheritance, or trail history exclude VertexAnalytic (bit 2).
        uint8_t nodeSem = kVfxPathAllMask;
        if ((expectedFeat & (kVfxFeatureSpeedLimit | kVfxFeatureDeathInherit | kVfxFeatureTrailHistory)) != 0u) {
            nodeSem = static_cast<uint8_t>(nodeSem & ~kVfxPathVertexAnalytic);
        }
        groupComputedSemantic[grpRow] = static_cast<uint8_t>(groupComputedSemantic[grpRow] & nodeSem);

        bCursor += bCount;
        eCursor += eCount;
        kCursor += kCount;
        oCursor += oCount;
    }

    if (bCursor != h.bursts.count || eCursor != h.deathEdges.count || kCursor != h.alphaKeys.count ||
        oCursor != h.outputs.count || hCursor != h.histories.count || vCursor != h.variants.count) {
        outErr = FirstError::Make(ContractError::InvalidEncoding, ErrorStage::PayloadDecode, 0u, UINT32_MAX, 64u,
                                  h.assetGuid.value);
        return false;
    }
    if (h.featureBits != unionFeatures || h.maxAliveSlots < sumAlive) {
        outErr = FirstError::Make(ContractError::IncompatibleContent, ErrorStage::SemanticValidate, 0u, UINT32_MAX, 40u,
                                  h.assetGuid.value);
        return false;
    }

    // Validate groups (G): minEmitterId strictly ascending, memberBitmap exact, semanticCandidates & packagedCandidates valid.
    uint32_t prevMinId = 0u;
    for (uint32_t g = 0u; g < h.groups.count; ++g) {
        const size_t gOff = h.groups.offset + static_cast<size_t>(g) * kNef1GroupBytes;
        const uint32_t minId = ReadLe32(body + gOff + 0u);
        const uint16_t members = ReadLe16(body + gOff + 4u);
        const uint8_t semCand = body[gOff + 6u];
        const uint8_t pkgCand = body[gOff + 7u];
        const uint32_t gAlive = ReadLe32(body + gOff + 8u);
        const uint32_t gParentEvents = ReadLe32(body + gOff + 16u);
        if (members == 0u || members != groupMemberMask[g] || minId != groupMinEmitter[g] ||
            (g > 0u && minId <= prevMinId)) {
            outErr = FirstError::Make(ContractError::IncompatibleContent, ErrorStage::SemanticValidate, 0u, g,
                                      static_cast<uint32_t>(gOff), h.assetGuid.value);
            return false;
        }
        prevMinId = minId;
        if (semCand != groupComputedSemantic[g] || pkgCand != groupComputedPackaged[g] ||
            (pkgCand & ~semCand) != 0u || gAlive < groupAliveSum[g] || gAlive == 0u ||
            gParentEvents > kNef1MaxParentEventsPerStep) {
            outErr = FirstError::Make(ContractError::IncompatibleContent, ErrorStage::SemanticValidate, 0u, g,
                                      static_cast<uint32_t>(gOff + 6u), h.assetGuid.value);
            return false;
        }
    }

    // Suppress unused local array warnings on compilers where nodeNeeds/nodeMaxParticles are verified above.
    (void)nodeMaxParticles;
    (void)nodeNeeds;

    outHeader = h;
    return true;
}

} // namespace nova::presentation::contract

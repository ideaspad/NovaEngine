#pragma once

#include "asset_manager.hpp"

#include <foundation.hpp>

namespace nova::asset {

using Bytes = Span<const uint8_t>;

struct Sha256Digest {
    uint8_t bytes[32]{};

    [[nodiscard]] bool IsZero() const noexcept;
    [[nodiscard]] bool operator==(const Sha256Digest& other) const noexcept;
    [[nodiscard]] bool operator!=(const Sha256Digest& other) const noexcept {
        return !(*this == other);
    }
};

// Streaming and one-shot SHA-256 (zero heap allocations, zero STL).
class Sha256Hasher {
public:
    Sha256Hasher() noexcept;
    void Reset() noexcept;
    void Update(const void* data, size_t size) noexcept;
    void Update(Bytes data) noexcept {
        Update(data.Data(), data.Size());
    }
    [[nodiscard]] Sha256Digest Finalize() noexcept;

private:
    void CompressBlock(const uint8_t block[64]) noexcept;

    uint32_t m_state[8]{};
    uint8_t m_buffer[64]{};
    uint64_t m_totalBytes = 0u;
    uint32_t m_bufferLen = 0u;
};

[[nodiscard]] Sha256Digest ComputeSha256(Bytes data) noexcept;
void FormatSha256Hex(const Sha256Digest& digest, char outHex[64]) noexcept;
[[nodiscard]] bool ParseSha256Hex(StringView hex, Sha256Digest& outDigest) noexcept;

// Non-zero 64-bit AssetGUID helpers (16-char lowercase hex and explicit high/low u32 words).
[[nodiscard]] bool ParseAssetGuidHex(StringView hex, AssetGUID& outGuid) noexcept;
void FormatAssetGuidHex(AssetGUID guid, char outHex[16]) noexcept;
[[nodiscard]] constexpr AssetGUID MakeAssetGuid(uint32_t highWord, uint32_t lowWord) noexcept {
    return (uint64_t(highWord) << 32u) | uint64_t(lowWord);
}
[[nodiscard]] constexpr uint32_t AssetGuidHigh(AssetGUID guid) noexcept {
    return uint32_t(guid >> 32u);
}
[[nodiscard]] constexpr uint32_t AssetGuidLow(AssetGUID guid) noexcept {
    return uint32_t(guid & 0xFFFFFFFFu);
}

struct Uuid128 {
    uint64_t high = 0u;
    uint64_t low = 0u;

    [[nodiscard]] constexpr bool IsZero() const noexcept {
        return high == 0u && low == 0u;
    }
    [[nodiscard]] constexpr bool operator==(const Uuid128& other) const noexcept {
        return high == other.high && low == other.low;
    }
    [[nodiscard]] constexpr bool operator!=(const Uuid128& other) const noexcept {
        return !(*this == other);
    }
};

// Explicit NPAC v1 logical asset kind (docs/architecture/presentation/asset-catalog.md §2).
// Never cast blindly to AssetType.
enum class CatalogKind : uint16_t {
    Unknown = 0,
    TextureNrg1 = 1, // Raw NRG1 -> AssetType::Texture (bodyVersion 1)
    AtlasNat2 = 2,   // Raw NAT2 -> AssetType::Texture (bodyVersion 2)
    SpriteMap = 3,   // NBL1 + NSM1 -> AssetType::Blob (bodyVersion 1)
    PrefabTree = 4,  // NBL1 + NPTR -> AssetType::Blob (bodyVersion 1)
    Material = 5,    // NBL1 + NMT1 -> AssetType::Blob (bodyVersion 1)
    Effect = 6,      // NBL1 + NEF1 -> AssetType::Blob (bodyVersion 1)
    Mesh = 7,        // NBL1 + NMS1 -> AssetType::Blob (bodyVersion 1)
    Spine = 8,       // NBL1 + SPN1 -> AssetType::Blob (bodyVersion 1, delegated to P03 private validator)
};

[[nodiscard]] constexpr bool IsValidCatalogKind(uint16_t rawKind) noexcept {
    return rawKind >= 1u && rawKind <= 8u;
}
[[nodiscard]] constexpr bool CatalogKindUsesNbl1(CatalogKind kind) noexcept {
    return uint16_t(kind) >= 3u && uint16_t(kind) <= 8u;
}
[[nodiscard]] Result<AssetType> MapCatalogKindToAssetType(CatalogKind kind) noexcept;
[[nodiscard]] uint16_t ExpectedCatalogBodyVersion(CatalogKind kind) noexcept;

enum class CatalogErrorLayer : uint8_t {
    None = 0,
    Header = 1,
    RecordTable = 2,
    EdgeTable = 3,
    RootTable = 4,
    DependencyGraph = 5,
    PayloadBounds = 6,
    PayloadDigest = 7,
    EnvelopeNbl1 = 8,
    BodyDecode = 9,
    CrossReference = 10,
    RuntimeMount = 11,
};

struct CatalogDiagnostic {
    static constexpr uint32_t kMaxCycleChain = 64u;

    CatalogErrorLayer layer = CatalogErrorLayer::None;
    ErrorCode code = ErrorCode::Ok;
    AssetGUID guid = 0u;
    uint32_t variant = 0u;
    uint32_t recordIndex = UINT32_MAX;
    uint32_t itemIndex = UINT32_MAX;
    uint64_t byteOffset = 0u;
    uint64_t activeEpoch = 0u;
    uint64_t candidateEpoch = 0u;
    uint32_t activeLeaseCount = 0u;
    uint64_t inFlightBytes = 0u;
    const char* tableName = "";
    const char* detail = "";
    AssetGUID cycleGuids[kMaxCycleChain]{};
    uint32_t cycleCount = 0u;
    bool cycleTruncated = false;
};

struct CatalogRecord {
    AssetGUID guid = 0u;
    uint32_t variant = 0u;
    CatalogKind kind = CatalogKind::Unknown;
    uint16_t bodyVersion = 0u;
    AssetVersion contentVersion = 0u;
    uint64_t payloadOffset = 0u;
    uint32_t payloadBytes = 0u;
    uint32_t edgeStart = 0u;
    uint32_t edgeCount = 0u;
    Sha256Digest sha256{};
};

struct CatalogLimits {
    uint32_t maxRecords = 16384u;
    uint32_t maxEdges = 1048576u;
    uint32_t maxEdgesPerRecord = 4096u;
    uint32_t maxCatalogBytes = 32u * 1024u * 1024u;
    uint32_t maxPayloadBytes = 128u * 1024u * 1024u;
    uint64_t maxTotalPayloadBytes = 1024ull * 1024ull * 1024ull;
    uint32_t maxTextureDimension = 4096u;
    bool allowEmptyCatalog = false;
};

// Presentation catalog v1 (NPAC) reader, validator, dependency closure, cycle detector,
// and NPAC-closure-v1 topological digest builder.
class PresentationCatalog {
public:
    static constexpr uint16_t kMajorVersion = 1u;
    static constexpr uint16_t kMinorVersion = 0u;
    static constexpr uint32_t kHeaderBytes = 32u;
    static constexpr uint32_t kRecordBytes = 80u;

    struct RootRequest {
        AssetGUID guid = 0u;
        uint32_t variant = 0u;
    };

    PresentationCatalog() noexcept = default;
    PresentationCatalog(const PresentationCatalog&) = delete;
    PresentationCatalog& operator=(const PresentationCatalog&) = delete;
    PresentationCatalog(PresentationCatalog&& other) noexcept
        : m_major(other.m_major),
          m_minor(other.m_minor),
          m_featureFlags(other.m_featureFlags),
          m_totalPayloadBytes(other.m_totalPayloadBytes),
          m_catalogDigest(other.m_catalogDigest),
          m_records(std::move(other.m_records)),
          m_edges(std::move(other.m_edges)),
          m_roots(std::move(other.m_roots)),
          m_topoOrder(std::move(other.m_topoOrder)),
          m_closureDigests(std::move(other.m_closureDigests)) {
        other.m_major = 0u;
        other.m_minor = 0u;
        other.m_featureFlags = 0u;
        other.m_totalPayloadBytes = 0u;
        other.m_catalogDigest = {};
    }
    PresentationCatalog& operator=(PresentationCatalog&& other) noexcept {
        if (this != &other) {
            m_major = other.m_major;
            m_minor = other.m_minor;
            m_featureFlags = other.m_featureFlags;
            m_totalPayloadBytes = other.m_totalPayloadBytes;
            m_catalogDigest = other.m_catalogDigest;
            m_records = std::move(other.m_records);
            m_edges = std::move(other.m_edges);
            m_roots = std::move(other.m_roots);
            m_topoOrder = std::move(other.m_topoOrder);
            m_closureDigests = std::move(other.m_closureDigests);
            other.m_major = 0u;
            other.m_minor = 0u;
            other.m_featureFlags = 0u;
            other.m_totalPayloadBytes = 0u;
            other.m_catalogDigest = {};
        }
        return *this;
    }

    [[nodiscard]] static Result<PresentationCatalog> Parse(AllocatorContext allocator, Bytes catalogBytes,
                                                           bool hasPayloadTotalBytes = false,
                                                           uint64_t payloadTotalBytes = 0u, CatalogLimits limits = {},
                                                           CatalogDiagnostic* diag = nullptr);

    [[nodiscard]] uint16_t MajorVersion() const noexcept {
        return m_major;
    }
    [[nodiscard]] uint16_t MinorVersion() const noexcept {
        return m_minor;
    }
    [[nodiscard]] uint32_t FeatureFlags() const noexcept {
        return m_featureFlags;
    }
    [[nodiscard]] const Sha256Digest& CatalogDigest() const noexcept {
        return m_catalogDigest;
    }
    [[nodiscard]] uint64_t TotalPayloadBytes() const noexcept {
        return m_totalPayloadBytes;
    }

    [[nodiscard]] Span<const CatalogRecord> Records() const noexcept {
        return m_records.AsSpan();
    }
    [[nodiscard]] Span<const uint32_t> Edges(uint32_t recordIndex) const noexcept;
    [[nodiscard]] Span<const uint32_t> Roots() const noexcept {
        return m_roots.AsSpan();
    }
    [[nodiscard]] Span<const uint32_t> TopologicalOrder() const noexcept {
        return m_topoOrder.AsSpan();
    }
    [[nodiscard]] const Sha256Digest& ClosureDigest(uint32_t recordIndex) const noexcept;

    [[nodiscard]] uint32_t FindRecordIndex(AssetGUID guid, uint32_t variant = 0u) const noexcept;
    [[nodiscard]] const CatalogRecord* FindRecord(AssetGUID guid, uint32_t variant = 0u) const noexcept;
    [[nodiscard]] bool IsRootIndex(uint32_t recordIndex) const noexcept;
    [[nodiscard]] uint32_t FindRootRecordIndex(AssetGUID guid, uint32_t variant = 0u) const noexcept;

    [[nodiscard]] Result<Array<uint32_t>> CollectRootClosure(AllocatorContext allocator, Span<const RootRequest> roots,
                                                             size_t maxEntries,
                                                             CatalogDiagnostic* diag = nullptr) const;
    [[nodiscard]] Result<Bytes> SlicePayload(uint32_t recordIndex, Bytes payloadBlob,
                                             CatalogDiagnostic* diag = nullptr) const noexcept;

private:
    uint16_t m_major = 0u;
    uint16_t m_minor = 0u;
    uint32_t m_featureFlags = 0u;
    uint64_t m_totalPayloadBytes = 0u;
    Sha256Digest m_catalogDigest{};
    Array<CatalogRecord> m_records;
    Array<uint32_t> m_edges;
    Array<uint32_t> m_roots;
    Array<uint32_t> m_topoOrder;
    Array<Sha256Digest> m_closureDigests;
};

// Strips the 4-byte ASCII "NBL1" envelope exactly once. Rejects missing magic or empty body.
[[nodiscard]] Result<Bytes> UnwrapNbl1Envelope(Bytes wirePayload, CatalogDiagnostic* diag = nullptr) noexcept;

// --- Kind 1: NRG1 standalone RGBA8 texture ---
class Nrg1TextureView {
public:
    [[nodiscard]] static Result<Nrg1TextureView> Parse(Bytes payload, uint32_t maxDimension = 4096u,
                                                       CatalogDiagnostic* diag = nullptr) noexcept;

    [[nodiscard]] uint16_t Width() const noexcept {
        return m_width;
    }
    [[nodiscard]] uint16_t Height() const noexcept {
        return m_height;
    }
    [[nodiscard]] Bytes Pixels() const noexcept {
        return m_pixels;
    }

private:
    uint16_t m_width = 0u;
    uint16_t m_height = 0u;
    Bytes m_pixels{};
};

// --- Kind 2: NAT2 multi-page RGBA8 atlas ---
struct Nat2Page {
    uint16_t width = 0u;
    uint16_t height = 0u;
    uint32_t pixelOffset = 0u;
    Bytes pixels{};
};

struct Nat2Tile {
    AssetGUID guid = 0u;
    uint16_t x = 0u;
    uint16_t y = 0u;
    uint16_t width = 0u;
    uint16_t height = 0u;
    uint16_t page = 0u;
};

class Nat2AtlasView {
public:
    static constexpr uint32_t kMaxPages = 64u;
    static constexpr uint32_t kMaxTiles = 4096u;

    [[nodiscard]] static Result<Nat2AtlasView> Parse(Bytes payload, uint32_t maxDimension = 4096u,
                                                     CatalogDiagnostic* diag = nullptr) noexcept;

    [[nodiscard]] bool Premultiplied() const noexcept {
        return m_premultiplied;
    }
    [[nodiscard]] bool Extruded() const noexcept {
        return m_extruded;
    }
    [[nodiscard]] uint32_t PageCount() const noexcept {
        return m_pageCount;
    }
    [[nodiscard]] uint32_t TileCount() const noexcept {
        return m_tileCount;
    }
    [[nodiscard]] Result<Nat2Page> Page(uint32_t pageIndex) const noexcept;
    [[nodiscard]] Result<Nat2Tile> TileAt(uint32_t tileIndex) const noexcept;
    [[nodiscard]] Result<Nat2Tile> FindTile(AssetGUID spriteGuid) const noexcept;

private:
    Nat2Tile DecodeTileUnchecked(uint32_t index) const noexcept;

    bool m_premultiplied = false;
    bool m_extruded = false;
    uint32_t m_pageCount = 0u;
    uint32_t m_tileCount = 0u;
    Bytes m_raw{};
    Bytes m_pages{};
    Bytes m_tiles{};
};

// --- Kind 3: NSM1 logical SpriteMap (inside NBL1) ---
struct SpriteMapRow {
    AssetGUID spriteGuid = 0u;
    AssetGUID sourceTextureGuid = 0u;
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
    uint32_t flags = 0u; // bit 0: clockwise 90 deg, bit 1: fully transparent
    uint32_t scaleNum = 1u;
    uint32_t scaleDen = 1u;
    uint32_t contourOffset = 0u;
    uint32_t contourVertexCount = 0u;
    uint32_t contourIndexCount = 0u;

    [[nodiscard]] constexpr bool IsRotated90CW() const noexcept {
        return (flags & 1u) != 0u;
    }
    [[nodiscard]] constexpr bool IsFullyTransparent() const noexcept {
        return (flags & 2u) != 0u;
    }
};

class SpriteMapView {
public:
    static constexpr uint16_t kVersion = 1u;
    static constexpr uint16_t kRowStride = 80u;
    static constexpr uint32_t kHeaderBytes = 64u;
    static constexpr uint32_t kMaxRows = 4096u;

    [[nodiscard]] static Result<SpriteMapView> Parse(Bytes body, uint16_t expectedBodyVersion, uint32_t expectedVariant,
                                                     CatalogDiagnostic* diag = nullptr) noexcept;

    [[nodiscard]] uint16_t Version() const noexcept {
        return m_version;
    }
    [[nodiscard]] uint32_t Variant() const noexcept {
        return m_variant;
    }
    [[nodiscard]] uint32_t RowCount() const noexcept {
        return m_rowCount;
    }
    [[nodiscard]] uint32_t NonEmptyRowCount() const noexcept {
        return m_nonEmptyRowCount;
    }
    [[nodiscard]] bool IsAllTransparent() const noexcept {
        return m_nonEmptyRowCount == 0u;
    }
    [[nodiscard]] AssetGUID AtlasGuid() const noexcept {
        return m_atlasGuid;
    }
    [[nodiscard]] const Sha256Digest& Nat2Sha256() const noexcept {
        return m_nat2Sha256;
    }
    [[nodiscard]] uint32_t ContourBytes() const noexcept {
        return m_contourBytes;
    }
    [[nodiscard]] Result<SpriteMapRow> RowAt(uint32_t index) const noexcept;
    [[nodiscard]] Result<SpriteMapRow> FindSprite(AssetGUID spriteGuid) const noexcept;
    [[nodiscard]] Result<Bytes> ContourVerticesBytes(const SpriteMapRow& row) const noexcept;
    [[nodiscard]] Result<Bytes> ContourIndicesBytes(const SpriteMapRow& row) const noexcept;

    // Cross-validates NSM1 against the referenced NAT2 pixel page payload:
    // verifies full NAT2 SHA-256, lockstep sorted spriteGuid match, and scaled/rotated dimensions.
    [[nodiscard]] Result<void> CrossValidateWithAtlas(Bytes nat2Payload, const Nat2AtlasView& atlas,
                                                      CatalogDiagnostic* diag = nullptr) const noexcept;

private:
    SpriteMapRow DecodeRowUnchecked(uint32_t index) const noexcept;

    uint16_t m_version = 0u;
    uint32_t m_variant = 0u;
    uint32_t m_rowCount = 0u;
    uint32_t m_nonEmptyRowCount = 0u;
    AssetGUID m_atlasGuid = 0u;
    Sha256Digest m_nat2Sha256{};
    uint32_t m_contourBytes = 0u;
    Bytes m_rows{};
    Bytes m_contours{};
};

// Read-only (spriteGuid, variant) -> (mapRecordIndex, rowIndex) reverse lookup index.
// Rejects duplicate (spriteGuid, variant) keys across SpriteMap blocks.
class SpriteMapIndex {
public:
    struct Entry {
        uint32_t mapRecordIndex = UINT32_MAX;
        uint32_t rowIndex = UINT32_MAX;
        AssetGUID atlasGuid = 0u;
    };

    explicit SpriteMapIndex(AllocatorContext allocator) noexcept : m_map(allocator) {}

    [[nodiscard]] Result<void> AddSpriteMap(uint32_t mapRecordIndex, const SpriteMapView& view,
                                            CatalogDiagnostic* diag = nullptr);
    [[nodiscard]] const Entry* Find(AssetGUID spriteGuid, uint32_t variant = 0u) const noexcept;
    [[nodiscard]] size_t Size() const noexcept {
        return m_map.Size();
    }

private:
    struct LookupKey {
        AssetGUID spriteGuid = 0u;
        uint32_t variant = 0u;
        bool operator==(const LookupKey&) const = default;
        friend uint64_t HashKey(const LookupKey& k) noexcept {
            return Mix64(k.spriteGuid ^ Mix64(k.variant));
        }
    };

    FlatHashMap<LookupKey, Entry> m_map;
};

// --- Kind 4: NPTR PrefabTree (inside NBL1, docs/architecture/presentation/components.md) ---
enum class PrefabFieldValueType : uint16_t {
    Bool = 1,
    Int64 = 2,
    Float64 = 3,
    Utf8String = 4,
    Vec4 = 5,
    RefIndex = 6,
    AssetRef = 7,
};

struct PrefabNodeRecord {
    Uuid128 nodeUuid{};
    uint32_t siteStart = 0u;
    uint32_t siteCount = 0u;
    uint32_t parentIndex = UINT32_MAX;
    uint32_t siblingOrder = 0u;
    float affine[6]{1.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f};
    uint32_t flags = 0u; // bit 0: active, bit 1: visible
};

struct PrefabComponentRecord {
    uint32_t nodeIndex = 0u;
    uint32_t authorOrder = 0u;
    uint64_t componentKey = 0u;
    uint64_t typeGuid = 0u;
    uint32_t schemaVersion = 0u;
    uint32_t flags = 0u; // bit 0: enabled
    uint32_t fieldStart = 0u;
    uint32_t fieldCount = 0u;
};

struct PrefabFieldRecord {
    uint64_t fieldId = 0u;
    PrefabFieldValueType valueType = PrefabFieldValueType::Bool;
    uint32_t valueOffset = 0u;
    uint32_t valueLength = 0u;
};

struct PrefabRefRecord {
    uint32_t targetScope = 0u; // 0 = internal, 1 = external scene
    uint32_t internalNodeIndex = UINT32_MAX;
    uint64_t componentKey = 0u;
    Uuid128 externalUuid{};
};

struct PrefabAssetRefValue {
    AssetGUID guid = 0u;
    uint32_t variant = 0u;
};

struct PrefabVec4 {
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
    float w = 0.0f;
};

struct PrefabSchemaValidator {
    void* context = nullptr;
    Result<void> (*validateComponent)(void* context, const PrefabComponentRecord& component,
                                      Span<const PrefabFieldRecord> fields, CatalogDiagnostic* diag) = nullptr;
};

class PrefabTreeView {
public:
    static constexpr uint16_t kVersion = 1u;
    static constexpr uint16_t kHeaderBytes = 64u;
    static constexpr uint32_t kMaxNodes = 16384u;

    [[nodiscard]] static Result<PrefabTreeView> Parse(Bytes body, uint16_t expectedBodyVersion,
                                                      PrefabSchemaValidator schemaValidator = {},
                                                      CatalogDiagnostic* diag = nullptr) noexcept;

    [[nodiscard]] uint16_t Version() const noexcept {
        return m_version;
    }
    [[nodiscard]] uint32_t SiteCount() const noexcept {
        return m_siteCount;
    }
    [[nodiscard]] uint32_t NodeCount() const noexcept {
        return m_nodeCount;
    }
    [[nodiscard]] uint32_t ComponentCount() const noexcept {
        return m_componentCount;
    }
    [[nodiscard]] uint32_t FieldCount() const noexcept {
        return m_fieldCount;
    }
    [[nodiscard]] uint32_t RefCount() const noexcept {
        return m_refCount;
    }
    [[nodiscard]] uint32_t ValuePoolBytes() const noexcept {
        return m_valuePoolBytes;
    }

    [[nodiscard]] Result<Uuid128> SiteAt(uint32_t index) const noexcept;
    [[nodiscard]] Result<PrefabNodeRecord> NodeAt(uint32_t index) const noexcept;
    [[nodiscard]] Result<PrefabComponentRecord> ComponentAt(uint32_t index) const noexcept;
    [[nodiscard]] Result<PrefabFieldRecord> FieldAt(uint32_t index) const noexcept;
    [[nodiscard]] Result<PrefabRefRecord> RefAt(uint32_t index) const noexcept;
    [[nodiscard]] Result<Bytes> FieldValueBytes(const PrefabFieldRecord& field) const noexcept;

    [[nodiscard]] Result<bool> ReadBool(const PrefabFieldRecord& field) const noexcept;
    [[nodiscard]] Result<int64_t> ReadInt64(const PrefabFieldRecord& field) const noexcept;
    [[nodiscard]] Result<double> ReadFloat64(const PrefabFieldRecord& field) const noexcept;
    [[nodiscard]] Result<StringView> ReadUtf8(const PrefabFieldRecord& field) const noexcept;
    [[nodiscard]] Result<PrefabVec4> ReadVec4(const PrefabFieldRecord& field) const noexcept;
    [[nodiscard]] Result<uint32_t> ReadRefIndex(const PrefabFieldRecord& field) const noexcept;
    [[nodiscard]] Result<PrefabAssetRefValue> ReadAssetRef(const PrefabFieldRecord& field) const noexcept;

private:
    uint16_t m_version = 0u;
    uint32_t m_siteCount = 0u;
    uint32_t m_nodeCount = 0u;
    uint32_t m_componentCount = 0u;
    uint32_t m_fieldCount = 0u;
    uint32_t m_refCount = 0u;
    uint32_t m_valuePoolBytes = 0u;
    Bytes m_sites{};
    Bytes m_nodes{};
    Bytes m_components{};
    Bytes m_fields{};
    Bytes m_refs{};
    Bytes m_values{};
};

// Deterministic Mix64 v1 EntityUUID derivation (docs/architecture/presentation/components.md).
[[nodiscard]] Uuid128 DerivePrefabEntityUuid(uint64_t uuidSalt, uint64_t instanceId, AssetGUID rootAssetGuid,
                                             Span<const Uuid128> siteChain, Uuid128 nodeUuid) noexcept;

// --- Kind 6: NEF1 Effect structural reader (inside NBL1, docs/architecture/presentation/effect-cook.md) ---
struct EffectDependencyRow {
    AssetGUID guid = 0u;
    uint32_t variant = 0u;
    CatalogKind kind = CatalogKind::Unknown;
};

struct EffectGroupRow {
    uint32_t minEmitterId = 0u;
    uint16_t memberMask = 0u;
    uint8_t semanticCandidates = 0u;
    uint8_t bundledCandidates = 0u;
    uint32_t maxLiveSlots = 0u;
    uint32_t maxHistoryPoints = 0u;
    uint32_t maxParentEvents = 0u;
    uint32_t maxCascadeSpawns = 0u;
};

struct EffectOutputRow {
    uint16_t nodeRow = 0u;
    uint8_t kind = 0u;
    uint8_t canvas = 0u;
    int32_t sortOrder = 0;
    uint16_t materialDepRow = 0u;
    uint16_t textureDepRow = 0u;
    int32_t historyRow = -1;
    uint32_t variantStart = 0u;
    uint32_t variantCount = 0u;
    uint16_t sortRule = 0u;
    uint16_t paramSource = 0u;
    uint32_t bundledCandidates = 0u;
};

class EffectBodyView {
public:
    static constexpr uint16_t kVersion = 1u;
    static constexpr uint16_t kHeaderBytes = 144u;
    static constexpr uint16_t kSourceSchema = 2u;

    [[nodiscard]] static Result<EffectBodyView> Parse(Bytes body, uint16_t expectedBodyVersion, AssetGUID expectedGuid,
                                                      uint32_t expectedVariant,
                                                      CatalogDiagnostic* diag = nullptr) noexcept;

    [[nodiscard]] uint16_t BodyVersion() const noexcept {
        return m_bodyVersion;
    }
    [[nodiscard]] AssetGUID Guid() const noexcept {
        return m_guid;
    }
    [[nodiscard]] uint64_t DefaultSeed() const noexcept {
        return m_defaultSeed;
    }
    [[nodiscard]] uint32_t Variant() const noexcept {
        return m_variant;
    }
    [[nodiscard]] uint16_t StepHz() const noexcept {
        return m_stepHz;
    }
    [[nodiscard]] uint32_t FeatureBits() const noexcept {
        return m_featureBits;
    }
    [[nodiscard]] uint32_t GroupCount() const noexcept {
        return m_counts[0];
    }
    [[nodiscard]] uint32_t NodeCount() const noexcept {
        return m_counts[1];
    }
    [[nodiscard]] uint32_t BurstCount() const noexcept {
        return m_counts[2];
    }
    [[nodiscard]] uint32_t EdgeCount() const noexcept {
        return m_counts[3];
    }
    [[nodiscard]] uint32_t CurveKeyCount() const noexcept {
        return m_counts[4];
    }
    [[nodiscard]] uint32_t OutputCount() const noexcept {
        return m_counts[5];
    }
    [[nodiscard]] uint32_t HistoryCount() const noexcept {
        return m_counts[6];
    }
    [[nodiscard]] uint32_t DependencyCount() const noexcept {
        return m_counts[7];
    }
    [[nodiscard]] uint32_t VariantCount() const noexcept {
        return m_counts[8];
    }
    [[nodiscard]] Result<EffectGroupRow> GroupAt(uint32_t index) const noexcept;
    [[nodiscard]] Result<EffectOutputRow> OutputAt(uint32_t index) const noexcept;
    [[nodiscard]] Result<EffectDependencyRow> DependencyAt(uint32_t index) const noexcept;

private:
    uint16_t m_bodyVersion = 0u;
    AssetGUID m_guid = 0u;
    uint64_t m_defaultSeed = 0u;
    uint32_t m_variant = 0u;
    uint16_t m_stepHz = 0u;
    uint32_t m_featureBits = 0u;
    uint32_t m_counts[9]{};
    Bytes m_sections[9]{};
};

// --- Kind 8: SPN1 Spine structural envelope (inside NBL1, docs/architecture/presentation/spine.md §2.3) ---
// Private runtime validation is strictly delegated to @p03-spine-gate via SpineValidatorHook.
struct SpinePageRecord {
    AssetGUID textureGuid = 0u;
    uint32_t width = 0u;
    uint32_t height = 0u;
    uint8_t sourceEncoding = 0u;
    uint8_t uploadEncoding = 0u;
    uint8_t filter = 0u;
    uint8_t wrapU = 0u;
    uint8_t wrapV = 0u;
};

class SpineManifestView {
public:
    static constexpr uint16_t kVersion = 1u;
    static constexpr uint32_t kHeaderBytes = 64u;
    static constexpr uint32_t kPageRecordBytes = 24u;
    static constexpr uint32_t kCapacityTableBytes = 32u;

    [[nodiscard]] static Result<SpineManifestView> Parse(Bytes body, uint16_t expectedBodyVersion,
                                                         CatalogDiagnostic* diag = nullptr) noexcept;

    [[nodiscard]] uint16_t Version() const noexcept {
        return m_version;
    }
    [[nodiscard]] uint8_t Format() const noexcept {
        return m_format;
    }
    [[nodiscard]] float Scale() const noexcept {
        return m_scale;
    }
    [[nodiscard]] uint32_t CapabilityBits() const noexcept {
        return m_capabilityBits;
    }
    [[nodiscard]] Bytes SkeletonBytes() const noexcept {
        return m_skeleton;
    }
    [[nodiscard]] Bytes AtlasBytes() const noexcept {
        return m_atlas;
    }
    [[nodiscard]] uint32_t PageCount() const noexcept {
        return m_pageCount;
    }
    [[nodiscard]] Result<SpinePageRecord> PageAt(uint32_t index) const noexcept;

private:
    uint16_t m_version = 0u;
    uint8_t m_format = 0u;
    float m_scale = 1.0f;
    uint32_t m_capabilityBits = 0u;
    uint32_t m_pageCount = 0u;
    Bytes m_skeleton{};
    Bytes m_atlas{};
    Bytes m_pages{};
};

// Validation hooks for cross-package delegation (P03 Spine private bridge, P04/P23 Prefab schema,
// P08/P11 Material/Mesh, P12 Effect semantic check, and fault injection for tests).
struct SpineValidatorHook {
    void* context = nullptr;
    Result<void> (*validate)(void* context, uint16_t bodyVersion, Bytes spn1Body, CatalogDiagnostic* diag) = nullptr;
};

struct ModuleBodyValidatorHook {
    void* context = nullptr;
    Result<void> (*validate)(void* context, CatalogKind kind, uint16_t bodyVersion, Bytes body,
                             CatalogDiagnostic* diag) = nullptr;
};

struct MountFaultHook {
    void* context = nullptr;
    ErrorCode (*injectFailure)(void* context, uint32_t recordIndex, const CatalogRecord& record) = nullptr;
};

struct CatalogValidationHooks {
    uint32_t maxTextureDimension = 4096u;
    PrefabSchemaValidator prefabSchema{};
    SpineValidatorHook spineValidator{};       // nullptr => Spine entries rejected (extension disabled)
    ModuleBodyValidatorHook materialValidator{};
    ModuleBodyValidatorHook meshValidator{};
    ModuleBodyValidatorHook effectValidator{}; // optional deeper semantic check (P12)
    MountFaultHook faultHook{};                // optional test fault injector
};

// Verifies a single NPAC record's full wire payload (size, SHA-256, NBL1 envelope, body structure,
// and direct edge consistency against catalog metadata).
[[nodiscard]] Result<void> VerifyCatalogRecordPayload(const PresentationCatalog& catalog, uint32_t recordIndex,
                                                      Bytes wirePayload, const CatalogValidationHooks& hooks = {},
                                                      CatalogDiagnostic* diag = nullptr);

// --- Runtime AssetManager-backed Catalog Mount with isolated candidate epoch & atomic lease release ---
class PresentationCatalogMount {
public:
    struct MountedEntry {
        uint32_t recordIndex = UINT32_MAX;
        AssetGUID guid = 0u;
        uint32_t variant = 0u;
        CatalogKind kind = CatalogKind::Unknown;
        AssetType assetType = AssetType::Blob;
        Sha256Digest closureDigest{};
        ReadLease lease{};
    };

    PresentationCatalogMount(AllocatorContext allocator, uint64_t session, uint64_t world,
                             uint64_t initialMountEpoch = 1u) noexcept;
    ~PresentationCatalogMount();

    PresentationCatalogMount(const PresentationCatalogMount&) = delete;
    PresentationCatalogMount& operator=(const PresentationCatalogMount&) = delete;

    // Validates catalog + closure + every payload in dependency-first topological order inside an
    // isolated candidate AssetManager (new mountEpoch), cross-validating dependent bodies (e.g.
    // NSM1 against NAT2) and acquiring ReadLeases. On ANY failure, cancels/releases all temporary
    // candidate leases in reverse topological order and leaves the active committed mount intact.
    [[nodiscard]] Result<void> PrepareCandidate(Bytes catalogBytes, Bytes payloadBlob,
                                                Span<const PresentationCatalog::RootRequest> roots,
                                                const CatalogValidationHooks& hooks = {},
                                                size_t maxClosureEntries = AssetManager::kCapacity,
                                                Limits assetLimits = {}, CatalogLimits catalogLimits = {},
                                                CatalogDiagnostic* diag = nullptr);

    // Atomically promotes the prepared candidate mount to active, retiring the old mount cleanly.
    [[nodiscard]] Result<void> CommitCandidate() noexcept;

    // Discards any staged candidate mount in reverse topological order without touching active state.
    void RollbackCandidate() noexcept;

    // Releases active mount in reverse topological order.
    void Reset() noexcept;

    [[nodiscard]] bool HasActive() const noexcept {
        return bool(m_active);
    }
    [[nodiscard]] bool HasCandidate() const noexcept {
        return bool(m_candidate);
    }
    [[nodiscard]] uint64_t ActiveEpoch() const noexcept;
    [[nodiscard]] uint64_t CandidateEpoch() const noexcept;
    [[nodiscard]] uint32_t ActiveLeaseCount() const noexcept;
    [[nodiscard]] uint32_t CandidateLeaseCount() const noexcept;
    [[nodiscard]] const PresentationCatalog* ActiveCatalog() const noexcept;
    [[nodiscard]] AssetManager* ActiveManager() noexcept;
    [[nodiscard]] Result<ReadLease> AcquireActiveLease(AssetGUID guid, uint32_t variant = 0u) const noexcept;
    [[nodiscard]] const MountedEntry* FindActiveEntry(AssetGUID guid, uint32_t variant = 0u) const noexcept;

private:
    struct MountState {
        MountState(AllocatorContext allocator, Domain domain, Limits limits, ContentValidator validator)
            : manager(allocator, domain, {}, limits, validator), entries(allocator) {}
        ~MountState() {
            ReleaseLeasesReverse();
        }
        void ReleaseLeasesReverse() noexcept {
            for (size_t i = entries.Size(); i > 0u; --i) {
                entries.Data()[i - 1u].lease = {};
            }
            entries.Clear();
        }

        PresentationCatalog catalog{};
        AssetManager manager;
        Array<MountedEntry> entries;
    };

    AllocatorContext m_allocator;
    uint64_t m_session = 0u;
    uint64_t m_world = 0u;
    uint64_t m_nextMountEpoch = 1u;
    Unique<MountState> m_active;
    Unique<MountState> m_candidate;
};

} // namespace nova::asset

#pragma once

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "memory/allocator.hpp"
#include "sequence/array.hpp"
#include "sequence/error.hpp"
#include "sequence/fixed_array.hpp"
#include "sequence/span.hpp"
#include "text/string_view.hpp"

namespace nova::vfx {

// ============================================================================
// NEF1 v1 Binary Protocol Constants (docs/architecture/presentation/effect-cook.md)
// ============================================================================

inline constexpr uint16_t kNef1BodyVersion = 1u;
inline constexpr uint16_t kNef1HeaderBytes = 144u;
inline constexpr uint16_t kNef1SourceSchema = 2u;
inline constexpr uint32_t kNbl1EnvelopeBytes = 4u;

inline constexpr uint32_t kNef1RowBytesG = 24u;
inline constexpr uint32_t kNef1RowBytesN = 80u;
inline constexpr uint32_t kNef1RowBytesB = 16u;
inline constexpr uint32_t kNef1RowBytesE = 16u;
inline constexpr uint32_t kNef1RowBytesK = 8u;
inline constexpr uint32_t kNef1RowBytesO = 32u;
inline constexpr uint32_t kNef1RowBytesH = 24u;
inline constexpr uint32_t kNef1RowBytesD = 16u;
inline constexpr uint32_t kNef1RowBytesV = 40u;

inline constexpr uint32_t kNef1SectionCount = 9u;
inline constexpr uint32_t kNef1MaxNodes = 16u;
inline constexpr uint32_t kNef1MaxBurstsPerNode = 8u;
inline constexpr uint32_t kNef1MaxCurveKeys = 8u;
inline constexpr uint32_t kNef1MaxOutputsPerNode = 4u;
inline constexpr uint32_t kNef1MaxCascadeDepth = 2u;
inline constexpr uint32_t kNef1MaxParentEventsPerStep = 64u;
inline constexpr uint32_t kNef1MaxScriptCommandsPerStep = 64u;
inline constexpr size_t kNef1MaxSourceBytes = 256u * 1024u;
inline constexpr uint32_t kNef1MaxJsonDepth = 32u;
inline constexpr uint32_t kNef1MaxParticlesHardCap = 1000000u;
inline constexpr uint32_t kNef1MaxHistoryCapacity = 32767u;
inline constexpr uint64_t kNef1NsPerSecond = UINT64_C(1000000000);

enum class Nef1SectionId : uint32_t {
    G = 0u,
    N = 1u,
    B = 2u,
    E = 3u,
    K = 4u,
    O = 5u,
    H = 6u,
    D = 7u,
    V = 8u,
};

enum class Nef1ClockKind : uint8_t {
    Visual = 0u,
};

enum class Nef1RecoveryPolicy : uint8_t {
    Restart = 0u,
    Continuous = 1u,
};

enum class Nef1SimMode : uint8_t {
    CpuOnly = 0u,
    Auto = 1u,
    ForceGpu = 2u,
};

enum class Nef1SpaceKind : uint8_t {
    World = 0u,
    Local = 1u,
};

enum class Nef1OutputKind : uint8_t {
    Quad = 0u,
    Trail = 1u,
};

enum class Nef1CatalogKind : uint16_t {
    Texture = 1u,
    Material = 5u,
    Effect = 6u,
};

enum Nef1PathBits : uint8_t {
    Nef1Path_None = 0u,
    Nef1Path_Cpu = 1u << 0u,
    Nef1Path_Analytic = 1u << 1u,
    Nef1Path_Compute = 1u << 2u,
    Nef1Path_AllKnown = Nef1Path_Cpu | Nef1Path_Analytic | Nef1Path_Compute,
};

enum Nef1FeatureBits : uint32_t {
    Nef1Feature_None = 0u,
    Nef1Feature_AlphaCurve = 1u << 0u,
    Nef1Feature_SpeedLimit = 1u << 1u,
    Nef1Feature_DeathInherit = 1u << 2u,
    Nef1Feature_TrailHistory = 1u << 3u,
    Nef1Feature_AllKnown = Nef1Feature_AlphaCurve | Nef1Feature_SpeedLimit | Nef1Feature_DeathInherit |
                           Nef1Feature_TrailHistory,
};

enum Nef1DataNeedBits : uint32_t {
    Nef1Need_None = 0u,
    Nef1Need_BirthIdTime = 1u << 0u,
    Nef1Need_MotionInit = 1u << 1u,
    Nef1Need_ParentDeathSnapshot = 1u << 2u,
    Nef1Need_TrailHistory = 1u << 3u,
    Nef1Need_AllKnown = Nef1Need_BirthIdTime | Nef1Need_MotionInit | Nef1Need_ParentDeathSnapshot |
                        Nef1Need_TrailHistory,
};

enum Nef1HistoryFlags : uint32_t {
    Nef1HistoryFlag_None = 0u,
    Nef1HistoryFlag_KeepTail = 1u << 0u,
    Nef1HistoryFlag_AllKnown = Nef1HistoryFlag_KeepTail,
};

// ============================================================================
// SHA-256 & Hex Helpers (Zero-STL, Self-Contained)
// ============================================================================

struct Sha256Digest {
    uint8_t bytes[32]{};

    [[nodiscard]] bool IsZero() const noexcept {
        uint8_t acc = 0u;
        for (size_t i = 0u; i < 32u; ++i) {
            acc |= bytes[i];
        }
        return acc == 0u;
    }

    [[nodiscard]] bool operator==(const Sha256Digest& other) const noexcept {
        return memcmp(bytes, other.bytes, 32u) == 0;
    }

    [[nodiscard]] bool operator!=(const Sha256Digest& other) const noexcept {
        return !(*this == other);
    }
};

[[nodiscard]] Sha256Digest ComputeSha256(Span<const uint8_t> data) noexcept;
[[nodiscard]] Sha256Digest ComputeSha256(StringView text) noexcept;

// Layout identity shared by the cooker and built-in platform burst adapters.
// It describes the dispatch ABI. Shader package digests remain separate.
inline constexpr uint32_t kNef1BurstLayoutV1 = 0x42525301u;
[[nodiscard]] inline Sha256Digest Nef1BurstLayoutDigest() noexcept {
    return ComputeSha256(StringView("NEF1/Burst/1:velocity.xy,limit,omega,size.xy,age,side,count:rgba8-pma"));
}
inline constexpr uint32_t kNef1TimedLayoutV1 = 0x54494d01u;
[[nodiscard]] inline Sha256Digest Nef1TimedLayoutDigest() noexcept {
    return ComputeSha256(StringView("NEF1/Timed/1:first,life,step,hz,velocity.xy,limit,omega,size.xy,side,"
                                    "capacity,expiry,spacing,width,keepTail:head,count,step,0:xy,width,birth:rgba8-pma"));
}
void FormatSha256Hex(const Sha256Digest& digest, char outHex[65]) noexcept;
[[nodiscard]] bool ParseSha256Hex(StringView hex, Sha256Digest& outDigest) noexcept;

// Strict 16-char lowercase non-zero hexadecimal AssetGUID parsing & formatting.
[[nodiscard]] bool ParseNef1GuidHex16(StringView hex, uint64_t& outGuid) noexcept;
void FormatNef1GuidHex16(uint64_t guid, char outHex[17]) noexcept;

// Overflow-safe integer step arithmetic for T_ns * stepHz / 1e9 (effect-cook.md §3.2).
// Computes q, r = divmod(timeNs * stepHz, 1_000_000_000).
// Returns false on invalid stepHz (== 0) or overflow.
[[nodiscard]] bool CheckedTimeNsDivMod(uint64_t timeNs, uint16_t stepHz, uint64_t& outQ, uint32_t& outR) noexcept;
[[nodiscard]] bool CheckedTimeNsToDueStep(uint64_t timeNs, uint16_t stepHz, uint64_t& outStep,
                                          uint32_t& outRemNs) noexcept;
[[nodiscard]] bool CheckedLifetimeNsToSteps(uint64_t lifetimeNs, uint16_t stepHz, uint64_t& outSteps) noexcept;

// ============================================================================
// Structured NEF1 Diagnostics
// ============================================================================

enum class Nef1DiagStage : uint8_t {
    None = 0u,
    Scan = 1u,
    Compile = 2u,
    Envelope = 3u,
    Structure = 4u,
    Semantic = 5u,
    Readback = 6u,
};

enum class Nef1DiagReason : uint16_t {
    None = 0u,
    SyntaxError = 1u,
    DuplicateKey = 2u,
    UnknownField = 3u,
    MissingRequiredField = 4u,
    InvalidSchemaVersion = 5u,
    InvalidGuid = 6u,
    GuidMismatch = 7u,
    InvalidNumericValue = 8u,
    NonIntegerNanoseconds = 9u,
    DuplicateEmitterId = 10u,
    MissingParentEmitter = 11u,
    SelfReference = 12u,
    DependencyCycle = 13u,
    CascadeDepthExceeded = 14u,
    ModuleDependencyOrderViolation = 15u,
    CurveEndpointInvalid = 16u,
    CurveNotStrictlyIncreasing = 17u,
    CurveQuantizationCollapse = 18u,
    CurveValueOutOfRange = 19u,
    OutputDuplicate = 20u,
    OutputMaterialKindMismatch = 21u,
    OutputTextureKindMismatch = 22u,
    OutputHistoryInvalid = 23u,
    OutputBlendSortConflict = 24u,
    OutputMissingTargetVariant = 25u,
    UnregisteredDependency = 26u,
    BudgetExceeded = 27u,
    EnvelopeTruncated = 28u,
    EnvelopeBadMagic = 29u,
    EnvelopeDigestMismatch = 30u,
    HeaderTruncated = 31u,
    HeaderBadMagic = 32u,
    HeaderUnsupportedVersion = 33u,
    HeaderUnknownFlags = 34u,
    SectionLayoutCorrupt = 35u,
    SpanOutOfBounds = 36u,
    SemanticMismatch = 37u,
    AllocationFailed = 38u,
};

[[nodiscard]] inline const char* Nef1DiagReasonName(Nef1DiagReason reason) noexcept {
    switch (reason) {
        case Nef1DiagReason::None: return "none";
        case Nef1DiagReason::SyntaxError: return "syntax_error";
        case Nef1DiagReason::DuplicateKey: return "duplicate_key";
        case Nef1DiagReason::UnknownField: return "unknown_field";
        case Nef1DiagReason::MissingRequiredField: return "missing_required_field";
        case Nef1DiagReason::InvalidSchemaVersion: return "invalid_schema_version";
        case Nef1DiagReason::InvalidGuid: return "invalid_guid";
        case Nef1DiagReason::GuidMismatch: return "guid_mismatch";
        case Nef1DiagReason::InvalidNumericValue: return "invalid_numeric_value";
        case Nef1DiagReason::NonIntegerNanoseconds: return "non_integer_nanoseconds";
        case Nef1DiagReason::DuplicateEmitterId: return "duplicate_emitter_id";
        case Nef1DiagReason::MissingParentEmitter: return "missing_parent_emitter";
        case Nef1DiagReason::SelfReference: return "self_reference";
        case Nef1DiagReason::DependencyCycle: return "dependency_cycle";
        case Nef1DiagReason::CascadeDepthExceeded: return "cascade_depth_exceeded";
        case Nef1DiagReason::ModuleDependencyOrderViolation: return "module_dependency_order_violation";
        case Nef1DiagReason::CurveEndpointInvalid: return "curve_endpoint_invalid";
        case Nef1DiagReason::CurveNotStrictlyIncreasing: return "curve_not_strictly_increasing";
        case Nef1DiagReason::CurveQuantizationCollapse: return "curve_quantization_collapse";
        case Nef1DiagReason::CurveValueOutOfRange: return "curve_value_out_of_range";
        case Nef1DiagReason::OutputDuplicate: return "output_duplicate";
        case Nef1DiagReason::OutputMaterialKindMismatch: return "output_material_kind_mismatch";
        case Nef1DiagReason::OutputTextureKindMismatch: return "output_texture_kind_mismatch";
        case Nef1DiagReason::OutputHistoryInvalid: return "output_history_invalid";
        case Nef1DiagReason::OutputBlendSortConflict: return "output_blend_sort_conflict";
        case Nef1DiagReason::OutputMissingTargetVariant: return "output_missing_target_variant";
        case Nef1DiagReason::UnregisteredDependency: return "unregistered_dependency";
        case Nef1DiagReason::BudgetExceeded: return "budget_exceeded";
        case Nef1DiagReason::EnvelopeTruncated: return "envelope_truncated";
        case Nef1DiagReason::EnvelopeBadMagic: return "envelope_bad_magic";
        case Nef1DiagReason::EnvelopeDigestMismatch: return "envelope_digest_mismatch";
        case Nef1DiagReason::HeaderTruncated: return "header_truncated";
        case Nef1DiagReason::HeaderBadMagic: return "header_bad_magic";
        case Nef1DiagReason::HeaderUnsupportedVersion: return "header_unsupported_version";
        case Nef1DiagReason::HeaderUnknownFlags: return "header_unknown_flags";
        case Nef1DiagReason::SectionLayoutCorrupt: return "section_layout_corrupt";
        case Nef1DiagReason::SpanOutOfBounds: return "span_out_of_bounds";
        case Nef1DiagReason::SemanticMismatch: return "semantic_mismatch";
        case Nef1DiagReason::AllocationFailed: return "allocation_failed";
    }
    return "unknown";
}

enum class Nef1WarningCode : uint16_t {
    None = 0u,
    CurveQuantizationDrift = 1u,
    BurstExceedsMaxParticles = 2u,
    HighLiveSlotCount = 3u,
    LargeHistoryFootprint = 4u,
    CascadeAmplificationHigh = 5u,
    ShortLifetimeSingleStep = 6u,
    AnalyticExcludedByFeature = 7u,
    ForceGpuWithoutBundledGpu = 8u,
    UnusedSpeedLimitSlack = 9u,
    HighOutputCountPerEmitter = 10u,
};

[[nodiscard]] inline const char* Nef1WarningCodeName(Nef1WarningCode code) noexcept {
    switch (code) {
        case Nef1WarningCode::None: return "none";
        case Nef1WarningCode::CurveQuantizationDrift: return "curve_quantization_drift";
        case Nef1WarningCode::BurstExceedsMaxParticles: return "burst_exceeds_max_particles";
        case Nef1WarningCode::HighLiveSlotCount: return "high_live_slot_count";
        case Nef1WarningCode::LargeHistoryFootprint: return "large_history_footprint";
        case Nef1WarningCode::CascadeAmplificationHigh: return "cascade_amplification_high";
        case Nef1WarningCode::ShortLifetimeSingleStep: return "short_lifetime_single_step";
        case Nef1WarningCode::AnalyticExcludedByFeature: return "analytic_excluded_by_feature";
        case Nef1WarningCode::ForceGpuWithoutBundledGpu: return "force_gpu_without_bundled_gpu";
        case Nef1WarningCode::UnusedSpeedLimitSlack: return "unused_speed_limit_slack";
        case Nef1WarningCode::HighOutputCountPerEmitter: return "high_output_count_per_emitter";
    }
    return "unknown";
}

struct Nef1AuthoringWarning {
    Nef1WarningCode code = Nef1WarningCode::None;
    uint32_t emitterId = 0u;
    uint32_t byteOffset = 0u;
    char fieldPath[128]{};
    char message[160]{};

    [[nodiscard]] StringView FieldPathView() const noexcept { return StringView(fieldPath, strlen(fieldPath)); }
    [[nodiscard]] StringView MessageView() const noexcept { return StringView(message, strlen(message)); }
};

struct Nef1Diagnostic {
    ErrorCode code = ErrorCode::Ok;
    Nef1DiagStage stage = Nef1DiagStage::None;
    Nef1DiagReason reason = Nef1DiagReason::None;
    uint16_t bodyVersion = 0u;
    uint64_t assetGuid = 0u;
    uint32_t emitterId = 0u;
    uint32_t emitterSourceIndex = UINT32_MAX;
    uint32_t badValue = 0u;
    uint32_t rowIndex = 0u;
    uint32_t byteOffset = 0u;
    FixedArray<uint32_t, kNef1MaxNodes + 1u> idChain{};
    uint32_t idChainCount = 0u;
    char fieldPath[128]{};
    char tableName[16]{};
    char message[160]{};

    void Reset() noexcept { *this = Nef1Diagnostic{}; }
    void SetFieldPath(StringView path) noexcept;
    void SetTableName(StringView table) noexcept;
    void SetMessage(StringView msg) noexcept;
    void PushChainId(uint32_t id) noexcept;
    [[nodiscard]] const char* ReasonName() const noexcept { return Nef1DiagReasonName(reason); }
    [[nodiscard]] StringView FieldPathView() const noexcept;
    [[nodiscard]] StringView TableNameView() const noexcept;
    [[nodiscard]] StringView MessageView() const noexcept;
};

// ============================================================================
// Decoded NEF1 v1 Table Structures
// ============================================================================

struct Nef1SectionRange {
    uint32_t offset = 0u;
    uint32_t count = 0u;
};

struct Nef1RowSpan {
    uint32_t first = 0u;
    uint32_t count = 0u;
};

struct Nef1Header {
    uint16_t bodyVersion = 0u;
    uint16_t headerSize = 0u;
    uint32_t totalBodyBytes = 0u;
    uint16_t sourceSchema = 0u;
    uint8_t qualityTier = 0u;
    uint8_t clock = 0u;
    uint64_t assetGuid = 0u;
    uint64_t defaultSeed = 0u;
    uint32_t variant = 0u;
    uint16_t stepHz = 0u;
    uint8_t mode = 0u;
    uint8_t recovery = 0u;
    uint32_t featureBits = 0u;
    uint32_t maxLiveSlots = 0u;
    uint32_t maxHistoryPoints = 0u;
    uint32_t maxParentEventsPerStep = 0u;
    uint32_t maxCascadeBirthRequestsPerStep = 0u;
    uint32_t reserved0 = 0u;
    FixedArray<Nef1SectionRange, kNef1SectionCount> sections{};
    uint64_t reserved1 = 0u;
};

struct Nef1GroupRow {
    uint32_t minEmitterId = 0u;
    uint16_t memberBitmap = 0u;
    uint8_t semanticCandidates = 0u;
    uint8_t bundledCandidates = 0u;
    uint32_t maxLiveSlots = 0u;
    uint32_t maxHistoryPoints = 0u;
    uint32_t maxParentEventsPerStep = 0u;
    uint32_t maxCascadeBirthRequestsPerStep = 0u;
};

struct Nef1NodeRow {
    uint32_t emitterId = 0u;
    uint16_t groupRow = 0u;
    uint8_t space = 0u;
    uint8_t featureBits = 0u;
    uint32_t maxParticles = 0u;
    uint32_t dataNeeds = 0u;
    uint64_t lifetimeNs = 0u;
    float sizeX = 8.0f;
    float sizeY = 8.0f;
    float velX = 0.0f;
    float velY = 0.0f;
    float angularVelocity = 0.0f;
    float speedLimit = 0.0f;
    Nef1RowSpan bursts{};
    Nef1RowSpan deathEdges{};
    Nef1RowSpan alphaKeys{};
    Nef1RowSpan outputs{};
};

struct Nef1BurstRow {
    uint64_t firstTimeNs = 0u;
    uint32_t count = 0u;
    uint32_t authoredOrder = 0u;
};

struct Nef1DeathEdgeRow {
    uint16_t parentNodeRow = 0u;
    uint16_t childNodeRow = 0u;
    uint32_t childCount = 0u;
    float inheritVelocity = 0.0f;
    uint32_t reserved = 0u;
};

struct Nef1AlphaKeyRow {
    float normalizedAge = 0.0f;
    float multiplier = 1.0f;
};

struct Nef1OutputRow {
    uint16_t nodeRow = 0u;
    uint8_t kind = 0u;
    uint8_t canvas = 0u;
    int32_t localOrder = 0;
    uint16_t materialDepRow = 0u;
    uint16_t textureDepRow = 0u;
    int32_t historyRow = -1;
    Nef1RowSpan variants{};
    uint16_t sortRule = 0u;
    uint16_t paramSource = 0u;
    uint32_t bundledCandidates = 0u;
};

struct Nef1HistoryRow {
    uint32_t capacity = 0u;
    uint32_t flags = 0u;
    uint64_t lifetimeNs = 0u;
    float spacing = 1.0f;
    float width = 2.0f;
};

// Both producer and consumer check the bounded reconstruction window. No
// frame delta, rounded seconds, or unvalidated variant metadata enters it.
struct Nef1TimedWindow {
    uint32_t first = 0u;
    uint32_t historyLife = 0u;
};

[[nodiscard]] inline bool ResolveTimedWindow(const Nef1NodeRow& node, const Nef1BurstRow& burst,
                                              const Nef1HistoryRow* history, uint16_t hz,
                                              Nef1TimedWindow& out) noexcept {
    uint64_t first = 0u, life = 0u, historyLife = 0u;
    uint32_t rem = 0u;
    constexpr uint64_t kMaxReplay = 4096u;
    if (burst.count != 1u || (!history && burst.firstTimeNs == 0u) ||
        !CheckedTimeNsToDueStep(burst.firstTimeNs, hz, first, rem) || first >= kMaxReplay ||
        !CheckedLifetimeNsToSteps(node.lifetimeNs, hz, life) || life > kMaxReplay - first) return false;
    if (history) {
        if (history->capacity < 2u || history->capacity > 256u ||
            !CheckedLifetimeNsToSteps(history->lifetimeNs, hz, historyLife) || historyLife > kMaxReplay ||
            ((history->flags & Nef1HistoryFlag_KeepTail) && historyLife - 1u > kMaxReplay - first - life)) {
            return false;
        }
    }
    out = {static_cast<uint32_t>(first), static_cast<uint32_t>(historyLife)};
    return true;
}

struct Nef1DepRow {
    uint64_t guid = 0u;
    uint32_t variant = 0u;
    uint16_t catalogKind = 0u;
    uint16_t reserved = 0u;
};

struct Nef1VariantRow {
    uint16_t outputRow = 0u;
    uint8_t pathBit = 0u;
    uint8_t reserved = 0u;
    uint32_t layoutId = 0u;
    Sha256Digest variantDigest{};
};

// ============================================================================
// Validated Immutable Runtime NEF1 Plan (Zero Host JSON / Zero RHI)
// ============================================================================

class Nef1Plan {
public:
    Nef1Plan() noexcept = default;
    ~Nef1Plan() = default;
    Nef1Plan(const Nef1Plan&) = delete;
    Nef1Plan& operator=(const Nef1Plan&) = delete;
    Nef1Plan(Nef1Plan&&) noexcept = default;
    Nef1Plan& operator=(Nef1Plan&&) noexcept = default;

    [[nodiscard]] bool IsValid() const noexcept { return m_valid && !m_nodes.IsEmpty() && !m_groups.IsEmpty(); }
    [[nodiscard]] const Nef1Header& Header() const noexcept { return m_header; }
    [[nodiscard]] Span<const Nef1GroupRow> Groups() const noexcept { return m_groups.AsSpan(); }
    [[nodiscard]] Span<const Nef1NodeRow> Nodes() const noexcept { return m_nodes.AsSpan(); }
    [[nodiscard]] Span<const Nef1BurstRow> Bursts() const noexcept { return m_bursts.AsSpan(); }
    [[nodiscard]] Span<const Nef1DeathEdgeRow> DeathEdges() const noexcept { return m_deathEdges.AsSpan(); }
    [[nodiscard]] Span<const Nef1AlphaKeyRow> AlphaKeys() const noexcept { return m_alphaKeys.AsSpan(); }
    [[nodiscard]] Span<const Nef1OutputRow> Outputs() const noexcept { return m_outputs.AsSpan(); }
    [[nodiscard]] Span<const Nef1HistoryRow> Histories() const noexcept { return m_histories.AsSpan(); }
    [[nodiscard]] Span<const Nef1DepRow> Deps() const noexcept { return m_deps.AsSpan(); }
    [[nodiscard]] Span<const Nef1VariantRow> Variants() const noexcept { return m_variants.AsSpan(); }
    [[nodiscard]] const Sha256Digest& BodySha256() const noexcept { return m_bodySha256; }
    [[nodiscard]] const Sha256Digest& EnvelopeSha256() const noexcept { return m_envelopeSha256; }
    [[nodiscard]] uint64_t PlanDigest64() const noexcept { return m_planDigest64; }

    [[nodiscard]] const Nef1NodeRow* FindNodeByEmitterId(uint32_t emitterId,
                                                         uint32_t* outRow = nullptr) const noexcept {
        for (size_t i = 0u; i < m_nodes.Size(); ++i) {
            if (m_nodes.Data()[i].emitterId == emitterId) {
                if (outRow != nullptr) {
                    *outRow = static_cast<uint32_t>(i);
                }
                return &m_nodes.Data()[i];
            }
        }
        return nullptr;
    }

    // Deterministic piecewise-linear alpha curve evaluation for a node row.
    [[nodiscard]] float EvaluateNodeAlpha(uint32_t nodeRow, float normalizedAge) const noexcept;

private:
    friend Result<Nef1Plan> ValidateAndReadNef1Body(Span<const uint8_t> body, AllocatorContext allocator,
                                                    Nef1Diagnostic* outDiag) noexcept;
    friend Result<Nef1Plan> ValidateAndReadNef1Envelope(Span<const uint8_t> nbl1Blob, AllocatorContext allocator,
                                                        const Sha256Digest* expectedEnvelopeSha256,
                                                        Nef1Diagnostic* outDiag) noexcept;

    bool m_valid = false;
    Nef1Header m_header{};
    Array<Nef1GroupRow> m_groups;
    Array<Nef1NodeRow> m_nodes;
    Array<Nef1BurstRow> m_bursts;
    Array<Nef1DeathEdgeRow> m_deathEdges;
    Array<Nef1AlphaKeyRow> m_alphaKeys;
    Array<Nef1OutputRow> m_outputs;
    Array<Nef1HistoryRow> m_histories;
    Array<Nef1DepRow> m_deps;
    Array<Nef1VariantRow> m_variants;
    Sha256Digest m_bodySha256{};
    Sha256Digest m_envelopeSha256{};
    uint64_t m_planDigest64 = 0u;
};

// Runtime read-only structural + semantic validator & reader for raw NEF1 body bytes.
[[nodiscard]] Result<Nef1Plan> ValidateAndReadNef1Body(Span<const uint8_t> body, AllocatorContext allocator,
                                                       Nef1Diagnostic* outDiag = nullptr) noexcept;

// Runtime read-only validator & reader for NBL1-enveloped NEF1 bytes (with optional outer SHA-256 verification).
[[nodiscard]] Result<Nef1Plan> ValidateAndReadNef1Envelope(Span<const uint8_t> nbl1Blob, AllocatorContext allocator,
                                                           const Sha256Digest* expectedEnvelopeSha256 = nullptr,
                                                           Nef1Diagnostic* outDiag = nullptr) noexcept;

// ============================================================================
// Deterministic NEF1 Peak Memory Budget & Per-Tier Path Estimator
// (Foundation-only; shared by runtime plan selection & host preflight CLI)
// ============================================================================

inline constexpr uint64_t kNef1CpuParticleSlotBytes = 64u;
inline constexpr uint64_t kNef1CpuCompactionScratchBytes = 8u;
inline constexpr uint64_t kNef1CpuQuadUploadBytes = 48u;
inline constexpr uint64_t kNef1CpuTrailPointBytes = 24u;
inline constexpr uint64_t kNef1CpuTrailUploadPerPointBytes = 88u; // 2*32B vertices + 6*4B indices
inline constexpr uint64_t kNef1CpuDeathSnapshotBytes = 32u;

inline constexpr uint64_t kNef1AnalyticBirthRecordBytes = 64u;
inline constexpr uint64_t kNef1AnalyticUniformBytes = 160u; // 128B frame + 32B viewport
inline constexpr uint64_t kNef1AnalyticCurveRowBytes = 1024u; // 256 * f32

inline constexpr uint64_t kNef1ComputePageHeaderBytes = 64u;
inline constexpr uint64_t kNef1ComputeParticleSlotBytes = 60u; // Base resident SoA layout
inline constexpr uint64_t kNef1ComputePageAlignBytes = 256u;
inline constexpr uint64_t kNef1ComputeEventRecordBytes = 32u;
inline constexpr uint64_t kNef1ComputeBirthRequestBytes = 32u;
inline constexpr uint64_t kNef1ComputeTrailPointBytes = 32u;
inline constexpr uint64_t kNef1ComputeIndirectEntryBytes = 20u;

[[nodiscard]] inline const char* Nef1PathBitName(uint8_t pathBit) noexcept {
    switch (pathBit) {
        case Nef1Path_Cpu: return "cpu";
        case Nef1Path_Analytic: return "analytic";
        case Nef1Path_Compute: return "compute";
        default: return "none";
    }
}

[[nodiscard]] inline const char* Nef1QualityTierName(uint8_t tier) noexcept {
    switch (tier) {
        case 0u: return "high";
        case 1u: return "medium";
        case 2u: return "low";
        case 3u: return "minimal";
        default: return "unknown";
    }
}

[[nodiscard]] inline const char* Nef1SimModeName(uint8_t mode) noexcept {
    switch (mode) {
        case static_cast<uint8_t>(Nef1SimMode::CpuOnly): return "cpu_only";
        case static_cast<uint8_t>(Nef1SimMode::Auto): return "auto";
        case static_cast<uint8_t>(Nef1SimMode::ForceGpu): return "force_gpu";
        default: return "unknown";
    }
}

struct Nef1GroupBudgetEstimate {
    uint32_t groupRow = 0u;
    uint32_t minEmitterId = 0u;
    uint16_t memberBitmap = 0u;
    uint32_t nodeCount = 0u;
    uint32_t quadOutputCount = 0u;
    uint32_t trailOutputCount = 0u;
    uint32_t alphaCurveCount = 0u;
    uint32_t maxLiveSlots = 0u;
    uint32_t maxHistoryPoints = 0u;
    uint32_t maxParentEventsPerStep = 0u;
    uint32_t maxCascadeBirthRequestsPerStep = 0u;
    uint8_t semanticCandidates = 0u;
    uint8_t bundledCandidates = 0u;
    uint64_t peakCpuBytes = 0u;
    uint64_t peakAnalyticBytes = 0u;
    uint64_t peakComputeBytes = 0u;
};

struct Nef1TierPathRecommendation {
    uint8_t qualityTier = 0u;
    uint32_t scaledLiveSlots = 0u;
    uint32_t scaledHistoryPoints = 0u;
    uint64_t estimatedCpuBytes = 0u;
    uint64_t estimatedAnalyticBytes = 0u;
    uint64_t estimatedComputeBytes = 0u;
    FixedArray<uint8_t, kNef1MaxNodes> recommendedGroupPaths{};
    bool allGroupsSatisfied = false;
};

struct Nef1BudgetReport {
    bool valid = false;
    uint64_t assetGuid = 0u;
    uint16_t stepHz = 0u;
    uint8_t simMode = 0u;
    uint8_t qualityTier = 0u;
    uint32_t emitterCount = 0u;
    uint32_t groupCount = 0u;
    uint32_t outputCount = 0u;
    uint32_t deathEdgeCount = 0u;
    uint32_t totalMaxLiveSlots = 0u;
    uint32_t totalMaxHistoryPoints = 0u;
    uint32_t totalMaxParentEventsPerStep = 0u;
    uint32_t totalMaxCascadeBirthRequestsPerStep = 0u;
    uint64_t peakCpuBytes = 0u;
    uint64_t peakAnalyticBytes = 0u;
    uint64_t peakComputeBytes = 0u;
    uint64_t planBodyBytes = 0u;
    FixedArray<Nef1GroupBudgetEstimate, kNef1MaxNodes> groups{};
    FixedArray<Nef1TierPathRecommendation, 4u> tierRecommendations{};
};

// Computes deterministic peak CPU/Analytic/Compute memory estimates and per-tier recommended paths.
[[nodiscard]] Nef1BudgetReport EstimateNef1PlanBudget(const Nef1Plan& plan) noexcept;

} // namespace nova::vfx

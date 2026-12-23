#pragma once

#include <stddef.h>
#include <stdint.h>

#include "device/rhi_types.hpp"
#include "material_pipeline_registry.hpp"
#include "memory/allocator.hpp"
#include "sequence/array.hpp"
#include "sequence/error.hpp"
#include "sequence/fixed_array.hpp"
#include "sequence/span.hpp"
#include "text/string_view.hpp"

namespace nova::runtime2d::presentation {

// Frozen protocol limits per docs/architecture/presentation/asset-catalog.md & PRESENTATION_ACCEPTANCE.md (V00, V17).
inline constexpr uint32_t kNpacMagic = 0x4341504Eu; // "NPAC" little-endian
inline constexpr uint16_t kNpacMajorV1 = 1u;
inline constexpr uint16_t kNpacMinorV1 = 0u;
inline constexpr size_t kNpacHeaderBytes = 32u;
inline constexpr size_t kNpacRecordBytes = 80u;
inline constexpr uint32_t kNpacMaxRecords = 16384u;
inline constexpr uint32_t kNpacMaxEdges = 1048576u;
inline constexpr uint32_t kNpacMaxEdgesPerRow = 4096u;
inline constexpr size_t kNpacMaxCatalogBytes = 32u * 1024u * 1024u;
inline constexpr uint64_t kNpacMaxPayloadBytes = UINT64_C(1024) * 1024u * 1024u;

inline constexpr uint32_t kV17MaxSceneOps = 1024u;
inline constexpr uint32_t kV17MaxUiOps = 256u;
inline constexpr uint32_t kV17MaxVfxOps = 64u;
inline constexpr uint32_t kV17MaxTotalEncodedOps = 2048u;

enum class PresentationAssetKind : uint16_t {
    Invalid = 0u,
    Nrg1Texture = 1u,
    Nat2Atlas = 2u,
    Nsm1SpriteMap = 3u,
    NptrPrefabTree = 4u,
    Material = 5u,
    Nef1Effect = 6u,
    Mesh = 7u,
    Spn1Spine = 8u,
};

enum class EffectExecutionMode : uint8_t {
    Auto = 0u,
    CpuOnly = 1u,
    ForceGpu = 2u,
};

enum class EffectResolvedPlan : uint8_t {
    Rejected = 0u,
    CpuReference = 1u,
    AnalyticGpu = 2u,
    ComputeGpu = 3u,
};

// P24 enhanced profile routing draw mode & explicit rejection taxonomy (zero STL).
enum class EnhancedComputeDrawMode : uint8_t {
    None = 0u,
    DirectInstanced = 1u,
    SingleIndexedIndirect = 2u,
};

enum class EnhancedRoutingRejectReason : uint8_t {
    None = 0u,
    UnsupportedBackend = 1u,
    ComputeDisabledByProfile = 2u,
    ComputeNotVerified = 3u,
    MissingAsyncReceipt = 4u,
    RecoveryHistoryUnbounded = 5u,
    MissingComputeVariant = 6u,
    NoEquivalentPath = 7u,
    SpineDisabledByProfile = 8u,
    SpineBridgeUnavailable = 9u,
    SpineVersionMismatch = 10u,
    SpineAtlasPageMissing = 11u,
    SpineOfficialVendorNotAdmitted = 12u,
    DeviceLost = 13u,
    InvalidConfig = 14u,
    TamperedCapability = 15u,
};

// Explicit quality tier matching P22 quality.md & V12 (0=Minimal, 1=Low, 2=Medium, 3=High).
enum class PresentationQualityTier : uint8_t {
    Minimal = 0u,
    Low = 1u,
    Medium = 2u,
    High = 3u,
};

inline constexpr uint32_t kMaxEnhancedRoutingGroups = 16u;

enum class DivergenceStage : uint8_t {
    None = 0u,
    ConfirmedEvents = 1u,
    PoseAnchors = 2u,
    BirthDeathTrace = 3u,
    OrderedSegments = 4u,
    DeviceCommands = 5u,
    ReadbackHit = 6u,
    Retirement = 7u,
};

enum class StagedCommandKind : uint8_t {
    Scene = 0u,
    Ui = 1u,
    Vfx = 2u,
    Camera = 3u,
};

struct AssetGuid64 {
    uint64_t value = 0u;

    [[nodiscard]] constexpr bool IsValid() const noexcept { return value != 0u; }
    [[nodiscard]] constexpr uint32_t High() const noexcept { return static_cast<uint32_t>(value >> 32u); }
    [[nodiscard]] constexpr uint32_t Low() const noexcept { return static_cast<uint32_t>(value & UINT64_C(0xFFFFFFFF)); }
    [[nodiscard]] static constexpr AssetGuid64 FromHiLo(uint32_t high, uint32_t low) noexcept {
        return AssetGuid64{(static_cast<uint64_t>(high) << 32u) | static_cast<uint64_t>(low)};
    }
    [[nodiscard]] constexpr bool operator==(const AssetGuid64& other) const noexcept { return value == other.value; }
    [[nodiscard]] constexpr bool operator!=(const AssetGuid64& other) const noexcept { return value != other.value; }
};

struct PresentationProfileConfig {
    bool explicitEmptyCatalog = false;
    bool enableSpine = false;
    bool enableCompute = false; // P23 common subset keeps Compute disabled; P24 unlocks verified Compute.
    bool shippingProfile = false;
    LayoutDigest32 expectedApiSchemaSha256{};
    LayoutDigest32 expectedShaderPackageSha256{};
    LayoutDigest32 expectedOpTableSha256{};
};

struct NpacRecordInfo {
    AssetGuid64 guid{};
    uint32_t variant = 0u;
    PresentationAssetKind kind = PresentationAssetKind::Invalid;
    uint16_t bodyVersion = 0u;
    uint64_t contentVersion = 0u;
    uint64_t payloadOffset = 0u;
    uint32_t payloadBytes = 0u;
    uint32_t edgeStart = 0u;
    uint32_t edgeCount = 0u;
    LayoutDigest32 recordSha256{};
    LayoutDigest32 closureSha256{};
    bool isRoot = false;
};

struct StagedPresentationCommand {
    StagedCommandKind kind = StagedCommandKind::Scene;
    uint64_t targetWorldKey = 0u;
    uint32_t localSlot = 0u;
    AssetGuid64 assetGuid{};
    uint32_t assetVariant = 0u;
    bool requiresDeclaredAsset = false;
    uint32_t payloadHash32 = 0u;
};

struct ConfirmedFactRecord {
    uint64_t sessionId = 0u;
    uint64_t worldKey = 0u;
    uint64_t tick = 0u;
    uint32_t ordinal = 0u;
    StagedCommandKind kind = StagedCommandKind::Scene;
    AssetGuid64 assetGuid{};
    uint32_t payloadHash32 = 0u;
};

struct BatchCommitReceipt {
    bool committed = false;
    uint32_t firstErrorIndex = 0u;
    ErrorCode firstErrorCode = ErrorCode::Ok;
    uint32_t acceptedSceneOps = 0u;
    uint32_t acceptedUiOps = 0u;
    uint32_t acceptedVfxOps = 0u;
    uint32_t acceptedCameraOps = 0u;
    uint64_t logicFingerprint = 0u;
    uint32_t presentationFactsConsumed = 0u;
    uint32_t presentationPoolDrops = 0u;
};

struct FirstDivergenceReport {
    DivergenceStage stage = DivergenceStage::None;
    AssetGuid64 sourceAsset{};
    uint64_t componentKey = 0u;
    uint32_t playGeneration = 0u;
    uint32_t localStep = 0u;
    uint32_t viewportId = 0u;
    uint32_t deviceGeneration = 0u;
    uint64_t expectedDigest = 0u;
    uint64_t actualDigest = 0u;

    [[nodiscard]] constexpr bool HasDivergence() const noexcept { return stage != DivergenceStage::None; }
};

// P24 enhanced routing capabilities (per-device empirical capability snapshot).
struct EnhancedRoutingCapabilities {
    bool backendSupportsCompute = false; // False for WebGL2, GLES3, Headless/Null; true for D3D12/Metal/Vulkan.
    bool hasComputeAndStorage = false;
    bool hasVertexStorageRead = false;
    bool computePipelinesVerified = false;
    bool hasAsyncCompletionReceipt = false;
    bool supportsSingleDrawIndexedIndirect = false; // Probed independently; NEVER inferred from MultiDrawIndirect.
    bool hasAnalyticGpu = false;
    bool analyticPipelinesVerified = false;
    bool spineBridgeAvailable = false;
    bool officialSpineVendorAdmitted = false; // False for MockPrivateBridge; never spoof official Spine 4.2 V15.
    uint16_t spineMajor = 0u;
    uint16_t spineMinor = 0u;
    bool deviceLost = false;
    // Optional explicit backend/profile tags for tamper/spoofing cross-checks (Auto/Invalid skips tag check).
    rhi::BackendType backend = rhi::BackendType::Auto;
    rhi::GraphicsProfile graphicsProfile = rhi::GraphicsProfile::Invalid;
};

struct EnhancedGroupRoutingInput {
    uint32_t groupId = 0u;
    bool analyticEligible = false;
    bool requiresStatefulOrCascade = false;
    bool requiresTrailHistory = false;
    bool hasAnalyticVariant = false;
    bool hasComputeVariant = false;
    bool hasCpuEquivalent = true;
    bool requiresContinuousRecovery = true;
    bool recoveryHistoryBounded = true;
    bool requiredForEffect = true;
};

struct EnhancedEffectRoutingRequest {
    AssetGuid64 assetGuid{};
    EffectExecutionMode requestedMode = EffectExecutionMode::Auto;
    Span<const EnhancedGroupRoutingInput> groups{};
    AssetGuid64 explicitFallbackAssetGuid{};
    bool allowFallbackSwitch = false;
    bool fallbackSupportsCpu = false;
    bool fallbackSupportsAnalyticGpu = false;
    bool fallbackSupportsCompute = false;
    bool requiresSpine = false;
    uint16_t requiredSpineMajor = 4u;
    uint16_t requiredSpineMinor = 2u;
    bool spinePagesReady = true;
    bool requireOfficialSpineVendor = false;
};

struct EnhancedGroupRoutingDecision {
    uint32_t groupId = 0u;
    EffectResolvedPlan selectedPlan = EffectResolvedPlan::Rejected;
    EnhancedComputeDrawMode drawMode = EnhancedComputeDrawMode::None;
    EnhancedRoutingRejectReason computeExclusion = EnhancedRoutingRejectReason::None;
    bool fellBackToCpu = false;
};

struct EnhancedEffectRoutingReport {
    bool accepted = false;
    AssetGuid64 activeAssetGuid{};
    bool usedFallbackAsset = false;
    bool preservePreviousInstance = true;
    bool anyGroupExecutedCompute = false;
    bool liveComputeHardwareVerified = false; // Always false unless independently captured on real GPU hardware.
    bool officialSpineVendorAdmitted = false;
    ErrorCode errorCode = ErrorCode::Ok;
    EnhancedRoutingRejectReason rejectReason = EnhancedRoutingRejectReason::None;
    uint32_t groupCount = 0u;
    FixedArray<EnhancedGroupRoutingDecision, kMaxEnhancedRoutingGroups> groupDecisions{};
};

// Quality-tier switch + replay budget result (V12 / P24).
// Adjusts visual emission count / state bytes on replay while leaving HeadlessLogicFingerprint() untouched.
struct QualityTierEffectBudget {
    PresentationQualityTier tier = PresentationQualityTier::High;
    uint32_t baseMaxParticles = 0u;
    uint32_t scaledMaxParticles = 0u;
    uint32_t baseBurstCount = 0u;
    uint32_t scaledBurstCount = 0u;
    uint32_t emissionScalePercent = 100u;
    uint64_t estimatedStateBytes = 0u;
    EffectResolvedPlan resolvedPlan = EffectResolvedPlan::Rejected;
    EnhancedComputeDrawMode drawMode = EnhancedComputeDrawMode::None;
};

// Anti-spoofing verification record proving Compute output was genuinely consumed by draw stage (P24 / V01).
struct ComputeDrawConsumptionEvidence {
    rhi::BackendType declaredBackend = rhi::BackendType::Null;
    rhi::BackendType actualBackend = rhi::BackendType::Null;
    EffectResolvedPlan claimedPlan = EffectResolvedPlan::Rejected;
    EffectResolvedPlan actualPlan = EffectResolvedPlan::Rejected;
    EnhancedComputeDrawMode drawMode = EnhancedComputeDrawMode::None;
    uint32_t computeDispatchCount = 0u;
    uint32_t indirectDrawCount = 0u;
    uint32_t directDrawCount = 0u;
    bool storageBarrierVerified = false;
    bool drawConsumesWrittenStatePage = false;
    bool indirectArgsVerified = false;
    bool cpuSyncReadbackDriven = false;
    uint64_t renderedPixelHash = 0u;
    uint64_t deviceGeneration = 0u;
};

// Validates that Compute capabilities are internally consistent and not spoofed/tampered.
[[nodiscard]] Result<void> ValidateEnhancedRoutingCapabilities(const EnhancedRoutingCapabilities& caps) noexcept;

// Scales an effect's visual emission budget deterministically for a quality tier switch + replay.
[[nodiscard]] Result<QualityTierEffectBudget> ComputeQualityTierEffectBudget(
    PresentationQualityTier tier, uint32_t baseMaxParticles, uint32_t baseBurstCount, bool criticalVisibility,
    EffectResolvedPlan resolvedPlan, EnhancedComputeDrawMode drawMode = EnhancedComputeDrawMode::None) noexcept;

// Validates a real Compute->Draw consumption record and rejects CPU/Analytic spoofing or disconnected draws.
[[nodiscard]] Result<void> ValidateComputeDrawConsumptionEvidence(
    const ComputeDrawConsumptionEvidence& evidence) noexcept;

// Pure zero-STL SHA-256 (FIPS 180-4) for NPAC catalog, record, and closure digest verification.
[[nodiscard]] LayoutDigest32 ComputeSha256(Span<const uint8_t> data) noexcept;

// Parses a 64-character lowercase/uppercase hex SHA-256 digest into LayoutDigest32.
[[nodiscard]] bool ParseSha256Hex(StringView hex64, LayoutDigest32& out) noexcept;

// Checks project configuration JSON text for retired ADR-0020 animation fields.
[[nodiscard]] Result<void> CheckNoRetiredAnimationFields(StringView configTextUtf8) noexcept;

// Validates encoded Nano/script op-table capacity (4 categories <= 2048; 2049th rejected with count unchanged).
[[nodiscard]] Result<uint32_t> ValidateEncodedOpTableCapacity(uint32_t sceneCount, uint32_t uiCount, uint32_t vfxCount,
                                                              uint32_t cameraCount) noexcept;

// Compares 7-stage frame-walkthrough digests and returns the earliest divergence.
[[nodiscard]] FirstDivergenceReport CompareStageDigests(const FixedArray<uint64_t, 7>& expectedDigests,
                                                        const FixedArray<uint64_t, 7>& actualDigests,
                                                        AssetGuid64 sourceAsset = {}, uint64_t componentKey = 0u,
                                                        uint32_t playGeneration = 0u, uint32_t localStep = 0u,
                                                        uint32_t viewportId = 0u,
                                                        uint32_t deviceGeneration = 0u) noexcept;

[[nodiscard]] Result<EffectResolvedPlan> ResolveEffectPlan(const PresentationProfileConfig& profile,
                                                              EffectExecutionMode mode, bool hasDependencyGroup,
                                                              bool hasAnalyticPlan) noexcept;

// P23 formal presentation assembly coordinator (common subset: explicit empty catalog, NPAC v1 validation,
// TD-019 per-material pipeline registry, V17 batch/fact-commit separation, and ForceGpu rejection while Compute off).
class PresentationAssemblySession {
public:
    PresentationAssemblySession() noexcept = default;
    ~PresentationAssemblySession() = default;
    PresentationAssemblySession(const PresentationAssemblySession&) = delete;
    PresentationAssemblySession& operator=(const PresentationAssemblySession&) = delete;

    [[nodiscard]] Result<void> Initialize(AllocatorContext allocator, const PresentationProfileConfig& config) noexcept;
    void Shutdown() noexcept;

    // TD-025 / P24: Atomically updates formal runtime feature switches (enableSpine, enableCompute,
    // explicitEmptyCatalog, expected SHA-256 digests) without wiping active mounted catalog or logic fingerprint.
    // Fails closed if attempting to disable Spine while SPN1 records are currently mounted.
    [[nodiscard]] Result<void> ConfigureRuntimeProfile(const PresentationProfileConfig& config) noexcept;
    [[nodiscard]] const PresentationProfileConfig& ActiveProfileConfig() const noexcept { return m_config; }

    [[nodiscard]] bool IsInitialized() const noexcept { return m_initialized; }
    [[nodiscard]] bool IsExplicitEmptyCatalog() const noexcept { return m_activeEmptyCatalog; }
    [[nodiscard]] bool HasResidentExtensionPools() const noexcept { return m_residentExtensionPools > 0u; }
    [[nodiscard]] uint32_t ResidentExtensionPoolCount() const noexcept { return m_residentExtensionPools; }
    [[nodiscard]] uint64_t ActiveMountEpoch() const noexcept { return m_mountEpoch; }
    [[nodiscard]] LayoutDigest32 ActiveCatalogSha256() const noexcept { return m_activeCatalogSha256; }
    [[nodiscard]] Span<const NpacRecordInfo> ActiveRecords() const noexcept { return m_activeRecords.AsSpan(); }

    // V00: Mount an explicit empty catalog (zero Spine deps, zero resident extension pools).
    [[nodiscard]] Result<void> MountExplicitEmptyCatalog() noexcept;

    // V00/V09/V17: Validate and atomically mount an NPAC v1 catalog + payload in an isolated candidate scope.
    // On ANY validation error (mismatch, cycle, broken last dep, SPN1 disabled), active state is preserved untouched.
    [[nodiscard]] Result<void> MountCandidateCatalog(Span<const uint8_t> catalogBytes,
                                                     Span<const uint8_t> payloadBytes,
                                                     const LayoutDigest32& apiSchemaSha256,
                                                     const LayoutDigest32& shaderPackageSha256,
                                                     const LayoutDigest32& opTableSha256) noexcept;

    // Look up a declared root asset by full 64-bit (high, low) AssetGUID (rejects zero GUID).
    [[nodiscard]] Result<NpacRecordInfo> LookupRootByGuidHiLo(uint32_t high, uint32_t low,
                                                              uint32_t variant = 0u) const noexcept;

    // P23.b: Select execution plan respecting common-subset boundary (Compute closed in P23; ForceGpu rejected).
    [[nodiscard]] Result<EffectResolvedPlan> SelectEffectExecutionPlan(EffectExecutionMode mode,
                                                                       bool hasDependencyGroup,
                                                                       bool hasAnalyticPlan) const noexcept;

    // P24: Full per-dependency-group enhanced routing across Auto / CpuOnly / ForceGpu,
    // explicit fallback assets, Compute capability/receipt/recovery gating, and Spine admission gate.
    // Never marks CPU fallback as Compute execution (liveComputeHardwareVerified remains false).
    [[nodiscard]] Result<EnhancedEffectRoutingReport> EvaluateEnhancedEffectRouting(
        const EnhancedEffectRoutingRequest& req, const EnhancedRoutingCapabilities& caps) const noexcept;

    // V17 + P23.b: Atomic fixed-step batch validation & fact commit (separated from presentation pool capacity).
    // If any command exceeds category/total limits or fails validation, ZERO prefix is published.
    // Display pool exhaustion NEVER alters HeadlessLogicFingerprint().
    [[nodiscard]] Result<BatchCommitReceipt> CommitFixedStepBatch(
        uint64_t sessionId, uint64_t worldKey, uint64_t tick, Span<const StagedPresentationCommand> commands,
        bool displayPoolFull = false) noexcept;

    // Presentation-side idempotent consumption of committed facts (repaints / retries never duplicate facts).
    [[nodiscard]] uint32_t ConsumePendingPresentationFacts(bool displayPoolFull = false) noexcept;

    // Call only after atomic world replacement. Tick ordering and unpublished facts
    // belong to one world. Mounted resources, counters and session digest survive.
    void ResetWorldTimeline() noexcept {
        m_pendingFacts.Clear();
        m_lastCommittedTick = 0u;
        m_lastConsumedTick = 0u;
    }

    [[nodiscard]] uint64_t HeadlessLogicFingerprint() const noexcept { return m_logicFingerprint; }
    [[nodiscard]] uint64_t CommittedStepCount() const noexcept { return m_committedSteps; }
    [[nodiscard]] uint64_t LastCommittedTick() const noexcept { return m_lastCommittedTick; }
    [[nodiscard]] uint64_t TotalFactsCommitted() const noexcept { return m_totalFactsCommitted; }
    [[nodiscard]] uint64_t TotalFactsConsumedByPresentation() const noexcept { return m_totalFactsConsumed; }
    [[nodiscard]] uint64_t TotalPresentationPoolDrops() const noexcept { return m_totalPresentationPoolDrops; }

    [[nodiscard]] MaterialPipelineRegistry& Materials() noexcept { return m_materials; }
    [[nodiscard]] const MaterialPipelineRegistry& Materials() const noexcept { return m_materials; }

private:
    friend struct StagedCatalogCandidate;
    // Owner-thread commit. The isolated session has already mounted one complete candidate
    // with the same allocator. Keep this session's material registry and fact timeline.
    void PublishPreparedCatalog(PresentationAssemblySession&& prepared) noexcept;

    AllocatorContext m_allocator{};
    PresentationProfileConfig m_config{};
    MaterialPipelineRegistry m_materials{};
    Array<NpacRecordInfo> m_activeRecords;
    Array<ConfirmedFactRecord> m_pendingFacts;
    LayoutDigest32 m_activeCatalogSha256{};
    uint64_t m_mountEpoch = 0u;
    uint32_t m_residentExtensionPools = 0u;
    bool m_activeEmptyCatalog = false;
    bool m_initialized = false;

    uint64_t m_logicFingerprint = UINT64_C(0xCBF29CE484222325);
    uint64_t m_committedSteps = 0u;
    uint64_t m_lastCommittedTick = 0u;
    uint64_t m_lastConsumedTick = 0u;
    uint64_t m_totalFactsCommitted = 0u;
    uint64_t m_totalFactsConsumed = 0u;
    uint64_t m_totalPresentationPoolDrops = 0u;
};

} // namespace nova::runtime2d::presentation

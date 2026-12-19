#pragma once

#include <math.h>
#include <stddef.h>
#include <stdint.h>

#include "presentation_telemetry.hpp"
#include "sequence/error.hpp"
#include "sequence/fixed_array.hpp"
#include "sequence/span.hpp"

namespace nova::presentation::quality {

// Presentation content quality tiers (docs/architecture/presentation/quality.md §1).
// Ordered from highest quality (0) to lowest quality (3).
enum class QualityTier : uint8_t {
    High = 0,
    Medium = 1,
    Low = 2,
    Minimal = 3,
    Count = 4,
};

[[nodiscard]] constexpr bool IsValidQualityTier(QualityTier tier) noexcept {
    return static_cast<uint8_t>(tier) < static_cast<uint8_t>(QualityTier::Count);
}

[[nodiscard]] constexpr const char* QualityTierName(QualityTier tier) noexcept {
    switch (tier) {
        case QualityTier::High:
            return "High";
        case QualityTier::Medium:
            return "Medium";
        case QualityTier::Low:
            return "Low";
        case QualityTier::Minimal:
            return "Minimal";
        case QualityTier::Count:
            return "Count";
    }
    return "Unknown";
}

// High(0) > Medium(1) > Low(2) > Minimal(3) in visual fidelity.
[[nodiscard]] constexpr bool IsHigherQuality(QualityTier a, QualityTier b) noexcept {
    return static_cast<uint8_t>(a) < static_cast<uint8_t>(b);
}

// Returns the lower-quality (higher numeric index) tier between requested and ceiling.
[[nodiscard]] constexpr QualityTier ClampTierByCeiling(QualityTier requested, QualityTier ceiling) noexcept {
    return (static_cast<uint8_t>(requested) > static_cast<uint8_t>(ceiling)) ? requested : ceiling;
}

[[nodiscard]] constexpr QualityTier StepTierDown(QualityTier tier) noexcept {
    const uint8_t idx = static_cast<uint8_t>(tier);
    if (idx + 1u < static_cast<uint8_t>(QualityTier::Count)) {
        return static_cast<QualityTier>(idx + 1u);
    }
    return QualityTier::Minimal;
}

[[nodiscard]] constexpr QualityTier StepTierUp(QualityTier tier) noexcept {
    const uint8_t idx = static_cast<uint8_t>(tier);
    if (idx > 0u) {
        return static_cast<QualityTier>(idx - 1u);
    }
    return QualityTier::High;
}

// VFX 4-tier scaling & override table (docs/architecture/presentation/quality.md §1).
struct VfxTierScalingBase {
    uint32_t maxParticles = 128u;
    float spawnRatePerSec = 40.0f;
    uint32_t burstCount = 9u;
    bool ribbonEnabled = true;
};

struct VfxTierOverrideSpec {
    bool configured = false;
    uint32_t explicitMaxParticles = 0u;
    bool hasRateScale = false;
    float rateScale = 1.0f;
    bool hasBurstScale = false;
    float burstScale = 1.0f;
    bool hasRibbonOverride = false;
    bool ribbonEnabled = false;
};

struct VfxScaledConfig {
    uint32_t maxParticles = 1u;
    float spawnRatePerSec = 0.0f;
    uint32_t burstCount = 0u;
    bool burstRemoved = false;
    bool ribbonEnabled = false;
};

// Applies tier defaults + explicit overrides + non-zero load cap in exact quality.md §1 order:
// 1. Positive tier explicitMaxParticles replaces ratio-scaled capacity; otherwise floor(base * tierRatio), min 1.
// 2. Non-zero loadBudgetCap clamps capacity, min 1.
// 3. Explicit rateScale replaces default rate ratio.
// 4. Burst scale: <=0 removes burst (0); >=1 keeps base; in (0,1) floors with min 1.
// 5. Explicit allow-ribbon only retains ribbon if base.ribbonEnabled is true.
[[nodiscard]] inline VfxScaledConfig EvaluateVfxTierScaling(const VfxTierScalingBase& base, QualityTier tier,
                                                            const VfxTierOverrideSpec& ov = VfxTierOverrideSpec{},
                                                            uint32_t loadBudgetCap = 0u) noexcept {
    double defaultMaxScale = 1.0;
    double defaultRateScale = 1.0;
    double defaultBurstScale = 1.0;
    bool defaultDisableRibbon = false;
    switch (tier) {
        case QualityTier::High:
            break;
        case QualityTier::Medium:
            defaultMaxScale = 0.5;
            defaultRateScale = 0.75;
            defaultBurstScale = 0.75;
            break;
        case QualityTier::Low:
            defaultMaxScale = 0.25;
            defaultRateScale = 0.5;
            defaultBurstScale = 0.5;
            defaultDisableRibbon = true;
            break;
        case QualityTier::Minimal:
            defaultMaxScale = 0.125;
            defaultRateScale = 0.25;
            defaultBurstScale = 0.25;
            defaultDisableRibbon = true;
            break;
        case QualityTier::Count:
            break;
    }

    uint32_t effectiveMax = base.maxParticles;
    if (ov.configured && ov.explicitMaxParticles > 0u) {
        effectiveMax = ov.explicitMaxParticles;
    } else if (tier != QualityTier::High) {
        const double scaled = floor(static_cast<double>(base.maxParticles) * defaultMaxScale);
        effectiveMax = (scaled >= 1.0) ? static_cast<uint32_t>(scaled) : 1u;
    }
    if (loadBudgetCap > 0u && effectiveMax > loadBudgetCap) {
        effectiveMax = loadBudgetCap;
    }
    if (effectiveMax == 0u) {
        effectiveMax = 1u;
    }

    double rateScale = (ov.configured && ov.hasRateScale) ? static_cast<double>(ov.rateScale) : defaultRateScale;
    if (!isfinite(rateScale) || rateScale < 0.0) {
        rateScale = 0.0;
    }
    const double baseRate = (isfinite(base.spawnRatePerSec) && base.spawnRatePerSec > 0.0f)
                                    ? static_cast<double>(base.spawnRatePerSec)
                                    : 0.0;

    double burstScale = (ov.configured && ov.hasBurstScale) ? static_cast<double>(ov.burstScale) : defaultBurstScale;
    if (!isfinite(burstScale) || burstScale < 0.0) {
        burstScale = 0.0;
    }

    uint32_t effectiveBurst = 0u;
    bool burstRemoved = false;
    if (base.burstCount == 0u || burstScale <= 0.0) {
        effectiveBurst = 0u;
        burstRemoved = true;
    } else if (burstScale >= 1.0) {
        effectiveBurst = base.burstCount;
        burstRemoved = false;
    } else {
        const double scaled = floor(static_cast<double>(base.burstCount) * burstScale);
        effectiveBurst = (scaled >= 1.0) ? static_cast<uint32_t>(scaled) : 1u;
        burstRemoved = false;
    }

    bool effectiveRibbon = base.ribbonEnabled;
    if (ov.configured && ov.hasRibbonOverride) {
        // Explicit allow-ribbon ONLY preserves an already-enabled base ribbon.
        effectiveRibbon = base.ribbonEnabled && ov.ribbonEnabled;
    } else if (defaultDisableRibbon) {
        effectiveRibbon = false;
    }

    VfxScaledConfig out{};
    out.maxParticles = effectiveMax;
    out.spawnRatePerSec = static_cast<float>(baseRate * rateScale);
    out.burstCount = effectiveBurst;
    out.burstRemoved = burstRemoved;
    out.ribbonEnabled = effectiveRibbon;
    return out;
}

// Capacity-derived cost estimation helpers (docs/architecture/presentation/quality.md §2.3).
inline constexpr uint32_t kDefaultCpuParticleColumnBytesPerSlot = 44u; // 2*12B vec3 + 4B color + 2*4B time + 8B size
inline constexpr uint32_t kInstance2DBytes = 48u;
inline constexpr uint32_t kAnalyticBirthRecordBytes = 64u;
inline constexpr uint32_t kRgba8BytesPerPixel = 4u;

[[nodiscard]] inline bool CheckedMulU64(uint64_t a, uint64_t b, uint64_t& out) noexcept {
    if (a == 0u || b == 0u) {
        out = 0u;
        return true;
    }
    if (a > UINT64_MAX / b) {
        return false;
    }
    out = a * b;
    return true;
}

[[nodiscard]] inline bool CheckedAddU64(uint64_t a, uint64_t b, uint64_t& out) noexcept {
    if (a > UINT64_MAX - b) {
        return false;
    }
    out = a + b;
    return true;
}

[[nodiscard]] inline Result<uint64_t> EstimateCpuVfxColumnsBytes(
        uint32_t emitterCount, uint32_t slotsPerEmitter,
        uint32_t bytesPerSlot = kDefaultCpuParticleColumnBytesPerSlot) noexcept {
    uint64_t totalSlots = 0u;
    uint64_t totalBytes = 0u;
    if (!CheckedMulU64(emitterCount, slotsPerEmitter, totalSlots) ||
        !CheckedMulU64(totalSlots, bytesPerSlot, totalBytes)) {
        return Result<uint64_t>::Failure(Error{ErrorCode::SizeOverflow, "quality", "VFX column bytes overflow", 0u});
    }
    return Result<uint64_t>::Success(totalBytes);
}

[[nodiscard]] inline Result<uint64_t> EstimateTierTransitionPeakBytes(uint64_t oldPoolBytes,
                                                                      uint64_t newPoolBytes) noexcept {
    uint64_t sum = 0u;
    if (!CheckedAddU64(oldPoolBytes, newPoolBytes, sum)) {
        return Result<uint64_t>::Failure(Error{ErrorCode::SizeOverflow, "quality", "Transition peak overflow", 0u});
    }
    return Result<uint64_t>::Success(sum);
}

[[nodiscard]] inline Result<uint64_t> EstimateInstanceUploadBytes(
        uint32_t visibleInstances, uint32_t viewportCount, bool sharePhysicalUploadRange,
        uint32_t bytesPerInstance = kInstance2DBytes) noexcept {
    uint64_t singleViewBytes = 0u;
    if (!CheckedMulU64(visibleInstances, bytesPerInstance, singleViewBytes)) {
        return Result<uint64_t>::Failure(Error{ErrorCode::SizeOverflow, "quality", "Instance upload overflow", 0u});
    }
    if (viewportCount == 0u) {
        return Result<uint64_t>::Success(0u);
    }
    if (sharePhysicalUploadRange || viewportCount == 1u) {
        return Result<uint64_t>::Success(singleViewBytes);
    }
    uint64_t multiViewBytes = 0u;
    if (!CheckedMulU64(singleViewBytes, viewportCount, multiViewBytes)) {
        return Result<uint64_t>::Failure(Error{ErrorCode::SizeOverflow, "quality", "Multi-view upload overflow", 0u});
    }
    return Result<uint64_t>::Success(multiViewBytes);
}

[[nodiscard]] inline Result<uint64_t> EstimateRenderTargetBytes(uint32_t widthPx, uint32_t heightPx,
                                                                uint32_t bytesPerPixel = kRgba8BytesPerPixel,
                                                                uint32_t sampleCount = 1u,
                                                                uint32_t attachmentCount = 1u) noexcept {
    uint64_t px = 0u;
    uint64_t b1 = 0u;
    uint64_t b2 = 0u;
    uint64_t total = 0u;
    if (!CheckedMulU64(widthPx, heightPx, px) || !CheckedMulU64(px, bytesPerPixel, b1) ||
        !CheckedMulU64(b1, sampleCount, b2) || !CheckedMulU64(b2, attachmentCount, total)) {
        return Result<uint64_t>::Failure(Error{ErrorCode::SizeOverflow, "quality", "Render target bytes overflow", 0u});
    }
    return Result<uint64_t>::Success(total);
}

[[nodiscard]] inline Result<uint64_t> EstimateAnalyticUploadBytes(
        uint32_t newBirthsThisFrame, uint32_t frameParamBytes,
        uint32_t birthRecordBytes = kAnalyticBirthRecordBytes) noexcept {
    uint64_t birthBytes = 0u;
    uint64_t total = 0u;
    if (!CheckedMulU64(newBirthsThisFrame, birthRecordBytes, birthBytes) ||
        !CheckedAddU64(birthBytes, frameParamBytes, total)) {
        return Result<uint64_t>::Failure(Error{ErrorCode::SizeOverflow, "quality", "Analytic upload overflow", 0u});
    }
    return Result<uint64_t>::Success(total);
}

// 7 independent hard resource budget dimensions (docs/architecture/presentation/quality.md §2.2).
// Each dimension is compared independently; CPU headroom MUST NEVER offset GPU overage.
enum class BudgetDimension : uint8_t {
    CpuResidentBytes = 0,
    GpuTrackedBytes = 1,
    FrameUploadBytes = 2,
    InstanceSlots = 3,
    Vertices = 4,
    Indices = 5,
    TargetAttachments = 6,
    Count = 7,
};

[[nodiscard]] constexpr const char* BudgetDimensionName(BudgetDimension dim) noexcept {
    switch (dim) {
        case BudgetDimension::CpuResidentBytes:
            return "CpuResidentBytes";
        case BudgetDimension::GpuTrackedBytes:
            return "GpuTrackedBytes";
        case BudgetDimension::FrameUploadBytes:
            return "FrameUploadBytes";
        case BudgetDimension::InstanceSlots:
            return "InstanceSlots";
        case BudgetDimension::Vertices:
            return "Vertices";
        case BudgetDimension::Indices:
            return "Indices";
        case BudgetDimension::TargetAttachments:
            return "TargetAttachments";
        case BudgetDimension::Count:
            return "Count";
    }
    return "Unknown";
}

struct ResourceBudgetVector {
    static constexpr size_t kDimCount = static_cast<size_t>(BudgetDimension::Count);

    FixedArray<uint64_t, kDimCount> dims{};

    [[nodiscard]] constexpr uint64_t Get(BudgetDimension d) const noexcept {
        return dims[static_cast<size_t>(d)];
    }
    constexpr void Set(BudgetDimension d, uint64_t value) noexcept {
        dims[static_cast<size_t>(d)] = value;
    }

    [[nodiscard]] static constexpr ResourceBudgetVector Make(uint64_t cpuResidentBytes, uint64_t gpuTrackedBytes,
                                                             uint64_t frameUploadBytes, uint64_t instanceSlots,
                                                             uint64_t vertices, uint64_t indices,
                                                             uint64_t targetAttachments) noexcept {
        ResourceBudgetVector v{};
        v.Set(BudgetDimension::CpuResidentBytes, cpuResidentBytes);
        v.Set(BudgetDimension::GpuTrackedBytes, gpuTrackedBytes);
        v.Set(BudgetDimension::FrameUploadBytes, frameUploadBytes);
        v.Set(BudgetDimension::InstanceSlots, instanceSlots);
        v.Set(BudgetDimension::Vertices, vertices);
        v.Set(BudgetDimension::Indices, indices);
        v.Set(BudgetDimension::TargetAttachments, targetAttachments);
        return v;
    }

    [[nodiscard]] bool TryAdd(const ResourceBudgetVector& other, ResourceBudgetVector& out) const noexcept {
        ResourceBudgetVector result{};
        for (size_t i = 0u; i < kDimCount; ++i) {
            if (!CheckedAddU64(dims[i], other.dims[i], result.dims[i])) {
                return false;
            }
        }
        out = result;
        return true;
    }

    [[nodiscard]] bool FitsWithin(const ResourceBudgetVector& limit, BudgetDimension& outFirstExceeded,
                                  uint64_t& outRequired, uint64_t& outAvailable) const noexcept {
        for (size_t i = 0u; i < kDimCount; ++i) {
            if (dims[i] > limit.dims[i]) {
                outFirstExceeded = static_cast<BudgetDimension>(i);
                outRequired = dims[i];
                outAvailable = limit.dims[i];
                return false;
            }
        }
        return true;
    }

    [[nodiscard]] bool TrySubtractClampedCheck(const ResourceBudgetVector& deduction,
                                               ResourceBudgetVector& outRemaining, BudgetDimension& outFirstExceeded,
                                               uint64_t& outRequired, uint64_t& outAvailable) const noexcept {
        for (size_t i = 0u; i < kDimCount; ++i) {
            if (deduction.dims[i] > dims[i]) {
                outFirstExceeded = static_cast<BudgetDimension>(i);
                outRequired = deduction.dims[i];
                outAvailable = dims[i];
                return false;
            }
            outRemaining.dims[i] = dims[i] - deduction.dims[i];
        }
        return true;
    }
};

// Shared physical resource reference deduplicated by (physicalResourceId, generation).
struct SharedResourceRef {
    uint64_t physicalResourceId = 0u;
    uint64_t generation = 0u;
    ResourceBudgetVector cost{};
};

struct GroupCandidatePlan {
    static constexpr size_t kMaxSharedRefs = 4u;

    QualityTier tier = QualityTier::High;
    nova::diag::VfxExecPath simBackend = nova::diag::VfxExecPath::Cpu;
    uint64_t planDigest = 0u;
    bool available = true;
    bool hasRequiredVariants = true;
    bool isNoDrawPlan = false;
    bool unboundedCapacity = false;
    ResourceBudgetVector exclusiveCost{};
    FixedArray<SharedResourceRef, kMaxSharedRefs> sharedRefs{};
    uint32_t sharedRefCount = 0u;
};

struct DependencyGroupSpec {
    uint64_t stableKey = 0u;
    uint64_t spawnSeq = 0u;
    uint32_t dependencyGroupId = 0u;
    uint32_t parentGroupId = 0u;
    uint8_t criticality = 0u;
    bool isCritical = false;
    bool allowDropToNoDraw = false;
    bool boundsKnown = false;
    float maxViewportCoverage = 1.0f;

    bool hasActiveOldPool = false;
    QualityTier currentActiveTier = QualityTier::High;
    nova::diag::VfxExecPath currentActiveBackend = nova::diag::VfxExecPath::Cpu;
    ResourceBudgetVector oldPoolOverlapCost{};

    FixedArray<GroupCandidatePlan, static_cast<size_t>(QualityTier::Count)> plans{};
};

enum class QualityPolicyMode : uint8_t {
    RecordOnly = 0,
    LockedTier = 1,
    AdaptiveAuto = 2,
};

enum class TimingPolicyMode : uint8_t {
    CpuAndGpu = 0,
    CpuOnly = 1,
};

struct QualityPolicy {
    static constexpr uint32_t kDefaultWindowFrames = 60u;
    static constexpr uint32_t kMaxWindowFrames = 60u;

    uint32_t policyVersion = 1u;
    uint64_t contentDigest = 0u;
    QualityPolicyMode mode = QualityPolicyMode::RecordOnly;
    TimingPolicyMode timingMode = TimingPolicyMode::CpuAndGpu;
    QualityTier userMaxTier = QualityTier::High;
    QualityTier userMinTier = QualityTier::Minimal;
    QualityTier lockedTier = QualityTier::High;

    bool hasCostTarget = false;
    double cpuTargetMs = 0.0;
    double gpuTargetMs = 0.0;
    double downgradeRatioThreshold = 1.0;
    double upgradeRatioThreshold = 0.8;

    uint32_t windowFrameCount = kDefaultWindowFrames;
    uint32_t downgradeConsecutiveWindows = 2u;
    uint32_t upgradeConsecutiveWindows = 5u;
    uint32_t cooldownValidWindows = 2u;
    uint32_t maxAsyncWaitFrames = 4u;

    ResourceBudgetVector globalHardCap{};
    bool allowGraphicsBackendChangeWithQuality = false;
};

struct PolicyValidationError {
    ErrorCode code = ErrorCode::Ok;
    uint64_t affectedStableKey = 0u;
    uint32_t affectedGroupId = 0u;
    const char* detail = "";
};

// Quantizes max visible screen coverage into [0..16] buckets (quality.md §3).
// Unknown or non-finite bounds conservatively return 16 (full screen).
[[nodiscard]] inline uint32_t QuantizeCoverageBucket(float maxViewportCoverage, bool boundsKnown) noexcept {
    if (!boundsKnown || !isfinite(maxViewportCoverage)) {
        return 16u;
    }
    double clamped = static_cast<double>(maxViewportCoverage);
    if (clamped < 0.0) {
        clamped = 0.0;
    } else if (clamped > 1.0) {
        clamped = 1.0;
    }
    const double bucket = floor(clamped * 16.0);
    if (bucket < 0.0) {
        return 0u;
    }
    if (bucket > 16.0) {
        return 16u;
    }
    return static_cast<uint32_t>(bucket);
}

[[nodiscard]] bool ValidateQualityPolicy(const QualityPolicy& policy, Span<const DependencyGroupSpec> groups,
                                         PolicyValidationError& outError) noexcept;

} // namespace nova::presentation::quality

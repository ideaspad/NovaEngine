#pragma once

#include <float.h>
#include <stddef.h>

#include <foundation.hpp>

namespace nova::pal {

inline constexpr uint32_t kDisplayMetricsHeaderAbiVersion = 1u;
static constexpr size_t kMaxStagedDisplayMetrics = 8u;

enum class DisplayOrientation : uint8_t {
    Unknown = 0,
    Portrait = 1,
    PortraitUpsideDown = 2,
    LandscapeLeft = 3,
    LandscapeRight = 4,
};

inline constexpr uint8_t kMaxDisplayOrientationValue = static_cast<uint8_t>(DisplayOrientation::LandscapeRight);

[[nodiscard]] constexpr bool IsKnownDisplayOrientation(DisplayOrientation orientation) noexcept {
    return static_cast<uint8_t>(orientation) <= kMaxDisplayOrientationValue;
}

// Host safe-area insets in logical display pixels (+Y down).
struct DisplaySafeAreaInsets {
    float top = 0.0f;
    float bottom = 0.0f;
    float left = 0.0f;
    float right = 0.0f;

    [[nodiscard]] constexpr bool operator==(const DisplaySafeAreaInsets&) const noexcept = default;
};

[[nodiscard]] constexpr bool IsValidSafeAreaInsets(const DisplaySafeAreaInsets& insets) noexcept {
    return insets.top >= 0.0f && insets.top <= FLT_MAX && insets.bottom >= 0.0f && insets.bottom <= FLT_MAX &&
           insets.left >= 0.0f && insets.left <= FLT_MAX && insets.right >= 0.0f && insets.right <= FLT_MAX;
}

[[nodiscard]] constexpr bool IsValidDpiScale(float dpiScale) noexcept {
    constexpr float kMinReciprocalSafeDpiScale = 1.0f / FLT_MAX;
    if (!(dpiScale > kMinReciprocalSafeDpiScale && dpiScale <= FLT_MAX)) {
        return false;
    }
    const float invScale = 1.0f / dpiScale;
    return invScale > 0.0f && invScale <= FLT_MAX;
}

// Atomic display viewport, DPI scale, safe-area, and orientation snapshot.
struct DisplayMetricsSnapshot {
    uint32_t logicalWidth = 0u;
    uint32_t logicalHeight = 0u;
    uint32_t physicalWidth = 0u;
    uint32_t physicalHeight = 0u;
    float dpiScale = 1.0f;
    DisplaySafeAreaInsets safeArea{};
    DisplayOrientation orientation = DisplayOrientation::Unknown;
    uint32_t displayId = 0u;
    uint64_t metricsGeneration = 0u;

    [[nodiscard]] constexpr float SafeViewportWidth() const noexcept {
        return static_cast<float>(logicalWidth) - safeArea.left - safeArea.right;
    }

    [[nodiscard]] constexpr float SafeViewportHeight() const noexcept {
        return static_cast<float>(logicalHeight) - safeArea.top - safeArea.bottom;
    }

    [[nodiscard]] constexpr bool operator==(const DisplayMetricsSnapshot&) const noexcept = default;
};

struct DisplayMetricsTransactionStats {
    uint64_t stagedCountTotal = 0u;
    uint64_t committedCount = 0u;
    uint64_t coalescedCount = 0u;
    uint64_t rollbackCount = 0u;
    uint64_t rejectedInvalidCount = 0u;
    uint64_t rejectedCapacityCount = 0u;
    uint64_t peakQueueDepth = 0u;
};

// Validates finite positive dpiScale, positive viewport dimensions, consistent physical dimensions
// (deriving physical extent when both physicalWidth and physicalHeight are 0), and finite non-negative
// in-bounds safe-area insets leaving strictly positive usable safe viewport width and height.
[[nodiscard]] Result<DisplayMetricsSnapshot> ValidateDisplayMetrics(const DisplayMetricsSnapshot& candidate) noexcept;

// Bounded zero-allocation transaction queue for multi-monitor DPI transitions and mobile notch rotations.
// Staged updates never partially mutate committed viewport/safe-area geometry; CommitDisplayMetrics publishes
// atomically with a strictly monotonic metricsGeneration, while RollbackDisplayMetrics discards pending entries
// without advancing metricsGeneration.
class DisplayMetricsTransaction {
public:
    [[nodiscard]] Result<uint64_t> StageDisplayMetrics(const DisplayMetricsSnapshot& candidate) noexcept;
    [[nodiscard]] Result<DisplayMetricsSnapshot> CommitDisplayMetrics() noexcept;
    [[nodiscard]] Result<DisplayMetricsSnapshot> CommitNextDisplayMetrics() noexcept;
    bool RollbackDisplayMetrics() noexcept;

    [[nodiscard]] bool HasStagedDisplayMetrics() const noexcept {
        return m_stagedCount > 0u;
    }
    [[nodiscard]] size_t StagedCount() const noexcept {
        return m_stagedCount;
    }
    [[nodiscard]] const DisplayMetricsSnapshot* PendingDisplayMetrics() const noexcept;
    [[nodiscard]] const DisplayMetricsSnapshot* StagedAt(size_t index) const noexcept;

    [[nodiscard]] bool HasCommittedDisplayMetrics() const noexcept {
        return m_hasCommitted;
    }
    [[nodiscard]] const DisplayMetricsSnapshot& CommittedDisplayMetrics() const noexcept {
        return m_committed;
    }
    [[nodiscard]] uint64_t MetricsGeneration() const noexcept {
        return m_metricsGeneration;
    }
    [[nodiscard]] const DisplayMetricsTransactionStats& Stats() const noexcept {
        return m_stats;
    }

private:
    DisplayMetricsSnapshot m_committed{};
    FixedArray<DisplayMetricsSnapshot, kMaxStagedDisplayMetrics> m_staged{};
    size_t m_stagedCount = 0u;
    bool m_hasCommitted = false;
    uint64_t m_metricsGeneration = 0u;
    uint64_t m_nextStageToken = 0u;
    DisplayMetricsTransactionStats m_stats{};
};

// Compile-time structural validator mirroring ValidateDisplayMetrics bounds (zero STL, C++20 constexpr).
[[nodiscard]] constexpr bool IsDisplayMetricsStructurallyValid(const DisplayMetricsSnapshot& candidate) noexcept {
    if (candidate.logicalWidth == 0u || candidate.logicalHeight == 0u) {
        return false;
    }
    if (!IsValidDpiScale(candidate.dpiScale) || !IsKnownDisplayOrientation(candidate.orientation) ||
        !IsValidSafeAreaInsets(candidate.safeArea)) {
        return false;
    }
    const double usableWidth = static_cast<double>(candidate.logicalWidth) -
                               static_cast<double>(candidate.safeArea.left) -
                               static_cast<double>(candidate.safeArea.right);
    const double usableHeight = static_cast<double>(candidate.logicalHeight) -
                                static_cast<double>(candidate.safeArea.top) -
                                static_cast<double>(candidate.safeArea.bottom);
    if (!(usableWidth > 0.0 && usableWidth <= DBL_MAX) || !(usableHeight > 0.0 && usableHeight <= DBL_MAX)) {
        return false;
    }
    const float safeW = candidate.SafeViewportWidth();
    const float safeH = candidate.SafeViewportHeight();
    if (!(safeW > 0.0f && safeW <= FLT_MAX) || !(safeH > 0.0f && safeH <= FLT_MAX)) {
        return false;
    }
    const bool hasPhysW = candidate.physicalWidth > 0u;
    const bool hasPhysH = candidate.physicalHeight > 0u;
    if (hasPhysW != hasPhysH) {
        return false;
    }
    const double scaledW = static_cast<double>(candidate.logicalWidth) * static_cast<double>(candidate.dpiScale);
    const double scaledH = static_cast<double>(candidate.logicalHeight) * static_cast<double>(candidate.dpiScale);
    constexpr double kMaxUint32 = static_cast<double>(UINT32_MAX);
    if (!(scaledW >= 0.5 && scaledW <= kMaxUint32) || !(scaledH >= 0.5 && scaledH <= kMaxUint32)) {
        return false;
    }
    if (hasPhysW && hasPhysH) {
        const double baseTol = static_cast<double>(candidate.dpiScale) > 1.0 ? static_cast<double>(candidate.dpiScale) : 1.0;
        const double tolW = baseTol + scaledW * 1e-7;
        const double tolH = baseTol + scaledH * 1e-7;
        const double diffW = static_cast<double>(candidate.physicalWidth) - scaledW;
        const double diffH = static_cast<double>(candidate.physicalHeight) - scaledH;
        const double absW = diffW < 0.0 ? -diffW : diffW;
        const double absH = diffH < 0.0 ? -diffH : diffH;
        if (absW > tolW || absH > tolH) {
            return false;
        }
    }
    return true;
}

// ABI-preserving enum, layout, and range invariants.
static_assert(kDisplayMetricsHeaderAbiVersion == 1u && kMaxStagedDisplayMetrics == 8u,
              "DisplayMetrics header ABI constants must remain stable");
static_assert(sizeof(DisplayOrientation) == 1u && static_cast<uint8_t>(DisplayOrientation::Unknown) == 0u &&
                  static_cast<uint8_t>(DisplayOrientation::Portrait) == 1u &&
                  static_cast<uint8_t>(DisplayOrientation::PortraitUpsideDown) == 2u &&
                  static_cast<uint8_t>(DisplayOrientation::LandscapeLeft) == 3u &&
                  static_cast<uint8_t>(DisplayOrientation::LandscapeRight) == 4u,
              "DisplayOrientation wire values must remain stable");
static_assert(IsKnownDisplayOrientation(DisplayOrientation::Unknown) &&
                  IsKnownDisplayOrientation(DisplayOrientation::LandscapeRight) &&
                  !IsKnownDisplayOrientation(static_cast<DisplayOrientation>(5u)) &&
                  !IsKnownDisplayOrientation(static_cast<DisplayOrientation>(0xFFu)),
              "IsKnownDisplayOrientation must reject out-of-range enum values");
static_assert(__is_standard_layout(DisplaySafeAreaInsets) && __is_trivially_copyable(DisplaySafeAreaInsets) &&
                  sizeof(DisplaySafeAreaInsets) == 16u && alignof(DisplaySafeAreaInsets) == 4u &&
                  offsetof(DisplaySafeAreaInsets, top) == 0u && offsetof(DisplaySafeAreaInsets, bottom) == 4u &&
                  offsetof(DisplaySafeAreaInsets, left) == 8u && offsetof(DisplaySafeAreaInsets, right) == 12u,
              "DisplaySafeAreaInsets ABI layout must remain stable");
static_assert(__is_standard_layout(DisplayMetricsSnapshot) && __is_trivially_copyable(DisplayMetricsSnapshot) &&
                  sizeof(DisplayMetricsSnapshot) == 56u && alignof(DisplayMetricsSnapshot) == 8u &&
                  offsetof(DisplayMetricsSnapshot, logicalWidth) == 0u &&
                  offsetof(DisplayMetricsSnapshot, dpiScale) == 16u &&
                  offsetof(DisplayMetricsSnapshot, safeArea) == 20u &&
                  offsetof(DisplayMetricsSnapshot, orientation) == 36u &&
                  offsetof(DisplayMetricsSnapshot, displayId) == 40u &&
                  offsetof(DisplayMetricsSnapshot, metricsGeneration) == 48u,
              "DisplayMetricsSnapshot ABI layout must remain stable");
static_assert(__is_standard_layout(DisplayMetricsTransactionStats) &&
                  __is_trivially_copyable(DisplayMetricsTransactionStats) &&
                  sizeof(DisplayMetricsTransactionStats) == 56u && alignof(DisplayMetricsTransactionStats) == 8u,
              "DisplayMetricsTransactionStats ABI layout must remain stable");
static_assert(IsValidDpiScale(1.0f) && IsValidDpiScale(2.5f) && IsValidDpiScale(FLT_MIN) &&
                  !IsValidDpiScale(1.0f / FLT_MAX) && !IsValidDpiScale(0.0f) && !IsValidDpiScale(-1.0f),
              "IsValidDpiScale must require strictly positive finite scale with finite reciprocal");
static_assert(IsValidSafeAreaInsets(DisplaySafeAreaInsets{44.0f, 34.0f, 0.0f, 0.0f}) &&
                  !IsValidSafeAreaInsets(DisplaySafeAreaInsets{-1.0f, 0.0f, 0.0f, 0.0f}),
              "IsValidSafeAreaInsets must reject negative insets");
static_assert(IsDisplayMetricsStructurallyValid(
                  DisplayMetricsSnapshot{1280u, 720u, 2560u, 1440u, 2.0f, {44.0f, 34.0f, 0.0f, 0.0f},
                                         DisplayOrientation::LandscapeLeft, 1u, 0u}),
              "Valid HiDPI notched display snapshot must pass structural validation");
static_assert(IsDisplayMetricsStructurallyValid(
                  DisplayMetricsSnapshot{390u, 844u, 0u, 0u, 3.0f, {47.0f, 34.0f, 0.0f, 0.0f},
                                         DisplayOrientation::Portrait, 0u, 0u}),
              "Derived physical extent snapshot (0,0) must pass structural validation");
static_assert(!IsDisplayMetricsStructurallyValid(DisplayMetricsSnapshot{}),
              "Zero-extent DisplayMetricsSnapshot must be rejected");
static_assert(!IsDisplayMetricsStructurallyValid(
                  DisplayMetricsSnapshot{100u, 100u, 100u, 0u, 1.0f, {}, DisplayOrientation::Portrait, 0u, 0u}),
              "Partial physical extent must be rejected");
static_assert(!IsDisplayMetricsStructurallyValid(
                  DisplayMetricsSnapshot{100u, 100u, 400u, 400u, 1.0f, {}, DisplayOrientation::Portrait, 0u, 0u}),
              "Inconsistent physical extent vs dpiScale must be rejected");
static_assert(!IsDisplayMetricsStructurallyValid(
                  DisplayMetricsSnapshot{100u, 100u, 100u, 100u, 1.0f, {60.0f, 40.0f, 0.0f, 0.0f},
                                         DisplayOrientation::Portrait, 0u, 0u}),
              "Safe-area insets consuming full logical height must be rejected");
static_assert(DisplayMetricsSnapshot{800u, 600u, 800u, 600u, 1.0f, {10.0f, 20.0f, 30.0f, 40.0f},
                                     DisplayOrientation::LandscapeLeft, 0u, 0u}
                          .SafeViewportWidth() == 730.0f &&
                  DisplayMetricsSnapshot{800u, 600u, 800u, 600u, 1.0f, {10.0f, 20.0f, 30.0f, 40.0f},
                                         DisplayOrientation::LandscapeLeft, 0u, 0u}
                          .SafeViewportHeight() == 570.0f,
              "SafeViewportWidth/Height must subtract insets accurately");

} // namespace nova::pal

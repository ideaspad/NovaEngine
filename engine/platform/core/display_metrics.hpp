#pragma once

#include <foundation.hpp>

namespace nova::pal {

static constexpr size_t kMaxStagedDisplayMetrics = 8u;

enum class DisplayOrientation : uint8_t {
    Unknown = 0,
    Portrait = 1,
    PortraitUpsideDown = 2,
    LandscapeLeft = 3,
    LandscapeRight = 4,
};

// Host safe-area insets in logical display pixels (+Y down).
struct DisplaySafeAreaInsets {
    float top = 0.0f;
    float bottom = 0.0f;
    float left = 0.0f;
    float right = 0.0f;

    [[nodiscard]] constexpr bool operator==(const DisplaySafeAreaInsets&) const noexcept = default;
};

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

} // namespace nova::pal

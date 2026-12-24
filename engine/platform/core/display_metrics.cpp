#include "display_metrics.hpp"
#include <math.h>

namespace nova::pal {
namespace {

Error FailDisplay(ErrorCode code, StringView message) noexcept {
    return {code, "PAL.DisplayMetrics", message};
}

constexpr bool IsValidDisplayOrientation(DisplayOrientation orientation) noexcept {
    return orientation == DisplayOrientation::Unknown || orientation == DisplayOrientation::Portrait ||
           orientation == DisplayOrientation::PortraitUpsideDown ||
           orientation == DisplayOrientation::LandscapeLeft ||
           orientation == DisplayOrientation::LandscapeRight;
}

float NormalizeZero(float value) noexcept {
    return value == 0.0f ? 0.0f : value;
}

} // namespace

Result<DisplayMetricsSnapshot> ValidateDisplayMetrics(const DisplayMetricsSnapshot& candidate) noexcept {
    if (candidate.logicalWidth == 0u || candidate.logicalHeight == 0u) {
        return FailDisplay(ErrorCode::InvalidArgument, "logical viewport dimensions must be positive");
    }
    if (!isfinite(candidate.dpiScale) || candidate.dpiScale <= 0.0f || !isfinite(1.0f / candidate.dpiScale)) {
        return FailDisplay(ErrorCode::InvalidArgument, "dpiScale must be finite and positive");
    }
    if (!IsValidDisplayOrientation(candidate.orientation)) {
        return FailDisplay(ErrorCode::InvalidArgument, "invalid display orientation");
    }

    const float top = candidate.safeArea.top;
    const float bottom = candidate.safeArea.bottom;
    const float left = candidate.safeArea.left;
    const float right = candidate.safeArea.right;
    if (!isfinite(top) || !isfinite(bottom) || !isfinite(left) || !isfinite(right)) {
        return FailDisplay(ErrorCode::InvalidArgument, "safe-area insets must be finite");
    }
    if (top < 0.0f || bottom < 0.0f || left < 0.0f || right < 0.0f) {
        return FailDisplay(ErrorCode::InvalidArgument, "safe-area insets must be non-negative");
    }

    const double usableWidth =
        static_cast<double>(candidate.logicalWidth) - static_cast<double>(left) - static_cast<double>(right);
    const double usableHeight =
        static_cast<double>(candidate.logicalHeight) - static_cast<double>(top) - static_cast<double>(bottom);
    if (!isfinite(usableWidth) || !isfinite(usableHeight) || usableWidth <= 0.0 || usableHeight <= 0.0) {
        return FailDisplay(ErrorCode::InvalidArgument, "safe-area insets exceed logical viewport bounds");
    }

    const bool hasPhysW = candidate.physicalWidth > 0u;
    const bool hasPhysH = candidate.physicalHeight > 0u;
    if (hasPhysW != hasPhysH) {
        return FailDisplay(ErrorCode::InvalidArgument, "partial physical viewport dimensions");
    }

    const double scaledW = static_cast<double>(candidate.logicalWidth) * static_cast<double>(candidate.dpiScale);
    const double scaledH = static_cast<double>(candidate.logicalHeight) * static_cast<double>(candidate.dpiScale);
    if (!isfinite(scaledW) || !isfinite(scaledH) || scaledW > static_cast<double>(UINT32_MAX) ||
        scaledH > static_cast<double>(UINT32_MAX)) {
        return FailDisplay(ErrorCode::Overflow, "scaled physical display dimensions overflow");
    }

    const double roundedW = floor(scaledW + 0.5);
    const double roundedH = floor(scaledH + 0.5);
    if (!isfinite(roundedW) || !isfinite(roundedH) || roundedW > static_cast<double>(UINT32_MAX) ||
        roundedH > static_cast<double>(UINT32_MAX)) {
        return FailDisplay(ErrorCode::Overflow, "derived physical display dimensions overflow");
    }
    if (roundedW < 1.0 || roundedH < 1.0) {
        return FailDisplay(ErrorCode::InvalidArgument, "scaled physical display dimensions collapse below 1 pixel");
    }

    if (hasPhysW && hasPhysH) {
        const double tolW = fmax(1.0, static_cast<double>(candidate.dpiScale)) + scaledW * 1e-7;
        const double tolH = fmax(1.0, static_cast<double>(candidate.dpiScale)) + scaledH * 1e-7;
        if (fabs(static_cast<double>(candidate.physicalWidth) - scaledW) > tolW ||
            fabs(static_cast<double>(candidate.physicalHeight) - scaledH) > tolH) {
            return FailDisplay(ErrorCode::InvalidArgument,
                               "physical display dimensions inconsistent with logical dimensions and dpiScale");
        }
    }

    DisplayMetricsSnapshot sanitized = candidate;
    sanitized.safeArea.top = NormalizeZero(top);
    sanitized.safeArea.bottom = NormalizeZero(bottom);
    sanitized.safeArea.left = NormalizeZero(left);
    sanitized.safeArea.right = NormalizeZero(right);
    sanitized.metricsGeneration = 0u;

    const float safeW = sanitized.SafeViewportWidth();
    const float safeH = sanitized.SafeViewportHeight();
    if (!isfinite(safeW) || !isfinite(safeH) || safeW <= 0.0f || safeH <= 0.0f) {
        return FailDisplay(ErrorCode::InvalidArgument, "safe-area insets leave non-positive safe viewport");
    }

    if (!hasPhysW && !hasPhysH) {
        sanitized.physicalWidth = static_cast<uint32_t>(roundedW);
        sanitized.physicalHeight = static_cast<uint32_t>(roundedH);
    }

    return sanitized;
}

Result<uint64_t> DisplayMetricsTransaction::StageDisplayMetrics(const DisplayMetricsSnapshot& candidate) noexcept {
    Result<DisplayMetricsSnapshot> validated = ValidateDisplayMetrics(candidate);
    if (!validated) {
        ++m_stats.rejectedInvalidCount;
        return validated.GetError();
    }
    if (m_stagedCount >= kMaxStagedDisplayMetrics) {
        ++m_stats.rejectedCapacityCount;
        return FailDisplay(ErrorCode::OutOfCapacity, "display metrics transaction queue full");
    }
    if (m_nextStageToken == UINT64_MAX) {
        return FailDisplay(ErrorCode::Overflow, "display metrics stage token exhausted");
    }

    m_staged[m_stagedCount] = validated.Value();
    ++m_stagedCount;
    ++m_nextStageToken;
    ++m_stats.stagedCountTotal;
    if (m_stagedCount > m_stats.peakQueueDepth) {
        m_stats.peakQueueDepth = static_cast<uint64_t>(m_stagedCount);
    }
    return m_nextStageToken;
}

Result<DisplayMetricsSnapshot> DisplayMetricsTransaction::CommitDisplayMetrics() noexcept {
    if (m_stagedCount == 0u) {
        return FailDisplay(ErrorCode::InvalidState, "no staged display metrics to commit");
    }
    if (m_metricsGeneration == UINT64_MAX) {
        return FailDisplay(ErrorCode::Overflow, "display metrics generation exhausted");
    }

    DisplayMetricsSnapshot next = m_staged[m_stagedCount - 1u];
    const uint64_t coalesced = static_cast<uint64_t>(m_stagedCount - 1u);
    for (size_t i = 0u; i < m_stagedCount; ++i) {
        m_staged[i] = {};
    }
    m_stagedCount = 0u;

    ++m_metricsGeneration;
    next.metricsGeneration = m_metricsGeneration;
    m_committed = next;
    m_hasCommitted = true;
    ++m_stats.committedCount;
    m_stats.coalescedCount += coalesced;
    return m_committed;
}

Result<DisplayMetricsSnapshot> DisplayMetricsTransaction::CommitNextDisplayMetrics() noexcept {
    if (m_stagedCount == 0u) {
        return FailDisplay(ErrorCode::InvalidState, "no staged display metrics to commit");
    }
    if (m_metricsGeneration == UINT64_MAX) {
        return FailDisplay(ErrorCode::Overflow, "display metrics generation exhausted");
    }

    DisplayMetricsSnapshot next = m_staged[0u];
    for (size_t i = 1u; i < m_stagedCount; ++i) {
        m_staged[i - 1u] = m_staged[i];
    }
    m_staged[m_stagedCount - 1u] = {};
    --m_stagedCount;

    ++m_metricsGeneration;
    next.metricsGeneration = m_metricsGeneration;
    m_committed = next;
    m_hasCommitted = true;
    ++m_stats.committedCount;
    return m_committed;
}

bool DisplayMetricsTransaction::RollbackDisplayMetrics() noexcept {
    if (m_stagedCount == 0u) {
        return false;
    }
    for (size_t i = 0u; i < m_stagedCount; ++i) {
        m_staged[i] = {};
    }
    m_stagedCount = 0u;
    ++m_stats.rollbackCount;
    return true;
}

const DisplayMetricsSnapshot* DisplayMetricsTransaction::PendingDisplayMetrics() const noexcept {
    if (m_stagedCount == 0u) {
        return nullptr;
    }
    return &m_staged[m_stagedCount - 1u];
}

const DisplayMetricsSnapshot* DisplayMetricsTransaction::StagedAt(size_t index) const noexcept {
    if (index >= m_stagedCount) {
        return nullptr;
    }
    return &m_staged[index];
}

} // namespace nova::pal

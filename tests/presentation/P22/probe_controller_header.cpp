#include "quality_controller.hpp"

#include <type_traits>

namespace {

using namespace nova::presentation::quality;

static_assert(sizeof(WindowInvalidReason) == 1u);
static_assert(sizeof(SwitchAction) == 1u);
static_assert(sizeof(SwitchReason) == 1u);
static_assert(sizeof(ReplayComparisonStatus) == 1u);

static_assert(QualityTierController::kMaxWindowFrames == QualityPolicy::kMaxWindowFrames);
static_assert(QualityTierController::kMaxWindowFrames == 60u);
static_assert(QualityTierController::kMaxInFlightWindows == 3u);
static_assert(PresentationQualityReplayDriver::kMaxSwitchRecords == 128u);

static_assert(std::is_trivially_copyable_v<WindowEvaluationResult> &&
              std::is_standard_layout_v<WindowEvaluationResult> &&
              std::is_trivially_destructible_v<WindowEvaluationResult>);
static_assert(std::is_trivially_copyable_v<QualitySwitchRecord> &&
              std::is_standard_layout_v<QualitySwitchRecord> &&
              std::is_trivially_destructible_v<QualitySwitchRecord>);
static_assert(std::is_trivially_copyable_v<FirstReplayDifference> &&
              std::is_standard_layout_v<FirstReplayDifference> &&
              std::is_trivially_destructible_v<FirstReplayDifference>);
static_assert(std::is_trivially_copyable_v<ReplayFrameDirective> &&
              std::is_standard_layout_v<ReplayFrameDirective> &&
              std::is_trivially_destructible_v<ReplayFrameDirective>);

// Fixed-capacity controller & replay driver: zero heap allocation / zero STL containers.
static_assert(std::is_default_constructible_v<QualityTierController> &&
              std::is_trivially_destructible_v<QualityTierController>);
static_assert(std::is_default_constructible_v<PresentationQualityReplayDriver> &&
              std::is_trivially_destructible_v<PresentationQualityReplayDriver>);

[[nodiscard]] constexpr bool VerifyControllerHeaderDefaults() noexcept {
    WindowEvaluationResult w{};
    if (w.valid || w.action != SwitchAction::Hold || w.invalidReason != WindowInvalidReason::None) {
        return false;
    }
    FirstReplayDifference d{};
    ReplayFrameDirective dir{};
    return !d.hasDifference && d.reason == nova::ErrorCode::Ok && !dir.hasSwitchDirective;
}

static_assert(VerifyControllerHeaderDefaults());

} // namespace

int NovaP22ProbeControllerHeader() noexcept {
    return static_cast<int>(nova::presentation::quality::QualityTierController::kMaxWindowFrames);
}

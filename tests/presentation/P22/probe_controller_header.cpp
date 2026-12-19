#include "quality_controller.hpp"

int NovaP22ProbeControllerHeader() noexcept {
    return static_cast<int>(nova::presentation::quality::QualityTierController::kMaxWindowFrames);
}

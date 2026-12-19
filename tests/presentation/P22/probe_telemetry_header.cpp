#include "presentation_telemetry.hpp"

int NovaP22ProbeTelemetryHeader() noexcept {
    return static_cast<int>(nova::diag::TelemetryMode::Shipping);
}

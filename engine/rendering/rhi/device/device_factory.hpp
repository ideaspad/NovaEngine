#pragma once

#include <type_traits>

#include "device/device.hpp"
#include "memory/ownership.hpp"

namespace nova::rhi {

namespace detail {

[[nodiscard]] inline Result<void> CheckCreatedGraphicsDevice(const IDevice& device, const DeviceDesc& request,
                                                              RequirementReport* report) noexcept {
    if (device.IsLost() || device.GetEpoch() == 0u) {
        return Error{ErrorCode::DeviceLost, "RHI.Factory", "device unavailable during creation", 0u};
    }
    const DeviceCaps caps = device.GetCaps();
    const DeviceRequirements requirements{request.backend, request.requiredFeatures, request.optionalFeatures,
                                          request.requestedLimits, true};
    const RequirementReport checked = CheckDeviceRequirements(caps, requirements);
    if (report != nullptr) {
        *report = checked;
    }
    if (device.GetBackendType() != request.backend || !checked.satisfied) {
        return Error{ErrorCode::UnsupportedPlatform, "RHI.Factory", "device does not satisfy graphics profile", 0u};
    }
    return Result<void>::Success();
}

// A failed postcondition drops the concrete owner, including its original deleter.
template <typename Device>
[[nodiscard]] Result<Unique<Device>> CheckGraphicsOwner(Result<Unique<Device>> created,
                                                         const DeviceDesc& request,
                                                         RequirementReport* report) noexcept {
    if (created.IsErr()) {
        return created.GetError();
    }
    if (!created.Value()) {
        return Error{ErrorCode::InvalidState, "RHI.Factory", "factory returned an empty owner", 0u};
    }
    const auto checked = CheckCreatedGraphicsDevice(*created.Value(), request, report);
    if (checked.IsErr()) {
        return checked.GetError();
    }
    return created;
}

} // namespace detail

// The shell binds exactly one compiled profile. The independent package identity
// comes from ResolveGraphicsProfile, never from the shared ESSL backend number.
// The factory borrows native window/surface handles privately and runs once.
template <GraphicsProfile Compiled, typename Factory>
[[nodiscard]] auto CreateGraphicsDevice(GraphicsProfile package, const DeviceDesc& request, Factory&& factory,
                                         RequirementReport* report = nullptr) noexcept -> decltype(factory(request)) {
    constexpr BackendType backend = GraphicsBackend(Compiled);
    static_assert(backend != BackendType::Auto, "a concrete graphics profile is required");
    if (report != nullptr) {
        *report = {};
        report->satisfied = false;
    }
    if (package != Compiled || request.backend != backend) {
        return Error{ErrorCode::IncompatibleContent, "RHI.Factory", "compiled, package or requested backend mismatch",
                     static_cast<u32>(package)};
    }
    if constexpr (std::is_pointer_v<std::remove_reference_t<Factory>>) {
        if (factory == nullptr) {
            return Error{ErrorCode::MissingDependency, "RHI.Factory", "device factory unavailable", 0u};
        }
    }
    return detail::CheckGraphicsOwner(factory(request), request, report);
}

} // namespace nova::rhi

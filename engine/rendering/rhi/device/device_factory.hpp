#pragma once

#include <type_traits>

#include "device/device.hpp"
#include "memory/ownership.hpp"

namespace nova::rhi {

[[nodiscard]] constexpr bool IsConcreteGraphicsBackend(BackendType backend) noexcept {
    switch (backend) {
        case BackendType::WebGL2:
        case BackendType::Vulkan:
        case BackendType::D3D12:
        case BackendType::Metal:
        case BackendType::WebGPU: return true;
        case BackendType::Auto:
        case BackendType::Null: break;
    }
    return false;
}

[[nodiscard]] constexpr bool IsSelectableGraphicsProfile(GraphicsProfile compiled, GraphicsProfile package,
                                                         BackendType requested) noexcept {
    const BackendType backend = GraphicsBackend(compiled);
    return compiled != GraphicsProfile::Invalid && IsConcreteGraphicsBackend(backend) && package == compiled &&
           requested == backend;
}

namespace detail {

[[nodiscard]] inline Result<void> CheckCreatedGraphicsDevice(const IDevice& device, const DeviceDesc& request,
                                                             RequirementReport* report) noexcept {
    const u32 epoch = device.GetEpoch();
    if (device.IsLost() || epoch == 0u || epoch > kHandleEpochMask) {
        return NOVA_RHI_MAKE_ERROR(ErrorCode::DeviceLost, "RHI.Factory", "device unavailable during creation", 0u);
    }
    const BackendType actualBackend = device.GetBackendType();
    const DeviceCaps caps = device.GetCaps();
    const DeviceRequirements requirements{request.backend, request.requiredFeatures, request.optionalFeatures,
                                          request.requestedLimits, true};
    RequirementReport checked = CheckDeviceRequirements(caps, requirements);
    const bool backendValid = IsConcreteGraphicsBackend(request.backend) &&
                              IsConcreteGraphicsBackend(actualBackend) && actualBackend == request.backend &&
                              caps.backend == request.backend;
    if (!backendValid) {
        checked.satisfied = false;
        checked.mismatch.backendMismatch = true;
        checked.mismatch.requestedBackend = request.backend;
        checked.mismatch.actualBackend = actualBackend != request.backend ? actualBackend : caps.backend;
    }
    if (report != nullptr) {
        *report = checked;
    }
    if (!backendValid || !checked.satisfied) {
        return NOVA_RHI_MAKE_ERROR(ErrorCode::UnsupportedPlatform, "RHI.Factory",
                                   "device does not satisfy graphics profile", 0u);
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
        return NOVA_RHI_MAKE_ERROR(ErrorCode::InvalidState, "RHI.Factory", "factory returned an empty owner", 0u);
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
    static_assert(IsConcreteGraphicsBackend(backend), "a concrete graphics profile is required");
    if (report != nullptr) {
        *report = {};
        report->satisfied = false;
    }
    if (!IsSelectableGraphicsProfile(Compiled, package, request.backend)) {
        if (report != nullptr) {
            report->mismatch.backendMismatch = true;
            report->mismatch.requestedBackend = request.backend;
            report->mismatch.actualBackend = backend;
        }
        return NOVA_RHI_MAKE_ERROR(ErrorCode::IncompatibleContent, "RHI.Factory",
                                   "compiled, package or requested backend mismatch", static_cast<u32>(package));
    }
    if constexpr (std::is_pointer_v<std::remove_reference_t<Factory>>) {
        if (factory == nullptr) {
            return NOVA_RHI_MAKE_ERROR(ErrorCode::MissingDependency, "RHI.Factory", "device factory unavailable", 0u);
        }
    }
    return detail::CheckGraphicsOwner(factory(request), request, report);
}

} // namespace nova::rhi

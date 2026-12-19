#pragma once

#include <stdint.h>

#include "text/string_view.hpp"

// Compile-time Spine extension gate (P03, docs/architecture/presentation/spine.md §1).
// When NOVA_ENABLE_SPINE is 0 (default), the Spine private bridge is NOT compiled or
// linked into target binaries and introduces zero runtime symbols or pools.
#ifndef NOVA_ENABLE_SPINE
#define NOVA_ENABLE_SPINE 0
#endif

// Official Esoteric Software spine-cpp 4.2 vendor runtime flag.
// Enabled (1) when configured with -DNOVA_ENABLE_SPINE=ON -DNOVA_SPINE_VENDOR_DIR=<locked-4.2-path>.
// Pinned upstream commit: EsotericSoftware/spine-runtimes@0cc0803ea7003a51a1939b87262c8bedb4986494 (branch 4.2).
#ifndef NOVA_SPINE_VENDOR_RUNTIME
#define NOVA_SPINE_VENDOR_RUNTIME 0
#endif

namespace nova::spine {

inline constexpr uint16_t kSpineLockedExportMajor = 4u;
inline constexpr uint16_t kSpineLockedExportMinor = 2u;
inline constexpr uint16_t kSpineReferenceExportPatch = 43u;
inline constexpr uint16_t kSpineBridgeContractVersion = 1u;

enum class SpineRuntimeBackendKind : uint8_t {
    Disabled = 0,
    ContractMock = 1,
    OfficialVendor42 = 2,
};

struct SpineAdmissionInfo {
    uint16_t bridgeContractVersion = kSpineBridgeContractVersion;
    uint16_t lockedExportMajor = kSpineLockedExportMajor;
    uint16_t lockedExportMinor = kSpineLockedExportMinor;
    uint16_t referenceExportPatch = kSpineReferenceExportPatch;
    SpineRuntimeBackendKind backendKind = SpineRuntimeBackendKind::Disabled;
    bool compileTimeEnabled = false;
    bool officialVendorAdmitted = false;
    bool supportsParallelWorkingDomains = false;
    StringView vendorLockId{};
    StringView licenseStatus{};
};

[[nodiscard]] constexpr SpineAdmissionInfo QuerySpineAdmissionInfo() noexcept {
    SpineAdmissionInfo info{};
#if NOVA_ENABLE_SPINE
    info.compileTimeEnabled = true;
    info.supportsParallelWorkingDomains = true;
#if NOVA_SPINE_VENDOR_RUNTIME
    info.backendKind = SpineRuntimeBackendKind::OfficialVendor42;
    info.officialVendorAdmitted = true;
    info.vendorLockId = StringView::FromBytes("spine-cpp-4.2@0cc0803ea700", 26);
    info.licenseStatus = StringView::FromBytes("Esoteric-Spine-Runtimes-4.2-Admitted", 36);
#else
    info.backendKind = SpineRuntimeBackendKind::ContractMock;
    info.officialVendorAdmitted = false;
    info.vendorLockId = StringView::FromBytes("contract-mock-no-vendor-dir", 27);
    info.licenseStatus = StringView::FromBytes("CONTRACT_MOCK_PASS_NOVA_SPINE_VENDOR_DIR", 40);
#endif
#else
    info.compileTimeEnabled = false;
    info.backendKind = SpineRuntimeBackendKind::Disabled;
    info.officialVendorAdmitted = false;
    info.supportsParallelWorkingDomains = false;
    info.vendorLockId = StringView::FromBytes("disabled", 8);
    info.licenseStatus = StringView::FromBytes("DISABLED_ZERO_VENDOR_SYMBOLS", 28);
#endif
    return info;
}

[[nodiscard]] constexpr bool IsSpineCompileTimeEnabled() noexcept {
#if NOVA_ENABLE_SPINE
    return true;
#else
    return false;
#endif
}

[[nodiscard]] constexpr bool IsOfficialSpineVendorAdmitted() noexcept {
#if NOVA_ENABLE_SPINE && NOVA_SPINE_VENDOR_RUNTIME
    return true;
#else
    return false;
#endif
}

} // namespace nova::spine

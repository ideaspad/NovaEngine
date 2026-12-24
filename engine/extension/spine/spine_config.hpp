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

#if !NOVA_ENABLE_SPINE && NOVA_SPINE_VENDOR_RUNTIME
#error "NOVA_SPINE_VENDOR_RUNTIME=1 requires NOVA_ENABLE_SPINE=1"
#endif

namespace nova::spine {

inline constexpr uint16_t kSpineLockedExportMajor = 4u;
inline constexpr uint16_t kSpineLockedExportMinor = 2u;
inline constexpr uint16_t kSpineReferenceExportPatch = 43u;
inline constexpr uint16_t kSpineBridgeContractVersion = 1u;

// Canonical Spine extension format & runtime capacity limits
// (docs/architecture/presentation/spine.md §2.3, §7.2; reports/core/CORE-37.md).
inline constexpr uint32_t kSpineMaxTotalPayloadBytes = 16u * 1024u * 1024u;
inline constexpr uint32_t kSpineMaxPages = 16u;
inline constexpr uint32_t kSpineMaxBones = 512u;
inline constexpr uint32_t kSpineMaxSlots = 512u;
inline constexpr uint32_t kSpineMaxSkinsPerInstance = 8u;
inline constexpr uint32_t kSpineMaxAttachmentOverridesPerInstance = 16u;
inline constexpr uint32_t kSpineMaxAttachmentVertices = 16384u;
inline constexpr uint32_t kSpineMaxAttachmentIndices = 49152u;
inline constexpr uint32_t kSpineMaxClipContourVertices = 256u;
inline constexpr uint32_t kSpineMaxPoseVertices = 65535u;
inline constexpr uint32_t kSpineMaxPoseIndices = 65535u * 3u;
inline constexpr uint32_t kSpineDefaultMaxEventsPerStep = 64u;
inline constexpr uint32_t kSpineMaxEventsPerLoop = 256u;
inline constexpr uint32_t kSpineMaxEventsPerStepHardCap = kSpineMaxEventsPerLoop;

// CORE-37 event overflow contract: exceeding per-step event buffer capacity MUST be reported
// (via overflowCount / requiredEvents / BufferTooSmall) and NEVER silently truncated.
enum class SpineEventOverflowPolicy : uint8_t {
    ReportOverflow = 0u,
};

struct SpineEventCapacityCheck {
    uint32_t capacity = 0u;
    uint32_t observedCount = 0u;
    uint32_t acceptedCount = 0u;
    uint32_t overflowCount = 0u;
    bool overflowed = false;
};

[[nodiscard]] constexpr SpineEventCapacityCheck EvaluateSpineEventCapacity(
    uint32_t observedEventCount, uint32_t bufferCapacity = kSpineDefaultMaxEventsPerStep) noexcept {
    SpineEventCapacityCheck check{};
    check.capacity = bufferCapacity;
    check.observedCount = observedEventCount;
    if (observedEventCount > bufferCapacity) {
        check.acceptedCount = bufferCapacity;
        check.overflowCount = observedEventCount - bufferCapacity;
        check.overflowed = true;
    } else {
        check.acceptedCount = observedEventCount;
        check.overflowCount = 0u;
        check.overflowed = false;
    }
    return check;
}

[[nodiscard]] constexpr bool IsSpineExportVersionCompatible(
    uint16_t major, uint16_t minor, uint16_t lockedMajor = kSpineLockedExportMajor,
    uint16_t lockedMinor = kSpineLockedExportMinor) noexcept {
    return major == lockedMajor && minor == lockedMinor;
}

struct SpineExtensionLimits {
    uint32_t maxTotalPayloadBytes = kSpineMaxTotalPayloadBytes;
    uint32_t maxPages = kSpineMaxPages;
    uint32_t maxBones = kSpineMaxBones;
    uint32_t maxSlots = kSpineMaxSlots;
    uint32_t maxSkinsPerInstance = kSpineMaxSkinsPerInstance;
    uint32_t maxAttachmentOverridesPerInstance = kSpineMaxAttachmentOverridesPerInstance;
    uint32_t maxAttachmentVertices = kSpineMaxAttachmentVertices;
    uint32_t maxAttachmentIndices = kSpineMaxAttachmentIndices;
    uint32_t maxClipContourVertices = kSpineMaxClipContourVertices;
    uint32_t maxPoseVertices = kSpineMaxPoseVertices;
    uint32_t maxPoseIndices = kSpineMaxPoseIndices;
    uint32_t maxEventsPerStep = kSpineDefaultMaxEventsPerStep;
    uint32_t maxEventsPerLoop = kSpineMaxEventsPerLoop;
    SpineEventOverflowPolicy eventOverflowPolicy = SpineEventOverflowPolicy::ReportOverflow;
};

[[nodiscard]] constexpr bool IsValidSpineExtensionLimits(const SpineExtensionLimits& limits) noexcept {
    if (limits.maxTotalPayloadBytes == 0u || limits.maxPages == 0u || limits.maxBones == 0u || limits.maxSlots == 0u) {
        return false;
    }
    if (limits.maxSkinsPerInstance == 0u || limits.maxAttachmentOverridesPerInstance == 0u) {
        return false;
    }
    if (limits.maxPoseVertices == 0u || limits.maxPoseVertices > kSpineMaxPoseVertices ||
        limits.maxAttachmentVertices > limits.maxPoseVertices || limits.maxAttachmentIndices > limits.maxPoseIndices) {
        return false;
    }
    if (limits.maxEventsPerStep == 0u || limits.maxEventsPerLoop == 0u ||
        limits.maxEventsPerStep > limits.maxEventsPerLoop || limits.maxEventsPerLoop > kSpineMaxEventsPerStepHardCap) {
        return false;
    }
    return limits.eventOverflowPolicy == SpineEventOverflowPolicy::ReportOverflow;
}

static_assert(IsValidSpineExtensionLimits(SpineExtensionLimits{}),
              "Default SpineExtensionLimits must satisfy all Spine capacity invariants");
static_assert(!EvaluateSpineEventCapacity(kSpineDefaultMaxEventsPerStep, kSpineDefaultMaxEventsPerStep).overflowed,
              "Exact per-step event capacity must not report overflow");
static_assert(EvaluateSpineEventCapacity(kSpineDefaultMaxEventsPerStep + 2u, kSpineDefaultMaxEventsPerStep).overflowed &&
                  EvaluateSpineEventCapacity(kSpineDefaultMaxEventsPerStep + 2u, kSpineDefaultMaxEventsPerStep)
                          .overflowCount == 2u,
              "CORE-37 contract: >64 events must report exact overflow count instead of silent truncation");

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

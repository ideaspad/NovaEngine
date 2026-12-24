// Verifies that public P16 / Spine extension headers compile completely standalone
// with zero STL containers and zero Esoteric vendor Spine headers across all three
// build modes (OfficialVendor42, ContractMock, Disabled), and validates Round 7
// spine_config.hpp & spn1_format.hpp compile-time / runtime contracts.
#include <cstdio>

#include "spine_2d.hpp"
#include "spine_config.hpp"
#include "spine_private_bridge.hpp"
#include "spn1_format.hpp"

// Compile-time purity gate: public headers must NEVER leak Esoteric vendor Spine headers.
#if defined(SPINE_SPINE_H) || defined(SPINE_SKELETON_H) || defined(SPINE_ATLAS_H) || defined(SPINE_ANIMATIONSTATE_H)
#error "P16 header purity violation: Esoteric vendor Spine header leaked into public header include graph"
#endif

// Compile-time purity gate: public headers must NEVER leak STL container headers (ADR-0012).
#if defined(_VECTOR_) || defined(_GLIBCXX_VECTOR) || defined(_LIBCPP_VECTOR) || defined(_MAP_) || \
    defined(_GLIBCXX_MAP) || defined(_LIBCPP_MAP) || defined(_UNORDERED_MAP_) || defined(_GLIBCXX_UNORDERED_MAP) || \
    defined(_LIBCPP_UNORDERED_MAP) || defined(_STRING_) || defined(_GLIBCXX_STRING) || defined(_LIBCPP_STRING)
#error "P16 header purity violation: STL container header leaked into public header include graph"
#endif

namespace {

using namespace nova::spine;
using namespace nova::spine_2d;

// Compile-time gate flag consistency across OfficialVendor42 / ContractMock / Disabled.
static_assert(IsSpineCompileTimeEnabled() == (NOVA_ENABLE_SPINE != 0),
              "IsSpineCompileTimeEnabled() must match NOVA_ENABLE_SPINE");
static_assert(IsOfficialSpineVendorAdmitted() == (NOVA_ENABLE_SPINE != 0 && NOVA_SPINE_VENDOR_RUNTIME != 0),
              "IsOfficialSpineVendorAdmitted() must match NOVA_ENABLE_SPINE && NOVA_SPINE_VENDOR_RUNTIME");
static_assert(SpinePrivateBridge::IsCompileTimeEnabled() == IsSpineCompileTimeEnabled(),
              "SpinePrivateBridge::IsCompileTimeEnabled() must match spine_config.hpp");

// Compile-time admission metadata invariants (Round 7 spine_config.hpp).
constexpr SpineAdmissionInfo kProbeAdmission = QuerySpineAdmissionInfo();
static_assert(kProbeAdmission.bridgeContractVersion == kSpineBridgeContractVersion);
static_assert(kProbeAdmission.lockedExportMajor == 4u && kProbeAdmission.lockedExportMinor == 2u);
static_assert(kProbeAdmission.referenceExportPatch == 43u);
static_assert(kProbeAdmission.compileTimeEnabled == IsSpineCompileTimeEnabled());
static_assert(kProbeAdmission.officialVendorAdmitted == IsOfficialSpineVendorAdmitted());
static_assert(kProbeAdmission.supportsParallelWorkingDomains == IsSpineCompileTimeEnabled());
static_assert(!kProbeAdmission.vendorLockId.IsEmpty());
static_assert(!kProbeAdmission.licenseStatus.IsEmpty());
#if NOVA_ENABLE_SPINE && NOVA_SPINE_VENDOR_RUNTIME
static_assert(kProbeAdmission.backendKind == SpineRuntimeBackendKind::OfficialVendor42);
#elif NOVA_ENABLE_SPINE
static_assert(kProbeAdmission.backendKind == SpineRuntimeBackendKind::ContractMock);
#else
static_assert(kProbeAdmission.backendKind == SpineRuntimeBackendKind::Disabled);
#endif

// Round 7 spine_config.hpp version compatibility, capacity limits, and CORE-37 overflow invariants.
static_assert(IsSpineExportVersionCompatible(4u, 2u));
static_assert(!IsSpineExportVersionCompatible(4u, 1u));
static_assert(!IsSpineExportVersionCompatible(4u, 3u));
static_assert(!IsSpineExportVersionCompatible(3u, 2u));
static_assert(!IsSpineExportVersionCompatible(5u, 2u));
static_assert(IsValidSpineExtensionLimits(SpineExtensionLimits{}));
static_assert(EvaluateSpineEventCapacity(0u).acceptedCount == 0u && !EvaluateSpineEventCapacity(0u).overflowed);
static_assert(EvaluateSpineEventCapacity(kSpineDefaultMaxEventsPerStep).acceptedCount == kSpineDefaultMaxEventsPerStep &&
              !EvaluateSpineEventCapacity(kSpineDefaultMaxEventsPerStep).overflowed);
static_assert(EvaluateSpineEventCapacity(kSpineDefaultMaxEventsPerStep + 1u).acceptedCount ==
                  kSpineDefaultMaxEventsPerStep &&
              EvaluateSpineEventCapacity(kSpineDefaultMaxEventsPerStep + 1u).overflowCount == 1u &&
              EvaluateSpineEventCapacity(kSpineDefaultMaxEventsPerStep + 1u).overflowed);
static_assert(EvaluateSpineEventCapacity(1u, 0u).acceptedCount == 0u &&
              EvaluateSpineEventCapacity(1u, 0u).overflowCount == 1u &&
              EvaluateSpineEventCapacity(1u, 0u).overflowed);

// Round 7 spn1_format.hpp wire-size and capability constants (SDK-independent across all modes).
static_assert(kNbl1EnvelopeBytes == 4u);
static_assert(kSpn1HeaderBytes == 64u);
static_assert(kSpn1PageEntryBytes == 24u);
static_assert(kSpn1CapacityTableBytes == 32u);
static_assert(kSpn1MinPayloadBytes == 122u);
static_assert(kSpn1Version == 1u);
static_assert(kSpn1CatalogKind == 8u);
static_assert(kSpn1KnownCapabilityMask ==
              (kSpn1CapTwoColorTint | kSpn1CapSequence | kSpn1CapClipping | kSpn1CapBlendScreen));

int gProbeChecks = 0;

bool Expect(bool cond, const char* expr, int line) noexcept {
    ++gProbeChecks;
    if (!cond) {
        std::fprintf(stderr, "[P16-PURITY FAIL] line %d: %s\n", line, expr);
        return false;
    }
    return true;
}

#define PROBE_CHECK(expr)                      \
    do {                                       \
        if (!Expect((expr), #expr, __LINE__))  \
            return 1;                          \
    } while (0)

} // namespace

int main() {
    // Dark-color packing purity & clamping checks.
    const SpineDarkColor2D dark = PackDarkColorRGBA8(0.2f, 0.1f, 0.0f);
    PROBE_CHECK((dark.darkRGBA & 0xFF000000u) == 0u);
    const SpineDarkColor2D darkClamped = PackDarkColorRGBA8(-1.0f, 0.5f, 2.5f);
    PROBE_CHECK((darkClamped.darkRGBA & 0x000000FFu) == 0u);
    PROBE_CHECK(((darkClamped.darkRGBA >> 16u) & 0xFFu) == 255u);
    PROBE_CHECK((darkClamped.darkRGBA & 0xFF000000u) == 0u);

    // Runtime verification of mode-specific admission metadata.
    const SpineAdmissionInfo info = QuerySpineAdmissionInfo();
    PROBE_CHECK(info.bridgeContractVersion == kSpineBridgeContractVersion);
    PROBE_CHECK(info.compileTimeEnabled == IsSpineCompileTimeEnabled());
    PROBE_CHECK(info.officialVendorAdmitted == IsOfficialSpineVendorAdmitted());
#if NOVA_ENABLE_SPINE && NOVA_SPINE_VENDOR_RUNTIME
    PROBE_CHECK(info.backendKind == SpineRuntimeBackendKind::OfficialVendor42);
    PROBE_CHECK(info.vendorLockId == nova::StringView("spine-cpp-4.2@0cc0803ea700"));
    PROBE_CHECK(info.licenseStatus == nova::StringView("Esoteric-Spine-Runtimes-4.2-Admitted"));
#elif NOVA_ENABLE_SPINE
    PROBE_CHECK(info.backendKind == SpineRuntimeBackendKind::ContractMock);
    PROBE_CHECK(info.vendorLockId == nova::StringView("contract-mock-no-vendor-dir"));
    PROBE_CHECK(info.licenseStatus == nova::StringView("CONTRACT_MOCK_PASS_NOVA_SPINE_VENDOR_DIR"));
#else
    PROBE_CHECK(info.backendKind == SpineRuntimeBackendKind::Disabled);
    PROBE_CHECK(info.vendorLockId == nova::StringView("disabled"));
    PROBE_CHECK(info.licenseStatus == nova::StringView("DISABLED_ZERO_VENDOR_SYMBOLS"));
#endif

    // SDK-independent SPN1 budget and CORE-37 event capacity helpers work identically in every mode.
    PROBE_CHECK(ValidateSpn1BudgetLimits(Spn1BudgetLimits{}).IsOk());
    Spn1CapacityTable cap{};
    cap.boneCount = 1u;
    cap.slotCount = 1u;
    cap.maxPoseVertices = 4u;
    cap.maxPoseIndices = 6u;
    cap.maxEventsPerLoop = kSpineDefaultMaxEventsPerStep + 3u;
    PROBE_CHECK(ValidateSpn1CapacityTable(cap).IsOk());
    const SpineEventCapacityCheck evCheck = EvaluateSpn1EventCapacity(cap);
    PROBE_CHECK(evCheck.overflowed && evCheck.overflowCount == 3u &&
                evCheck.acceptedCount == kSpineDefaultMaxEventsPerStep);

    std::printf("[P16-PURITY PASS] %d runtime checks + compile-time purity/contract static_asserts passed.\n",
                gProbeChecks);
    return 0;
}

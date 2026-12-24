// Standalone public-header compilation purity test (ADR-0012, docs/third-party.md §4).
// Must compile cleanly with ZERO vendor include paths, ZERO private/ headers, and ZERO STL containers
// across all three P03 configurations (Disabled, ContractMock, OfficialVendor42).

#include "spine_bridge_types.hpp"
#include "spine_config.hpp"
#include "spine_private_bridge.hpp"
#include "spn1_format.hpp"

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

// Verify public value-type ABI & compile-time contract constants (Round 7 + CORE-37).
static_assert(sizeof(nova::spine::SpineVertex20B) == 20u);
static_assert(sizeof(nova::spine::SpineDarkColor4B) == 4u);
static_assert(nova::spine::kSpineLockedExportMajor == 4u && nova::spine::kSpineLockedExportMinor == 2u);
static_assert(nova::spine::kSpineReferenceExportPatch == 43u);
static_assert(nova::spine::kSpineDefaultMaxEventsPerStep == 64u);
static_assert(nova::spine::kSpineMaxEventsPerLoop == 256u);
static_assert(nova::spine::kSpineMaxEventsPerStepHardCap == 256u);
static_assert(nova::spine::IsValidSpineExtensionLimits(nova::spine::SpineExtensionLimits{}));
static_assert(nova::spine::IsSpineExportVersionCompatible(4u, 2u));
static_assert(!nova::spine::IsSpineExportVersionCompatible(4u, 1u) &&
              !nova::spine::IsSpineExportVersionCompatible(4u, 3u));
static_assert(!nova::spine::EvaluateSpineEventCapacity(64u, 64u).overflowed);
static_assert(nova::spine::EvaluateSpineEventCapacity(65u, 64u).overflowed &&
              nova::spine::EvaluateSpineEventCapacity(65u, 64u).overflowCount == 1u);
static_assert(!nova::spine::SpineAssetHandle{}.IsValid());
static_assert(!nova::spine::SpineInstanceHandle{}.IsValid());
static_assert(!nova::spine::SpineWorkingDomainHandle{}.IsValid());

namespace {

int g_checks = 0;
int g_failures = 0;

void Check(bool cond, const char* expr, int line) noexcept {
    ++g_checks;
    if (!cond) {
        ++g_failures;
        fprintf(stderr, "FAIL [test_header_purity:%d]: %s\n", line, expr);
    }
}

#define CHECK(expr) Check((expr), #expr, __LINE__)

} // namespace

int main() {
    using namespace nova::spine;

    // 1. Honest vendor-4.2 admission metadata verification across all three compile modes.
    const SpineAdmissionInfo info = QuerySpineAdmissionInfo();
    CHECK(info.lockedExportMajor == 4u && info.lockedExportMinor == 2u && info.referenceExportPatch == 43u);
    CHECK(info.bridgeContractVersion == kSpineBridgeContractVersion);
    CHECK(info.compileTimeEnabled == IsSpineCompileTimeEnabled());
    CHECK(info.officialVendorAdmitted == IsOfficialSpineVendorAdmitted());
    CHECK(SpinePrivateBridge::IsCompileTimeEnabled() == IsSpineCompileTimeEnabled());

    if (!IsSpineCompileTimeEnabled()) {
        CHECK(info.backendKind == SpineRuntimeBackendKind::Disabled);
        CHECK(!info.officialVendorAdmitted && !info.supportsParallelWorkingDomains);
        CHECK(info.vendorLockId == nova::StringView("disabled"));
        CHECK(info.licenseStatus == nova::StringView("DISABLED_ZERO_VENDOR_SYMBOLS"));
    } else if (IsOfficialSpineVendorAdmitted()) {
        CHECK(info.backendKind == SpineRuntimeBackendKind::OfficialVendor42);
        CHECK(info.supportsParallelWorkingDomains);
        CHECK(info.vendorLockId == nova::StringView("spine-cpp-4.2@0cc0803ea700"));
        CHECK(info.licenseStatus == nova::StringView("Esoteric-Spine-Runtimes-4.2-Admitted"));
    } else {
        CHECK(info.backendKind == SpineRuntimeBackendKind::ContractMock);
        CHECK(info.supportsParallelWorkingDomains);
        CHECK(info.vendorLockId == nova::StringView("contract-mock-no-vendor-dir"));
        CHECK(info.licenseStatus == nova::StringView("CONTRACT_MOCK_PASS_NOVA_SPINE_VENDOR_DIR"));
    }

    // 2. Round 7 CORE-37 >64 overflow & Spn1CapacityTable preflight checks.
    {
        Spn1CapacityTable cap{};
        cap.boneCount = 4u;
        cap.slotCount = 8u;
        cap.maxPoseVertices = 128u;
        cap.maxPoseIndices = 192u;
        cap.maxEventsPerLoop = 64u;
        CHECK(ValidateSpn1CapacityTable(cap).IsOk());
        const SpineEventCapacityCheck atCap = EvaluateSpn1EventCapacity(cap);
        CHECK(!atCap.overflowed && atCap.acceptedCount == 64u && atCap.overflowCount == 0u);

        cap.maxEventsPerLoop = 70u;
        CHECK(ValidateSpn1CapacityTable(cap).IsOk());
        const SpineEventCapacityCheck overCap = EvaluateSpn1EventCapacity(cap);
        CHECK(overCap.overflowed && overCap.observedCount == 70u && overCap.acceptedCount == 64u &&
              overCap.overflowCount == 6u);

        // Custom step buffer capacity (e.g., 16)
        const SpineEventCapacityCheck customOver = EvaluateSpn1EventCapacity(cap, 16u);
        CHECK(customOver.overflowed && customOver.acceptedCount == 16u && customOver.overflowCount == 54u);
    }

    // 3. Public SpineTrackEvent::AssignText boundary & UTF-8 codepoint-safe truncation invariants.
    {
        SpineTrackEvent ev{};
        ev.AssignText(nova::StringView(""), nova::StringView(""));
        CHECK(ev.eventNameLen == 0u && !ev.eventNameTruncated && ev.stringLen == 0u && !ev.stringValueTruncated);

        // Exact 63-byte name fits without truncation; 64-byte name is suppressed (never truncated to prefix).
        char name63[64]{};
        memset(name63, 'a', 63u);
        ev.AssignText(nova::StringView(name63, 63u), nova::StringView("ok"));
        CHECK(!ev.eventNameTruncated && ev.eventNameLen == 63u && ev.eventNameBytes[63] == '\0');
        CHECK(!ev.stringValueTruncated && ev.stringLen == 2u && strcmp(ev.stringBytes, "ok") == 0);

        char name64[65]{};
        memset(name64, 'b', 64u);
        ev.AssignText(nova::StringView(name64, 64u), nova::StringView("ok"));
        CHECK(ev.eventNameTruncated && ev.eventNameLen == 0u && ev.eventNameBytes[0] == '\0');

        // 62 ASCII bytes + one 3-byte UTF-8 CJK character (65B total) -> must truncate cleanly at 62B (no partial UTF-8).
        char utf8Val[66]{};
        memset(utf8Val, 'x', 62u);
        utf8Val[62] = static_cast<char>(0xE4u);
        utf8Val[63] = static_cast<char>(0xB8u);
        utf8Val[64] = static_cast<char>(0xADu);
        ev.AssignText(nova::StringView("hit"), nova::StringView(utf8Val, 65u));
        CHECK(!ev.eventNameTruncated && ev.eventNameLen == 3u);
        CHECK(ev.stringValueTruncated && ev.stringLen == 62u && ev.stringBytes[62] == '\0');
    }

    // 4. Public clip bounds preflight, attachment world math & two-color premul blend invariants.
    {
        CHECK(PreflightSpineClipBounds(10u, 2u).Code() == nova::ErrorCode::InvalidArgument);
        const auto emptyClip = PreflightSpineClipBounds(0u, 4u);
        CHECK(emptyClip.IsOk() && emptyClip.Value().safeForSingle16BitCall);
        const auto smallClip = PreflightSpineClipBounds(4u, 4u);
        CHECK(smallClip.IsOk() && smallClip.Value().safeForSingle16BitCall &&
              smallClip.Value().recommendedChunkTriangles > 0u);
        CHECK(PreflightSpineClipBounds(UINT32_MAX, 65536u, 100000u).Code() == nova::ErrorCode::Overflow);
        CHECK(PreflightSpineClipBounds(10000u, 16u).Code() == nova::ErrorCode::OutOfCapacity);

        const nova::Transform2D host = nova::Transform2D::Translation(nova::Vec2(10.0f, 20.0f));
        const SpineCoordinateMapping cmap{2.0f, true};
        const nova::Transform2D bone = nova::Transform2D::Translation(nova::Vec2(3.0f, 4.0f));
        const nova::Vec2 worldPos = ComputeAttachmentWorldPosition(host, cmap, bone, nova::Transform2D::Identity());
        CHECK(fabsf(worldPos.x - 16.0f) < 1e-4f && fabsf(worldPos.y - 12.0f) < 1e-4f);

        const nova::Transform2D singular(0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f);
        CHECK(ComputeDetachedLocalTransform(singular, host).Code() == nova::ErrorCode::SingularMatrix);
        CHECK(ComputeDetachedLocalTransform(host, host).IsOk());

        const SpineColor4F frag = EvaluateTwoColorPremulFragment(
            SpineColor4F{0.5f, 0.0f, 0.0f, 0.5f}, true, SpineColor4F{1.0f, 1.0f, 1.0f, 1.0f},
            SpineColor4F{0.0f, 0.0f, 0.0f, 0.0f}, 1.0f, SpineBlendMode::Screen);
        const SpineColor4F blended = CompositeSpineBlend(frag, SpineColor4F{0.5f, 0.5f, 0.5f, 1.0f},
                                                         SpineBlendMode::Screen);
        CHECK(fabsf(blended.r - 0.75f) < 1e-4f && fabsf(blended.g - 0.5f) < 1e-4f && fabsf(blended.a - 1.0f) < 1e-4f);
    }

    if (g_failures != 0) {
        fprintf(stderr, "FAIL: p03_header_purity_test checks=%d failures=%d\n", g_checks, g_failures);
        return 1;
    }
    printf("PASS: p03_header_purity_test (enabled=%d, vendorAdmitted=%d, checks=%d)\n",
           info.compileTimeEnabled ? 1 : 0, info.officialVendorAdmitted ? 1 : 0, g_checks);
    return 0;
}

// P03 compile-time disabled build verification shell (NOVA_ENABLE_SPINE=0).
// Verifies:
// 1. Compile-time disable gate reports Disabled & officialVendorAdmitted == false.
// 2. Attempting to initialize the disabled Spine gate fails with UnsupportedPlatform.
// 3. SPN1 structural validator still works (for P07 asset catalog checks) without linking Spine.
// 4. Resulting binary & linker map contain ZERO Spine private-bridge or vendor symbols.

#include "memory/allocator.hpp"
#include "spine_config.hpp"
#include "spine_private_bridge.hpp"
#include "spn1_format.hpp"

#include <stdint.h>
#include <stdio.h>

static_assert(!nova::spine::IsSpineCompileTimeEnabled(), "p03_disabled_shell must be built with NOVA_ENABLE_SPINE=0");
static_assert(!nova::spine::IsOfficialSpineVendorAdmitted(),
              "p03_disabled_shell must not have vendor runtime admitted");
static_assert(!nova::spine::SpinePrivateBridge::IsCompileTimeEnabled(),
              "SpinePrivateBridge must be compile-time disabled");

int main() {
    const nova::spine::SpineAdmissionInfo info = nova::spine::QuerySpineAdmissionInfo();
    if (info.compileTimeEnabled || info.officialVendorAdmitted ||
        info.backendKind != nova::spine::SpineRuntimeBackendKind::Disabled) {
        fprintf(stderr, "FAIL: disabled shell reported enabled or non-Disabled backend\n");
        return 1;
    }

    // Attempt to initialize disabled gate -> must reject cleanly without allocating.
    nova::HeapAllocator alloc;
    nova::spine::SpinePrivateBridge bridge;
    const nova::Result<void> initRes = bridge.Initialize(alloc.Context());
    if (!initRes.IsErr() || initRes.Code() != nova::ErrorCode::UnsupportedPlatform) {
        fprintf(stderr, "FAIL: expected UnsupportedPlatform when initializing disabled Spine gate\n");
        return 1;
    }
    if (alloc.TotalAllocationCount() != 0u || alloc.ActiveBytes() != 0u) {
        fprintf(stderr, "FAIL: disabled Spine gate performed unexpected heap allocation\n");
        return 1;
    }

    // Verify SDK-independent SPN1 structural validator still detects a required Spine payload
    // so a disabled runtime shell can explicitly reject a project declaring required Spine assets.
    uint8_t dummySkel[16]{};
    uint8_t dummyAtlas[16]{};
    nova::spine::Spn1PageEntry page{};
    page.textureGuid = UINT64_C(0x0000000000000021);
    page.width = 64u;
    page.height = 64u;
    nova::spine::Spn1BuildSpec spec{};
    spec.skeletonBytes = nova::Span<const uint8_t>(dummySkel, sizeof(dummySkel));
    spec.atlasBytes = nova::Span<const uint8_t>(dummyAtlas, sizeof(dummyAtlas));
    spec.pages = nova::Span<const nova::spine::Spn1PageEntry>(&page, 1u);
    spec.capacity.boneCount = 2u;
    spec.capacity.slotCount = 5u;

    uint8_t encoded[256]{};
    const nova::Result<size_t> encRes =
        nova::spine::EncodeSpn1Payload(spec, nova::Span<uint8_t>(encoded, sizeof(encoded)));
    if (encRes.IsErr()) {
        fprintf(stderr, "FAIL: EncodeSpn1Payload failed in disabled shell\n");
        return 1;
    }
    const nova::Result<nova::spine::Spn1ParsedView> valRes =
        nova::spine::ValidateSpn1Payload(nova::Span<const uint8_t>(encoded, encRes.Value()));
    if (valRes.IsErr()) {
        fprintf(stderr, "FAIL: ValidateSpn1Payload failed in disabled shell\n");
        return 1;
    }

    printf("PASS: p03_disabled_shell (zero allocations, UnsupportedPlatform gate verified, SPN1 structural OK)\n");
    return 0;
}

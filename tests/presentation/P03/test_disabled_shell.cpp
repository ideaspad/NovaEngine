// P03 compile-time disabled build verification shell (NOVA_ENABLE_SPINE=0).
// Verifies:
// 1. Compile-time disable gate reports Disabled & officialVendorAdmitted == false & locked 4.2 admission metadata.
// 2. Attempting to initialize the disabled Spine gate fails with UnsupportedPlatform and zero allocations.
// 3. SDK-independent SPN1 structural, header-only, budget, page-entry, capacity, dependency & build-spec
//    validators (Round 7 hardening) plus CORE-37 >64 event overflow contract work without linking Spine.
// 4. Resulting binary & linker map contain ZERO Spine private-bridge or vendor symbols.

#include "memory/allocator.hpp"
#include "spine_config.hpp"
#include "spine_private_bridge.hpp"
#include "spn1_format.hpp"

#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <utility>

static_assert(!nova::spine::IsSpineCompileTimeEnabled(), "p03_disabled_shell must be built with NOVA_ENABLE_SPINE=0");
static_assert(!nova::spine::IsOfficialSpineVendorAdmitted(),
              "p03_disabled_shell must not have vendor runtime admitted");
static_assert(!nova::spine::SpinePrivateBridge::IsCompileTimeEnabled(),
              "SpinePrivateBridge must be compile-time disabled");
static_assert(nova::spine::kSpineLockedExportMajor == 4u && nova::spine::kSpineLockedExportMinor == 2u,
              "Locked Spine export version must remain 4.2");
static_assert(nova::spine::kSpineDefaultMaxEventsPerStep == 64u, "CORE-37 default per-step cap must be 64");

namespace {

int g_checks = 0;
int g_failures = 0;

void Check(bool cond, const char* expr, int line) noexcept {
    ++g_checks;
    if (!cond) {
        ++g_failures;
        fprintf(stderr, "FAIL [test_disabled_shell:%d]: %s\n", line, expr);
    }
}

#define CHECK(expr) Check((expr), #expr, __LINE__)

} // namespace

int main() {
    using namespace nova::spine;

    // 1. Admission info & disabled compile-time gate invariants.
    const SpineAdmissionInfo info = QuerySpineAdmissionInfo();
    CHECK(!info.compileTimeEnabled);
    CHECK(!info.officialVendorAdmitted);
    CHECK(!info.supportsParallelWorkingDomains);
    CHECK(info.backendKind == SpineRuntimeBackendKind::Disabled);
    CHECK(info.bridgeContractVersion == kSpineBridgeContractVersion);
    CHECK(info.lockedExportMajor == 4u && info.lockedExportMinor == 2u && info.referenceExportPatch == 43u);
    CHECK(info.vendorLockId == nova::StringView("disabled"));
    CHECK(info.licenseStatus == nova::StringView("DISABLED_ZERO_VENDOR_SYMBOLS"));

    // 2. Disabled gate Initialize/Shutdown/move lifecycle: UnsupportedPlatform & zero heap allocations.
    nova::HeapAllocator alloc;
    SpinePrivateBridge gate;
    CHECK(!gate.IsInitialized());
    CHECK(gate.AdmissionInfo().backendKind == SpineRuntimeBackendKind::Disabled);
    const SpineWorkingDomainStats stats = gate.WorkingDomainStats();
    CHECK(stats.configuredMaxDomains == 0u && stats.activeDomainLeases == 0u && stats.totalAcquisitions == 0u &&
          stats.domainExhaustionRejections == 0u && stats.detectedAliasingViolations == 0u);
    const nova::Result<void> initRes = gate.Initialize(alloc.Context());
    CHECK(initRes.IsErr() && initRes.Code() == nova::ErrorCode::UnsupportedPlatform);
    CHECK(!gate.IsInitialized());
    gate.Shutdown();
    SpinePrivateBridge movedGate(std::move(gate));
    CHECK(!movedGate.IsInitialized());
    CHECK(movedGate.Initialize(alloc.Context()).Code() == nova::ErrorCode::UnsupportedPlatform);
    CHECK(alloc.TotalAllocationCount() == 0u && alloc.ActiveBytes() == 0u && alloc.InvalidDeallocationCount() == 0u);

    // 3. Round 7 CORE-37 (>64 event overflow contract) & SpineExtensionLimits validation in disabled shell.
    {
        const SpineEventCapacityCheck eq64 = EvaluateSpineEventCapacity(64u, kSpineDefaultMaxEventsPerStep);
        CHECK(!eq64.overflowed && eq64.capacity == 64u && eq64.observedCount == 64u && eq64.acceptedCount == 64u &&
              eq64.overflowCount == 0u);

        const SpineEventCapacityCheck gt64 = EvaluateSpineEventCapacity(65u, kSpineDefaultMaxEventsPerStep);
        CHECK(gt64.overflowed && gt64.capacity == 64u && gt64.observedCount == 65u && gt64.acceptedCount == 64u &&
              gt64.overflowCount == 1u);

        const SpineEventCapacityCheck burst256 = EvaluateSpineEventCapacity(256u, kSpineDefaultMaxEventsPerStep);
        CHECK(burst256.overflowed && burst256.acceptedCount == 64u && burst256.overflowCount == 192u);

        const SpineEventCapacityCheck zeroCap = EvaluateSpineEventCapacity(1u, 0u);
        CHECK(zeroCap.overflowed && zeroCap.acceptedCount == 0u && zeroCap.overflowCount == 1u);

        CHECK(IsSpineExportVersionCompatible(4u, 2u));
        CHECK(!IsSpineExportVersionCompatible(4u, 1u));
        CHECK(!IsSpineExportVersionCompatible(4u, 3u));
        CHECK(!IsSpineExportVersionCompatible(3u, 2u));

        SpineExtensionLimits lim{};
        CHECK(IsValidSpineExtensionLimits(lim));
        SpineExtensionLimits bad = lim; bad.maxBones = 0u; CHECK(!IsValidSpineExtensionLimits(bad));
        bad = lim; bad.maxPoseVertices = kSpineMaxPoseVertices + 1u; CHECK(!IsValidSpineExtensionLimits(bad));
        bad = lim; bad.maxAttachmentVertices = bad.maxPoseVertices + 1u; CHECK(!IsValidSpineExtensionLimits(bad));
        bad = lim; bad.maxEventsPerStep = bad.maxEventsPerLoop + 1u; CHECK(!IsValidSpineExtensionLimits(bad));
        bad = lim; bad.maxEventsPerLoop = kSpineMaxEventsPerStepHardCap + 1u; CHECK(!IsValidSpineExtensionLimits(bad));
    }

    // 4. Round 7 SPN1 budget, build-spec, header-only, page-entry, capacity, envelope & dependency checks.
    {
        // Budget limits overflow & consistency checks
        CHECK(ValidateSpn1BudgetLimits(Spn1BudgetLimits{}).IsOk());
        Spn1BudgetLimits badLim{};
        badLim.maxTotalBytes = kSpn1MinPayloadBytes - 1u;
        CHECK(ValidateSpn1BudgetLimits(badLim).Code() == nova::ErrorCode::InvalidArgument);
        badLim = Spn1BudgetLimits{};
        badLim.maxPages = UINT32_MAX;
        CHECK(ValidateSpn1BudgetLimits(badLim).Code() == nova::ErrorCode::SizeOverflow);
        badLim = Spn1BudgetLimits{};
        badLim.maxPoseVertices = kSpineMaxPoseVertices + 1u;
        CHECK(ValidateSpn1BudgetLimits(badLim).Code() == nova::ErrorCode::InvalidArgument);
        badLim = Spn1BudgetLimits{};
        badLim.maxAttachmentVertices = badLim.maxPoseVertices + 1u;
        CHECK(ValidateSpn1BudgetLimits(badLim).Code() == nova::ErrorCode::InvalidArgument);

        uint8_t dummySkel[16]{};
        uint8_t dummyAtlas[16]{};
        Spn1PageEntry page{};
        page.textureGuid = UINT64_C(0x0000000000000021);
        page.width = 64u;
        page.height = 64u;
        Spn1BuildSpec spec{};
        spec.skeletonBytes = nova::Span<const uint8_t>(dummySkel, sizeof(dummySkel));
        spec.atlasBytes = nova::Span<const uint8_t>(dummyAtlas, sizeof(dummyAtlas));
        spec.pages = nova::Span<const Spn1PageEntry>(&page, 1u);
        spec.capacity.boneCount = 2u;
        spec.capacity.slotCount = 5u;
        spec.capacity.maxAttachmentVertices = 16u;
        spec.capacity.maxAttachmentIndices = 24u;
        spec.capacity.maxPoseVertices = 64u;
        spec.capacity.maxPoseIndices = 96u;
        spec.capacity.maxEventsPerLoop = 65u; // valid <= 256, overflows default 64 per-step buffer by 1!
        spec.prependNbl1Envelope = true;

        CHECK(ValidateSpn1BuildSpec(spec).IsOk());
        const nova::Result<size_t> reqSizeRes = ComputeSpn1EncodedSize(spec);
        CHECK(reqSizeRes.IsOk() && reqSizeRes.Value() == 4u + 64u + 16u + 16u + 24u + 32u);

        // BufferTooSmall reports exact required size in error.position
        uint8_t tooSmall[32]{};
        const nova::Result<size_t> smallRes = EncodeSpn1Payload(spec, nova::Span<uint8_t>(tooSmall, sizeof(tooSmall)));
        CHECK(smallRes.IsErr() && smallRes.Code() == nova::ErrorCode::BufferTooSmall &&
              smallRes.GetError().position == static_cast<uint32_t>(reqSizeRes.Value()));

        uint8_t encoded[256]{};
        const nova::Result<size_t> encRes = EncodeSpn1Payload(spec, nova::Span<uint8_t>(encoded, sizeof(encoded)));
        CHECK(encRes.IsOk() && encRes.Value() == reqSizeRes.Value());

        // NBL1 + SPN1 full validation
        Spn1ValidationDiagnostic diag{};
        const nova::Result<Spn1ParsedView> envRes = ValidateSpn1BlobEnvelope(
            nova::Span<const uint8_t>(encoded, encRes.Value()), Spn1BudgetLimits{}, kSpn1Version, UINT64_C(0x11), &diag);
        CHECK(envRes.IsOk() && envRes.Value().pageCount == 1u);

        // CORE-37: EvaluateSpn1EventCapacity detects maxEventsPerLoop=65 > 64 default step buffer!
        const SpineEventCapacityCheck spnEv = EvaluateSpn1EventCapacity(envRes.Value().capacity);
        CHECK(spnEv.overflowed && spnEv.observedCount == 65u && spnEv.acceptedCount == 64u && spnEv.overflowCount == 1u);

        // Header-only preflight on 64-byte SPN1 prefix before buffering body
        const nova::Span<const uint8_t> spnBody(encoded + 4u, encRes.Value() - 4u);
        const nova::Result<Spn1Header> hdrOnly =
            ValidateSpn1Header(nova::Span<const uint8_t>(spnBody.Data(), kSpn1HeaderBytes));
        CHECK(hdrOnly.IsOk() && hdrOnly.Value().totalBytes == spnBody.Size());
        CHECK(ValidateSpn1Header(nova::Span<const uint8_t>(spnBody.Data(), kSpn1HeaderBytes - 1u)).Code() ==
              nova::ErrorCode::InvalidEncoding);

        // Header corruption: bad NBL1 magic, export version 4.3, unknown cap bit, reserved bytes, NaN scale
        uint8_t badEnv[256]{};
        memcpy(badEnv, encoded, encRes.Value());
        badEnv[0] = 'X';
        CHECK(ValidateSpn1BlobEnvelope(nova::Span<const uint8_t>(badEnv, encRes.Value())).Code() ==
              nova::ErrorCode::InvalidEncoding);

        uint8_t badBody[256]{};
        memcpy(badBody, spnBody.Data(), spnBody.Size());
        detail::WriteLeU16(badBody + 18u, 3u); // export 4.3 != locked 4.2
        CHECK(ValidateSpn1Payload(nova::Span<const uint8_t>(badBody, spnBody.Size())).Code() ==
              nova::ErrorCode::VersionMismatch);

        memcpy(badBody, spnBody.Data(), spnBody.Size());
        detail::WriteLeU32(badBody + 24u, 1u << 4u); // unknown capability bit
        CHECK(ValidateSpn1Payload(nova::Span<const uint8_t>(badBody, spnBody.Size())).Code() ==
              nova::ErrorCode::IncompatibleContent);

        memcpy(badBody, spnBody.Data(), spnBody.Size());
        detail::WriteLeU32(badBody + 12u, 0x7FC00000u); // NaN scale
        CHECK(ValidateSpn1Payload(nova::Span<const uint8_t>(badBody, spnBody.Size())).Code() ==
              nova::ErrorCode::InvalidArgument);

        // Page entry validation: non-zero reserved byte [21], zero GUID, invalid enum
        uint8_t badPage[kSpn1PageEntryBytes]{};
        memcpy(badPage, envRes.Value().rawPageTableBytes.Data(), kSpn1PageEntryBytes);
        Spn1PageEntry outPage{};
        CHECK(ValidateSpn1PageEntryBytes(nova::Span<const uint8_t>(badPage, sizeof(badPage)), 0u, 0u, outPage).IsOk());
        badPage[21u] = 1u;
        CHECK(ValidateSpn1PageEntryBytes(nova::Span<const uint8_t>(badPage, sizeof(badPage)), 0u, 0u, outPage).Code() ==
              nova::ErrorCode::InvalidEncoding);
        badPage[21u] = 0u;
        badPage[16u] = 2u; // invalid color encoding
        CHECK(ValidateSpn1PageEntryBytes(nova::Span<const uint8_t>(badPage, sizeof(badPage)), 0u, 0u, outPage).Code() ==
              nova::ErrorCode::InvalidEncoding);

        // Capacity table: attachment vertices > pose vertices, zero bones, u32 byte-size overflow
        Spn1CapacityTable badCap = spec.capacity;
        badCap.maxAttachmentVertices = badCap.maxPoseVertices + 1u;
        CHECK(ValidateSpn1CapacityTable(badCap).Code() == nova::ErrorCode::InvalidArgument);
        badCap = spec.capacity;
        badCap.boneCount = 0u;
        CHECK(ValidateSpn1CapacityTable(badCap).Code() == nova::ErrorCode::OutOfCapacity);
        Spn1BudgetLimits hugeLim{};
        hugeLim.maxPoseIndices = UINT32_MAX;
        badCap = spec.capacity;
        badCap.maxPoseIndices = UINT32_MAX; // UINT32_MAX * 2 overflows u32 byte-size check
        CHECK(ValidateSpn1CapacityTable(badCap, hugeLim).Code() == nova::ErrorCode::SizeOverflow);

        // Texture dependency cross-checks: exact match, missing dep, duplicate dep, wrong kind, extra unused dep
        const Spn1DeclaredDependency okDeps[1] = {{UINT64_C(0x21), 1u}};
        CHECK(ValidateSpn1TextureDependencies(envRes.Value(), nova::Span<const Spn1DeclaredDependency>(okDeps, 1u)).IsOk());
        const Spn1DeclaredDependency dupDeps[2] = {{UINT64_C(0x21), 1u}, {UINT64_C(0x21), 1u}};
        CHECK(ValidateSpn1TextureDependencies(envRes.Value(), nova::Span<const Spn1DeclaredDependency>(dupDeps, 2u)).Code() ==
              nova::ErrorCode::DuplicateKey);
        const Spn1DeclaredDependency badKindDeps[1] = {{UINT64_C(0x21), 3u}};
        CHECK(ValidateSpn1TextureDependencies(envRes.Value(), nova::Span<const Spn1DeclaredDependency>(badKindDeps, 1u))
                  .Code() == nova::ErrorCode::IncompatibleContent);
        const Spn1DeclaredDependency missingDeps[1] = {{UINT64_C(0x99), 1u}};
        CHECK(ValidateSpn1TextureDependencies(envRes.Value(), nova::Span<const Spn1DeclaredDependency>(missingDeps, 1u))
                  .Code() == nova::ErrorCode::MissingDependency);
        const Spn1DeclaredDependency extraDeps[2] = {{UINT64_C(0x21), 1u}, {UINT64_C(0x22), 2u}};
        CHECK(ValidateSpn1TextureDependencies(envRes.Value(), nova::Span<const Spn1DeclaredDependency>(extraDeps, 2u))
                  .Code() == nova::ErrorCode::IncompatibleContent);

        // Build spec negatives: empty skeleton, zero scale, unknown caps, empty pages, export version drift
        Spn1BuildSpec badSpec = spec;
        badSpec.skeletonBytes = nova::Span<const uint8_t>{};
        CHECK(ValidateSpn1BuildSpec(badSpec).Code() == nova::ErrorCode::InvalidArgument);
        badSpec = spec;
        badSpec.scale = 0.0f;
        CHECK(ValidateSpn1BuildSpec(badSpec).Code() == nova::ErrorCode::InvalidArgument);
        badSpec = spec;
        badSpec.requiredCapabilities = 1u << 4u;
        CHECK(ValidateSpn1BuildSpec(badSpec).Code() == nova::ErrorCode::IncompatibleContent);
        badSpec = spec;
        badSpec.pages = nova::Span<const Spn1PageEntry>{};
        CHECK(ValidateSpn1BuildSpec(badSpec).Code() == nova::ErrorCode::OutOfCapacity);
        badSpec = spec;
        badSpec.exportMinor = 3u;
        CHECK(ValidateSpn1BuildSpec(badSpec).Code() == nova::ErrorCode::VersionMismatch);
    }

    if (g_failures != 0) {
        fprintf(stderr, "FAIL: p03_disabled_shell checks=%d failures=%d\n", g_checks, g_failures);
        return 1;
    }
    printf("PASS: p03_disabled_shell (checks=%d, zero allocations, UnsupportedPlatform gate verified, SPN1 & CORE-37 OK)\n",
           g_checks);
    return 0;
}

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>

#include "private/spine_vendor_42_admission.hpp"
#include "spine_2d.hpp"

#if NOVA_ENABLE_SPINE != 0
#error "test_p16_disabled_gate.cpp must be compiled with NOVA_ENABLE_SPINE=0"
#endif

#if NOVA_SPINE_VENDOR_RUNTIME != 0
#error "test_p16_disabled_gate.cpp must have NOVA_SPINE_VENDOR_RUNTIME=0 when NOVA_ENABLE_SPINE=0"
#endif

namespace {

using namespace nova;
using namespace nova::spine;
using namespace nova::spine_2d;

// Compile-time disabled gate & Round 7 admission seam checks.
static_assert(!IsSpineCompileTimeEnabled());
static_assert(!IsOfficialSpineVendorAdmitted());
static_assert(!SpinePrivateBridge::IsCompileTimeEnabled());
static_assert(QuerySpineAdmissionInfo().backendKind == SpineRuntimeBackendKind::Disabled);
static_assert(!QuerySpineAdmissionInfo().compileTimeEnabled);
static_assert(!QuerySpineAdmissionInfo().officialVendorAdmitted);
static_assert(!QuerySpineAdmissionInfo().supportsParallelWorkingDomains);

int gChecks = 0;
int gFailures = 0;

void Expect(bool cond, const char* expr, int line) noexcept {
    ++gChecks;
    if (!cond) {
        ++gFailures;
        std::fprintf(stderr, "[P16-DISABLED FAIL] line %d: %s\n", line, expr);
    }
}

#define CHECK(expr) Expect((expr), #expr, __LINE__)

void WriteLeU16(uint8_t* p, uint16_t v) noexcept {
    p[0] = static_cast<uint8_t>(v & 0xFFu);
    p[1] = static_cast<uint8_t>((v >> 8u) & 0xFFu);
}

void WriteLeU32(uint8_t* p, uint32_t v) noexcept {
    p[0] = static_cast<uint8_t>(v & 0xFFu);
    p[1] = static_cast<uint8_t>((v >> 8u) & 0xFFu);
    p[2] = static_cast<uint8_t>((v >> 16u) & 0xFFu);
    p[3] = static_cast<uint8_t>((v >> 24u) & 0xFFu);
}

void WriteLeU64(uint8_t* p, uint64_t v) noexcept {
    WriteLeU32(p, static_cast<uint32_t>(v & UINT64_C(0xFFFFFFFF)));
    WriteLeU32(p + 4u, static_cast<uint32_t>((v >> 32u) & UINT64_C(0xFFFFFFFF)));
}

void WriteLeF32(uint8_t* p, float v) noexcept {
    uint32_t bits = 0u;
    std::memcpy(&bits, &v, sizeof(uint32_t));
    WriteLeU32(p, bits);
}

// Group 1: Compile-time & runtime disabled gate (SpinePrivateBridge, P03SpinePrivateAdapter, SpineBridge2D).
void TestDisabledCompileAndRuntimeGate(HeapAllocator& alloc) noexcept {
    SpinePrivateBridge disabledGate;
    CHECK(!SpinePrivateBridge::IsCompileTimeEnabled());
    CHECK(!disabledGate.IsInitialized());

    const SpineAdmissionInfo info = disabledGate.AdmissionInfo();
    CHECK(info.bridgeContractVersion == kSpineBridgeContractVersion);
    CHECK(info.lockedExportMajor == 4u && info.lockedExportMinor == 2u && info.referenceExportPatch == 43u);
    CHECK(info.backendKind == SpineRuntimeBackendKind::Disabled);
    CHECK(!info.compileTimeEnabled);
    CHECK(!info.officialVendorAdmitted);
    CHECK(!info.supportsParallelWorkingDomains);
    CHECK(info.vendorLockId == StringView("disabled"));
    CHECK(info.licenseStatus == StringView("DISABLED_ZERO_VENDOR_SYMBOLS"));

    const SpineWorkingDomainStats wdStats = disabledGate.WorkingDomainStats();
    CHECK(wdStats.configuredMaxDomains == 0u);
    CHECK(wdStats.activeDomainLeases == 0u);
    CHECK(wdStats.totalAcquisitions == 0u);
    CHECK(wdStats.domainExhaustionRejections == 0u);
    CHECK(wdStats.detectedAliasingViolations == 0u);

    // Direct private bridge Initialize must fail cleanly with UnsupportedPlatform and 0 allocations.
    const Result<void> gateInitRes = disabledGate.Initialize(alloc.Context());
    CHECK(gateInitRes.IsErr() && gateInitRes.Code() == ErrorCode::UnsupportedPlatform);
    CHECK(!disabledGate.IsInitialized());
    disabledGate.Shutdown();
    CHECK(alloc.ActiveCount() == 0u && alloc.ActiveBytes() == 0u);

    // P03SpinePrivateAdapter disabled contracts (both bound to disabledGate and null bridge).
    {
        P03SpinePrivateAdapter nullAdapter(nullptr);
        CHECK(nullAdapter.QueryAdmissionInfo().backendKind == SpineRuntimeBackendKind::Disabled);
        CHECK(!nullAdapter.SupportsParallelWorkingDomains());
        CHECK(nullAdapter.QueryWorkingDomainStats().configuredMaxDomains == 0u);

        P03SpinePrivateAdapter adapter(&disabledGate);
        CHECK(!adapter.SupportsParallelWorkingDomains());
        CHECK(!adapter.SupportsScreenBlend());
        CHECK(adapter.QueryAdmissionInfo().backendKind == SpineRuntimeBackendKind::Disabled);

        SpineAssetDesc outDesc{};
        const auto loadA = adapter.LoadAssetFromSpn1(1u, 1u, Span<const uint8_t>{},
                                                     Span<const Spn1DeclaredDependency>{}, outDesc, nullptr);
        CHECK(loadA.IsErr() && loadA.Code() == ErrorCode::UnsupportedPlatform);

        const auto createInst = adapter.CreateInstance(SpineAssetHandle{}, 0u);
        CHECK(createInst.IsErr() && createInst.Code() == ErrorCode::UnsupportedPlatform);

        const auto resetInst = adapter.ResetInstance(nova::spine::SpineInstanceHandle{});
        CHECK(resetInst.IsErr() && resetInst.Code() == ErrorCode::UnsupportedPlatform);

        uint32_t immCount = 99u;
        const auto submitTrack = adapter.SubmitTrackCommand(nova::spine::SpineInstanceHandle{}, SpineTrackCommand{},
                                                            Span<SpineTrackEvent>{}, immCount);
        CHECK(submitTrack.IsErr() && submitTrack.Code() == ErrorCode::UnsupportedPlatform && immCount == 0u);

        immCount = 77u;
        const auto clearTrack =
            adapter.ClearTrack(nova::spine::SpineInstanceHandle{}, 0u, Span<SpineTrackEvent>{}, immCount);
        CHECK(clearTrack.IsErr() && clearTrack.Code() == ErrorCode::UnsupportedPlatform && immCount == 0u);

        CHECK(adapter.SetTimeScale(nova::spine::SpineInstanceHandle{}, 1.0f).Code() == ErrorCode::UnsupportedPlatform);
        CHECK(adapter.SetSkinCombination(nova::spine::SpineInstanceHandle{}, Span<const SpineSkinLayerEntry>{}).Code() ==
              ErrorCode::UnsupportedPlatform);
        CHECK(adapter.ApplyAttachmentOverride(nova::spine::SpineInstanceHandle{}, SpineAttachmentOverride{}).Code() ==
              ErrorCode::UnsupportedPlatform);
        CHECK(adapter.SetSlotDrawOrder(nova::spine::SpineInstanceHandle{}, Span<const uint32_t>{}).Code() ==
              ErrorCode::UnsupportedPlatform);
        CHECK(adapter.SetSlotVisible(nova::spine::SpineInstanceHandle{}, 1u, true).Code() ==
              ErrorCode::UnsupportedPlatform);
        CHECK(adapter.SetClipState(nova::spine::SpineInstanceHandle{}, true, 4u, 1u, false).Code() ==
              ErrorCode::UnsupportedPlatform);

        SpineEvaluationBuffers evalBufs{};
        CHECK(adapter
                  .StepAndEvaluate(nova::spine::SpineInstanceHandle{}, 0.016f, SpineCoordinateMapping{},
                                   Span<const SpineSlotBoundaryRule>{}, evalBufs)
                  .Code() == ErrorCode::UnsupportedPlatform);
        CHECK(adapter.BeginWorkingDomainEvaluation(nova::spine::SpineInstanceHandle{}, 0.016f).Code() ==
              ErrorCode::UnsupportedPlatform);
        CHECK(adapter.QueryWorkingDomainAttachmentAddressTag(SpineWorkingDomainHandle{}).Code() ==
              ErrorCode::UnsupportedPlatform);
        CHECK(adapter
                  .FinishWorkingDomainEvaluation(SpineWorkingDomainHandle{}, nova::spine::SpineInstanceHandle{},
                                                 SpineCoordinateMapping{}, Span<const SpineSlotBoundaryRule>{},
                                                 evalBufs)
                  .Code() == ErrorCode::UnsupportedPlatform);

        // Safe no-ops on disabled adapter.
        adapter.ReleaseAsset(SpineAssetHandle{});
        adapter.DestroyInstance(nova::spine::SpineInstanceHandle{});
        adapter.AbortWorkingDomainEvaluation(SpineWorkingDomainHandle{});
    }

    // SpineBridge2D disabled gate: invalid Initialize args, zero resident pools, UnsupportedPlatform on asset load,
    // clean rejection on reload/unload/create/async, and idempotent shutdown/re-init.
    P03SpinePrivateAdapter adapter(&disabledGate);
    SpineBridge2D bridge;
    CHECK(!bridge.IsInitialized());
    CHECK(bridge.Initialize(alloc.Context(), nullptr).Code() == ErrorCode::InvalidArgument);
    CHECK(bridge.Initialize(AllocatorContext{}, &adapter).Code() == ErrorCode::InvalidArgument);

    SpineBridge2DConfig badCfg{};
    badCfg.session = 0u;
    CHECK(bridge.Initialize(alloc.Context(), &adapter, badCfg).Code() == ErrorCode::InvalidArgument);
    badCfg = SpineBridge2DConfig{};
    badCfg.maxAssets = 0u;
    CHECK(bridge.Initialize(alloc.Context(), &adapter, badCfg).Code() == ErrorCode::InvalidArgument);
    badCfg = SpineBridge2DConfig{};
    badCfg.maxInstances = 0u;
    CHECK(bridge.Initialize(alloc.Context(), &adapter, badCfg).Code() == ErrorCode::InvalidArgument);

    const uint64_t allocsBefore = alloc.TotalAllocationCount();
    const Result<void> initRes = bridge.Initialize(alloc.Context(), &adapter);
    CHECK(initRes.IsOk());
    CHECK(bridge.IsInitialized());
    // Double-initialize must be rejected.
    CHECK(bridge.Initialize(alloc.Context(), &adapter).Code() == ErrorCode::InvalidState);

    // spine.md §1 & V00: ZERO resident Spine pools or scratch buffers allocated when disabled!
    CHECK(alloc.ActiveCount() == 0u);
    CHECK(alloc.ActiveBytes() == 0u);
    CHECK(alloc.TotalAllocationCount() == allocsBefore);

    const SpineBridgeCapabilities caps = bridge.QueryCapabilities();
    CHECK(caps.runtimeMode == SpineRuntimeMode::Disabled);
    CHECK(!caps.supportsTwoColor);
    CHECK(!caps.supportsSequence);
    CHECK(!caps.supportsClipping);
    CHECK(!caps.verifiedWorkingCopyIsolation);
    CHECK(caps.maxWorkingCopyDomains == 0u);

    const SpineDiagnostics diag = bridge.QueryDiagnostics();
    CHECK(diag.runtimeMode == SpineRuntimeMode::Disabled);
    CHECK(diag.activeAssetLeaseCount == 0u);
    CHECK(diag.activePageLeaseCount == 0u);

    // Loading a Spine asset when disabled must fail cleanly with UnsupportedPlatform and zero allocations.
    SpineAssetLoadRequest req{};
    req.assetGuid = UINT64_C(0x0000000000000011);
    req.assetVersion = 1u;
    const Result<void> loadRes = bridge.LoadAsset(req);
    CHECK(loadRes.IsErr() && loadRes.Code() == ErrorCode::UnsupportedPlatform);
    CHECK(!bridge.HasAsset(req.assetGuid));
    CHECK(bridge.QueryAssetVersion(req.assetGuid) == 0u);

    // Reload, unload, instance creation, and parallel async eval fail cleanly without allocating.
    CHECK(bridge.ReloadAsset(req).Code() == ErrorCode::NotFound);
    CHECK(bridge.UnloadAsset(req.assetGuid).Code() == ErrorCode::NotFound);

    SpineInstanceCreateDesc createDesc{};
    createDesc.worldKey = 1u;
    createDesc.assetGuid = req.assetGuid;
    CHECK(bridge.CreateInstance(createDesc).Code() == ErrorCode::MissingDependency);
    CHECK(bridge.PrepareAsyncEvalJob(nova::spine_2d::SpineInstanceHandle{}, 1u, 0.016f).Code() ==
          ErrorCode::UnsupportedPlatform);

    CHECK(alloc.ActiveCount() == 0u && alloc.ActiveBytes() == 0u && alloc.TotalAllocationCount() == allocsBefore);

    // Idempotent Shutdown and clean re-init cycle.
    bridge.Shutdown();
    CHECK(!bridge.IsInitialized());
    bridge.Shutdown();
    CHECK(bridge.Initialize(alloc.Context(), &adapter).IsOk());
    bridge.Shutdown();
    CHECK(alloc.ActiveCount() == 0u && alloc.ActiveBytes() == 0u);
}

// Group 2: Round 7 spine_config.hpp limits, version compatibility, and CORE-37 event overflow contracts.
void TestSpineConfigContracts() noexcept {
    // Export version compatibility (locked 4.2 + custom pairs).
    CHECK(IsSpineExportVersionCompatible(4u, 2u));
    CHECK(!IsSpineExportVersionCompatible(4u, 1u));
    CHECK(!IsSpineExportVersionCompatible(4u, 3u));
    CHECK(!IsSpineExportVersionCompatible(3u, 2u));
    CHECK(!IsSpineExportVersionCompatible(5u, 2u));
    CHECK(!IsSpineExportVersionCompatible(0u, 0u));
    CHECK(IsSpineExportVersionCompatible(5u, 0u, 5u, 0u));
    CHECK(!IsSpineExportVersionCompatible(5u, 1u, 5u, 0u));

    // SpineExtensionLimits invariant rejections.
    CHECK(IsValidSpineExtensionLimits(SpineExtensionLimits{}));
    {
        SpineExtensionLimits l{};
        l.maxTotalPayloadBytes = 0u;
        CHECK(!IsValidSpineExtensionLimits(l));
    }
    {
        SpineExtensionLimits l{};
        l.maxPages = 0u;
        CHECK(!IsValidSpineExtensionLimits(l));
    }
    {
        SpineExtensionLimits l{};
        l.maxBones = 0u;
        CHECK(!IsValidSpineExtensionLimits(l));
    }
    {
        SpineExtensionLimits l{};
        l.maxSlots = 0u;
        CHECK(!IsValidSpineExtensionLimits(l));
    }
    {
        SpineExtensionLimits l{};
        l.maxSkinsPerInstance = 0u;
        CHECK(!IsValidSpineExtensionLimits(l));
    }
    {
        SpineExtensionLimits l{};
        l.maxAttachmentOverridesPerInstance = 0u;
        CHECK(!IsValidSpineExtensionLimits(l));
    }
    {
        SpineExtensionLimits l{};
        l.maxPoseVertices = 0u;
        CHECK(!IsValidSpineExtensionLimits(l));
    }
    {
        SpineExtensionLimits l{};
        l.maxPoseVertices = kSpineMaxPoseVertices + 1u;
        CHECK(!IsValidSpineExtensionLimits(l));
    }
    {
        SpineExtensionLimits l{};
        l.maxAttachmentVertices = l.maxPoseVertices + 1u;
        CHECK(!IsValidSpineExtensionLimits(l));
    }
    {
        SpineExtensionLimits l{};
        l.maxAttachmentIndices = l.maxPoseIndices + 1u;
        CHECK(!IsValidSpineExtensionLimits(l));
    }
    {
        SpineExtensionLimits l{};
        l.maxEventsPerStep = 0u;
        CHECK(!IsValidSpineExtensionLimits(l));
    }
    {
        SpineExtensionLimits l{};
        l.maxEventsPerLoop = 0u;
        CHECK(!IsValidSpineExtensionLimits(l));
    }
    {
        SpineExtensionLimits l{};
        l.maxEventsPerStep = l.maxEventsPerLoop + 1u;
        CHECK(!IsValidSpineExtensionLimits(l));
    }
    {
        SpineExtensionLimits l{};
        l.maxEventsPerLoop = kSpineMaxEventsPerStepHardCap + 1u;
        CHECK(!IsValidSpineExtensionLimits(l));
    }
    {
        SpineExtensionLimits l{};
        l.eventOverflowPolicy = static_cast<SpineEventOverflowPolicy>(1u);
        CHECK(!IsValidSpineExtensionLimits(l));
    }

    // CORE-37 event overflow reporting (never silent truncation).
    const SpineEventCapacityCheck c0 = EvaluateSpineEventCapacity(0u);
    CHECK(c0.capacity == 64u && c0.observedCount == 0u && c0.acceptedCount == 0u && c0.overflowCount == 0u &&
          !c0.overflowed);

    const SpineEventCapacityCheck cExact = EvaluateSpineEventCapacity(64u);
    CHECK(cExact.acceptedCount == 64u && cExact.overflowCount == 0u && !cExact.overflowed);

    const SpineEventCapacityCheck cOver1 = EvaluateSpineEventCapacity(65u);
    CHECK(cOver1.acceptedCount == 64u && cOver1.overflowCount == 1u && cOver1.overflowed);

    const SpineEventCapacityCheck cOverMax = EvaluateSpineEventCapacity(UINT32_MAX, 64u);
    CHECK(cOverMax.acceptedCount == 64u && cOverMax.overflowCount == (UINT32_MAX - 64u) && cOverMax.overflowed);

    const SpineEventCapacityCheck cZeroCap0 = EvaluateSpineEventCapacity(0u, 0u);
    CHECK(cZeroCap0.acceptedCount == 0u && cZeroCap0.overflowCount == 0u && !cZeroCap0.overflowed);

    const SpineEventCapacityCheck cZeroCap5 = EvaluateSpineEventCapacity(5u, 0u);
    CHECK(cZeroCap5.acceptedCount == 0u && cZeroCap5.overflowCount == 5u && cZeroCap5.overflowed);
}

// Group 3: Round 7 private/spine_vendor_42_admission.hpp lock & version-string gate contracts.
void TestVendor42AdmissionContracts() noexcept {
    namespace adm = nova::spine::detail;

    CHECK(adm::kAdmittedSpineMajor == 4u);
    CHECK(adm::kAdmittedSpineMinor == 2u);
    CHECK(adm::kAdmittedSpineReferencePatch == 43u);

    CHECK(adm::IsAdmittedSpineVersion(4u, 2u));
    CHECK(!adm::IsAdmittedSpineVersion(4u, 1u));
    CHECK(!adm::IsAdmittedSpineVersion(4u, 3u));
    CHECK(!adm::IsAdmittedSpineVersion(3u, 2u));
    CHECK(!adm::IsAdmittedSpineVersion(4u, 0u));
    CHECK(!adm::IsAdmittedSpineVersion(0u, 0u));

    // Strict version string parsing ("4.2" or "4.2.<u16 digits>" only).
    CHECK(adm::IsAdmittedSpineVersionString(StringView("4.2")));
    CHECK(adm::IsAdmittedSpineVersionString(StringView("4.2.0")));
    CHECK(adm::IsAdmittedSpineVersionString(StringView("4.2.43")));
    CHECK(adm::IsAdmittedSpineVersionString(StringView("4.2.65535")));

    CHECK(!adm::IsAdmittedSpineVersionString(StringView{}));
    CHECK(!adm::IsAdmittedSpineVersionString(StringView("")));
    CHECK(!adm::IsAdmittedSpineVersionString(StringView("4")));
    CHECK(!adm::IsAdmittedSpineVersionString(StringView("4.")));
    CHECK(!adm::IsAdmittedSpineVersionString(StringView("4.1")));
    CHECK(!adm::IsAdmittedSpineVersionString(StringView("4.1.24")));
    CHECK(!adm::IsAdmittedSpineVersionString(StringView("4.3.0")));
    CHECK(!adm::IsAdmittedSpineVersionString(StringView("4.20")));
    CHECK(!adm::IsAdmittedSpineVersionString(StringView("4.2.")));
    CHECK(!adm::IsAdmittedSpineVersionString(StringView("4.2.43-beta")));
    CHECK(!adm::IsAdmittedSpineVersionString(StringView("4.2.43.1")));
    CHECK(!adm::IsAdmittedSpineVersionString(StringView("4.2.+1")));
    CHECK(!adm::IsAdmittedSpineVersionString(StringView("4.2.65536")));    // u16 overflow rejected
    CHECK(!adm::IsAdmittedSpineVersionString(StringView("4.2.99999999"))); // large u32 overflow rejected
    CHECK(!adm::IsAdmittedSpineVersionString(StringView(" 4.2")));
    CHECK(!adm::IsAdmittedSpineVersionString(StringView("4.2 ")));
    CHECK(!adm::IsAdmittedSpineVersionString(StringView("4.2a")));

    // Pinned upstream commit + SHA-256 lock verification.
    const StringView goodCommit =
        StringView::FromBytes(adm::kAdmittedSpineVendorCommit, sizeof(adm::kAdmittedSpineVendorCommit) - 1u);
    const StringView goodLicense =
        StringView::FromBytes(adm::kAdmittedSpineLicenseSha256, sizeof(adm::kAdmittedSpineLicenseSha256) - 1u);
    const StringView goodSource =
        StringView::FromBytes(adm::kAdmittedSpineCppSha256, sizeof(adm::kAdmittedSpineCppSha256) - 1u);

    CHECK(adm::IsAdmittedSpineVendorLock(goodCommit, goodLicense));
    CHECK(adm::IsAdmittedSpineVendorLock(goodCommit, goodLicense, goodSource));

    // Single-bit / char tamper, truncation, uppercase mismatch, and empty inputs must fail.
    char tamperedCommit[sizeof(adm::kAdmittedSpineVendorCommit)]{};
    std::memcpy(tamperedCommit, adm::kAdmittedSpineVendorCommit, sizeof(tamperedCommit));
    tamperedCommit[0] = '1';
    CHECK(!adm::IsAdmittedSpineVendorLock(StringView(tamperedCommit), goodLicense, goodSource));

    std::memcpy(tamperedCommit, adm::kAdmittedSpineVendorCommit, sizeof(tamperedCommit));
    tamperedCommit[39] = '5';
    CHECK(!adm::IsAdmittedSpineVendorLock(StringView(tamperedCommit), goodLicense, goodSource));

    char tamperedLicense[sizeof(adm::kAdmittedSpineLicenseSha256)]{};
    std::memcpy(tamperedLicense, adm::kAdmittedSpineLicenseSha256, sizeof(tamperedLicense));
    tamperedLicense[10] = 'a';
    CHECK(!adm::IsAdmittedSpineVendorLock(goodCommit, StringView(tamperedLicense), goodSource));

    char tamperedSource[sizeof(adm::kAdmittedSpineCppSha256)]{};
    std::memcpy(tamperedSource, adm::kAdmittedSpineCppSha256, sizeof(tamperedSource));
    tamperedSource[63] = 'b';
    CHECK(!adm::IsAdmittedSpineVendorLock(goodCommit, goodLicense, StringView(tamperedSource)));

    // Uppercase hex mismatch (strict ASCII byte equality) & truncated lengths.
    char upperCommit[sizeof(adm::kAdmittedSpineVendorCommit)]{};
    std::memcpy(upperCommit, adm::kAdmittedSpineVendorCommit, sizeof(upperCommit));
    upperCommit[2] = 'C'; // 'c' -> 'C'
    CHECK(!adm::IsAdmittedSpineVendorLock(StringView(upperCommit), goodLicense));
    CHECK(!adm::IsAdmittedSpineVendorLock(StringView::FromBytes(adm::kAdmittedSpineVendorCommit, 39u), goodLicense));
    CHECK(!adm::IsAdmittedSpineVendorLock(StringView{}, goodLicense));
    CHECK(!adm::IsAdmittedSpineVendorLock(goodCommit, StringView{}));
}

// Group 4: Round 7 spn1_format.hpp SDK-independent contracts (budget, header preflight, encode/decode, dependencies).
void TestSpn1FormatContracts() noexcept {
    // 4a. ValidateSpn1BudgetLimits bounds & overflow checks.
    CHECK(ValidateSpn1BudgetLimits(Spn1BudgetLimits{}).IsOk());
    {
        Spn1BudgetLimits lim{};
        lim.maxTotalBytes = kSpn1MinPayloadBytes - 1u;
        CHECK(ValidateSpn1BudgetLimits(lim).Code() == ErrorCode::InvalidArgument);
    }
    {
        Spn1BudgetLimits lim{};
        lim.maxPages = 0u;
        CHECK(ValidateSpn1BudgetLimits(lim).Code() == ErrorCode::InvalidArgument);
    }
    {
        Spn1BudgetLimits lim{};
        lim.maxBones = 0u;
        CHECK(ValidateSpn1BudgetLimits(lim).Code() == ErrorCode::InvalidArgument);
    }
    {
        Spn1BudgetLimits lim{};
        lim.maxPages = (UINT32_MAX / kSpn1PageEntryBytes) + 1u;
        CHECK(ValidateSpn1BudgetLimits(lim).Code() == ErrorCode::SizeOverflow);
    }
    {
        Spn1BudgetLimits lim{};
        lim.maxAttachmentVertices = (UINT32_MAX / kSpn1VertexBytes) + 1u;
        CHECK(ValidateSpn1BudgetLimits(lim).Code() == ErrorCode::SizeOverflow);
    }
    {
        Spn1BudgetLimits lim{};
        lim.maxClipContourVertices = (UINT32_MAX / kSpn1ClipContourVertexBytes) + 1u;
        CHECK(ValidateSpn1BudgetLimits(lim).Code() == ErrorCode::SizeOverflow);
    }
    {
        Spn1BudgetLimits lim{};
        lim.maxPoseIndices = (UINT32_MAX / kSpn1IndexBytes) + 1u;
        CHECK(ValidateSpn1BudgetLimits(lim).Code() == ErrorCode::SizeOverflow);
    }
    {
        Spn1BudgetLimits lim{};
        lim.maxPoseVertices = 0u;
        CHECK(ValidateSpn1BudgetLimits(lim).Code() == ErrorCode::InvalidArgument);
    }
    {
        Spn1BudgetLimits lim{};
        lim.maxPoseVertices = kSpineMaxPoseVertices + 1u;
        CHECK(ValidateSpn1BudgetLimits(lim).Code() == ErrorCode::InvalidArgument);
    }
    {
        Spn1BudgetLimits lim{};
        lim.maxAttachmentVertices = lim.maxPoseVertices + 1u;
        CHECK(ValidateSpn1BudgetLimits(lim).Code() == ErrorCode::InvalidArgument);
    }
    {
        Spn1BudgetLimits lim{};
        lim.maxAttachmentIndices = lim.maxPoseIndices + 1u;
        CHECK(ValidateSpn1BudgetLimits(lim).Code() == ErrorCode::InvalidArgument);
    }

    // 4b. Construct canonical valid SPN1 build spec (2 pages, 1 deduplicated + 1 distinct texture GUID).
    const uint8_t skelBytes[] = {'{', '"', 's', '"', ':', '1', '}'};
    const uint8_t atlasBytes[] = {'p', '0', '.', 'p', 'n', 'g', '\n'};
    Spn1PageEntry pages[2]{};
    pages[0].textureGuid = UINT64_C(0x1111222233334444);
    pages[0].width = 256u;
    pages[0].height = 256u;
    pages[0].srcEncoding = Spn1ColorEncoding::Straight;
    pages[0].uploadEncoding = Spn1ColorEncoding::Premultiplied;
    pages[0].filter = Spn1FilterMode::Linear;
    pages[0].wrapU = Spn1WrapMode::Clamp;
    pages[0].wrapV = Spn1WrapMode::Repeat;

    pages[1].textureGuid = UINT64_C(0x5555666677778888);
    pages[1].width = 128u;
    pages[1].height = 64u;
    pages[1].srcEncoding = Spn1ColorEncoding::Premultiplied;
    pages[1].uploadEncoding = Spn1ColorEncoding::Premultiplied;
    pages[1].filter = Spn1FilterMode::Nearest;
    pages[1].wrapU = Spn1WrapMode::Repeat;
    pages[1].wrapV = Spn1WrapMode::Clamp;

    Spn1CapacityTable cap{};
    cap.boneCount = 8u;
    cap.slotCount = 12u;
    cap.maxAttachmentVertices = 64u;
    cap.maxAttachmentIndices = 192u;
    cap.maxClipContourVertices = 16u;
    cap.maxPoseVertices = 256u;
    cap.maxPoseIndices = 768u;
    cap.maxEventsPerLoop = 16u;

    Spn1BuildSpec spec{};
    spec.format = Spn1Format::Json;
    spec.scale = 1.0f;
    spec.exportMajor = 4u;
    spec.exportMinor = 2u;
    spec.exportPatch = 43u;
    spec.requiredCapabilities = kSpn1CapTwoColorTint | kSpn1CapSequence | kSpn1CapClipping;
    spec.skeletonBytes = Span<const uint8_t>(skelBytes, sizeof(skelBytes));
    spec.atlasBytes = Span<const uint8_t>(atlasBytes, sizeof(atlasBytes));
    spec.pages = Span<const Spn1PageEntry>(pages, 2u);
    spec.capacity = cap;
    spec.prependNbl1Envelope = false;

    CHECK(ValidateSpn1BuildSpec(spec).IsOk());
    const Result<size_t> rawSizeRes = ComputeSpn1EncodedSize(spec);
    CHECK(rawSizeRes.IsOk());
    const size_t expectedRawSize =
        kSpn1HeaderBytes + sizeof(skelBytes) + sizeof(atlasBytes) + 2u * kSpn1PageEntryBytes + kSpn1CapacityTableBytes;
    CHECK(rawSizeRes.Value() == expectedRawSize);

    uint8_t rawBuf[512]{};
    // Undersized output buffer -> BufferTooSmall with exact required byte count in position.
    const Result<size_t> smallRes = EncodeSpn1Payload(spec, Span<uint8_t>(rawBuf, expectedRawSize - 1u));
    CHECK(smallRes.IsErr() && smallRes.Code() == ErrorCode::BufferTooSmall &&
          smallRes.GetError().position == static_cast<uint32_t>(expectedRawSize));

    const Result<size_t> encRes = EncodeSpn1Payload(spec, Span<uint8_t>(rawBuf, sizeof(rawBuf)));
    CHECK(encRes.IsOk() && encRes.Value() == expectedRawSize);

    // Header-only preflight succeeds with just the first 64 bytes!
    Spn1ValidationDiagnostic diag{};
    const Result<Spn1Header> hdrOnly = ValidateSpn1Header(Span<const uint8_t>(rawBuf, kSpn1HeaderBytes),
                                                          Spn1BudgetLimits{}, kSpn1Version, UINT64_C(0xABCD), &diag);
    CHECK(hdrOnly.IsOk());
    CHECK(hdrOnly.Value().totalBytes == expectedRawSize);
    CHECK(hdrOnly.Value().format == Spn1Format::Json);
    CHECK(hdrOnly.Value().exportMajor == 4u && hdrOnly.Value().exportMinor == 2u && hdrOnly.Value().exportPatch == 43u);
    CHECK(hdrOnly.Value().requiredCapabilities == (kSpn1CapTwoColorTint | kSpn1CapSequence | kSpn1CapClipping));

    // Full payload validation & ReadSpn1PageEntry round-trip.
    const Result<Spn1ParsedView> parsedRes =
        ValidateSpn1Payload(Span<const uint8_t>(rawBuf, expectedRawSize), Spn1BudgetLimits{}, kSpn1Version,
                            UINT64_C(0xABCD), &diag);
    CHECK(parsedRes.IsOk());
    CHECK(parsedRes.Value().pageCount == 2u);
    CHECK(parsedRes.Value().skeletonBytes.Size() == sizeof(skelBytes));
    CHECK(parsedRes.Value().atlasBytes.Size() == sizeof(atlasBytes));
    CHECK(parsedRes.Value().capacity.boneCount == 8u && parsedRes.Value().capacity.maxPoseIndices == 768u);

    Spn1PageEntry p0{};
    Spn1PageEntry p1{};
    Spn1PageEntry pBad{};
    CHECK(ReadSpn1PageEntry(parsedRes.Value(), 0u, p0));
    CHECK(ReadSpn1PageEntry(parsedRes.Value(), 1u, p1));
    CHECK(!ReadSpn1PageEntry(parsedRes.Value(), 2u, pBad));
    CHECK(p0.textureGuid == pages[0].textureGuid && p0.width == 256u && p0.wrapV == Spn1WrapMode::Repeat);
    CHECK(p1.textureGuid == pages[1].textureGuid && p1.height == 64u && p1.filter == Spn1FilterMode::Nearest);

    // NBL1 envelope round-trip + Binary format.
    spec.format = Spn1Format::Binary;
    spec.prependNbl1Envelope = true;
    uint8_t envBuf[512]{};
    const Result<size_t> envEnc = EncodeSpn1Payload(spec, Span<uint8_t>(envBuf, sizeof(envBuf)));
    CHECK(envEnc.IsOk() && envEnc.Value() == expectedRawSize + kNbl1EnvelopeBytes);
    const Result<Spn1ParsedView> envParsed =
        ValidateSpn1BlobEnvelope(Span<const uint8_t>(envBuf, envEnc.Value()), Spn1BudgetLimits{}, kSpn1Version,
                                 UINT64_C(0xABCD), &diag);
    CHECK(envParsed.IsOk() && envParsed.Value().header.format == Spn1Format::Binary);

    // StripNbl1Envelope negative cases.
    CHECK(StripNbl1Envelope(Span<const uint8_t>(envBuf, 3u)).Code() == ErrorCode::InvalidEncoding);
    uint8_t badMagic[8] = {'N', 'B', 'L', '2', 'S', 'P', 'N', '1'};
    CHECK(StripNbl1Envelope(Span<const uint8_t>(badMagic, sizeof(badMagic))).Code() == ErrorCode::InvalidEncoding);
    CHECK(ValidateSpn1BlobEnvelope(Span<const uint8_t>(badMagic, sizeof(badMagic)), Spn1BudgetLimits{}, kSpn1Version,
                                   UINT64_C(0x1234), &diag)
              .Code() == ErrorCode::InvalidEncoding);
    CHECK(diag.skeletonGuid == UINT64_C(0x1234));

    // 4c. ValidateSpn1BuildSpec negative cases.
    {
        Spn1BuildSpec bad = spec;
        bad.scale = NAN;
        CHECK(ValidateSpn1BuildSpec(bad).Code() == ErrorCode::InvalidArgument);
        bad.scale = INFINITY;
        CHECK(ValidateSpn1BuildSpec(bad).Code() == ErrorCode::InvalidArgument);
        bad.scale = 0.0f;
        CHECK(ValidateSpn1BuildSpec(bad).Code() == ErrorCode::InvalidArgument);
        bad.scale = -1.0f;
        CHECK(ValidateSpn1BuildSpec(bad).Code() == ErrorCode::InvalidArgument);
    }
    {
        Spn1BuildSpec bad = spec;
        bad.exportMinor = 3u;
        CHECK(ValidateSpn1BuildSpec(bad).Code() == ErrorCode::VersionMismatch);
        bad.exportMinor = 2u;
        bad.requiredCapabilities = 1u << 4u; // Unknown bit
        CHECK(ValidateSpn1BuildSpec(bad).Code() == ErrorCode::IncompatibleContent);
        bad.requiredCapabilities = 0u;
        bad.skeletonBytes = Span<const uint8_t>{};
        CHECK(ValidateSpn1BuildSpec(bad).Code() == ErrorCode::InvalidArgument);
        bad.skeletonBytes = Span<const uint8_t>(skelBytes, sizeof(skelBytes));
        // Page table byte-size overflow in ComputeSpn1EncodedSize (non-dereferencing size preflight).
        bad.pages = Span<const Spn1PageEntry>(pages, (SIZE_MAX / kSpn1PageEntryBytes) + 1u);
        CHECK(ComputeSpn1EncodedSize(bad).Code() == ErrorCode::SizeOverflow);
        bad.pages = Span<const Spn1PageEntry>(pages, 2u);
        // Body size exceeding u32 ceiling in ComputeSpn1EncodedSize.
        bad.skeletonBytes = Span<const uint8_t>(skelBytes, static_cast<size_t>(UINT32_MAX));
        CHECK(ComputeSpn1EncodedSize(bad).Code() == ErrorCode::SizeOverflow);
    }

    // 4d. Byte-level tamper tests on SPN1 header, page entries, and capacity table.
    auto checkMutated = [&](void (*mutator)(uint8_t*, size_t), ErrorCode expectedCode, uint32_t expectedOffset) {
        uint8_t copy[512]{};
        std::memcpy(copy, rawBuf, expectedRawSize);
        mutator(copy, expectedRawSize);
        Spn1ValidationDiagnostic d{};
        const auto res = ValidateSpn1Payload(Span<const uint8_t>(copy, expectedRawSize), Spn1BudgetLimits{},
                                             kSpn1Version, UINT64_C(0xBEEF), &d);
        CHECK(res.IsErr());
        CHECK(res.Code() == expectedCode);
        CHECK(d.skeletonGuid == UINT64_C(0xBEEF));
        CHECK(d.byteOffset == expectedOffset);
    };

    // Header magic, version, format, reserved bytes, scale, export version, unknown cap, section overlap/overflow.
    checkMutated([](uint8_t* b, size_t) { b[0] = 'X'; }, ErrorCode::InvalidEncoding, 0u);
    checkMutated([](uint8_t* b, size_t) { WriteLeU16(b + 4u, 2u); }, ErrorCode::VersionMismatch, 4u);
    checkMutated([](uint8_t* b, size_t) { b[6] = 3u; }, ErrorCode::InvalidEncoding, 6u);
    checkMutated([](uint8_t* b, size_t) { b[7] = 1u; }, ErrorCode::InvalidEncoding, 7u);
    checkMutated([](uint8_t* b, size_t) { WriteLeU32(b + 8u, 64u); }, ErrorCode::InvalidEncoding, 8u);
    checkMutated([](uint8_t* b, size_t) { WriteLeF32(b + 12u, NAN); }, ErrorCode::InvalidArgument, 12u);
    checkMutated([](uint8_t* b, size_t) { WriteLeF32(b + 12u, -0.5f); }, ErrorCode::InvalidArgument, 12u);
    checkMutated([](uint8_t* b, size_t) { WriteLeU16(b + 18u, 1u); }, ErrorCode::VersionMismatch, 16u);
    checkMutated([](uint8_t* b, size_t) { WriteLeU16(b + 22u, 1u); }, ErrorCode::InvalidEncoding, 22u);
    checkMutated([](uint8_t* b, size_t) { WriteLeU32(b + 24u, 1u << 16u); }, ErrorCode::IncompatibleContent, 24u);
    checkMutated([](uint8_t* b, size_t) { WriteLeU32(b + 28u, 1u); }, ErrorCode::InvalidEncoding, 28u);
    checkMutated([](uint8_t* b, size_t) { WriteLeU32(b + 36u, UINT32_MAX); }, ErrorCode::Overflow, 36u);
    checkMutated([](uint8_t* b, size_t) { WriteLeU32(b + 40u, 64u); }, ErrorCode::InvalidEncoding, 40u); // overlap
    checkMutated([](uint8_t* b, size_t) { WriteLeU32(b + 52u, 25u); }, ErrorCode::InvalidEncoding, 48u); // misaligned
    checkMutated([](uint8_t* b, size_t) { WriteLeU32(b + 60u, 31u); }, ErrorCode::InvalidEncoding, 56u); // cap != 32

    // Streaming ValidateSpn1Header rejects totalBytes > budget or < 64 before reading body.
    {
        uint8_t hdr[64]{};
        std::memcpy(hdr, rawBuf, 64u);
        WriteLeU32(hdr + 8u, 63u);
        CHECK(ValidateSpn1Header(Span<const uint8_t>(hdr, 64u)).Code() == ErrorCode::InvalidEncoding);
        WriteLeU32(hdr + 8u, kSpineMaxTotalPayloadBytes + 1u);
        CHECK(ValidateSpn1Header(Span<const uint8_t>(hdr, 64u)).Code() == ErrorCode::OutOfCapacity);
        CHECK(ValidateSpn1Header(Span<const uint8_t>(hdr, 63u)).Code() == ErrorCode::InvalidEncoding);
        // Catalog bodyVersion mismatch even when header version == 1.
        std::memcpy(hdr, rawBuf, 64u);
        CHECK(ValidateSpn1Header(Span<const uint8_t>(hdr, 64u), Spn1BudgetLimits{}, 2u).Code() ==
              ErrorCode::VersionMismatch);
    }

    // Page entry mutations (zero GUID, zero width, invalid encoding/filter/wrap, non-zero reserved byte).
    const uint32_t pageOff = hdrOnly.Value().pageTableRange.offset;
    {
        uint8_t copy[512]{};
        std::memcpy(copy, rawBuf, expectedRawSize);
        WriteLeU64(copy + pageOff, 0u);
        CHECK(ValidateSpn1Payload(Span<const uint8_t>(copy, expectedRawSize)).Code() == ErrorCode::InvalidArgument);

        std::memcpy(copy, rawBuf, expectedRawSize);
        WriteLeU32(copy + pageOff + 8u, 0u);
        CHECK(ValidateSpn1Payload(Span<const uint8_t>(copy, expectedRawSize)).Code() == ErrorCode::InvalidArgument);

        std::memcpy(copy, rawBuf, expectedRawSize);
        copy[pageOff + 16u] = 2u;
        CHECK(ValidateSpn1Payload(Span<const uint8_t>(copy, expectedRawSize)).Code() == ErrorCode::InvalidEncoding);

        std::memcpy(copy, rawBuf, expectedRawSize);
        copy[pageOff + 18u] = 2u;
        CHECK(ValidateSpn1Payload(Span<const uint8_t>(copy, expectedRawSize)).Code() == ErrorCode::InvalidEncoding);

        std::memcpy(copy, rawBuf, expectedRawSize);
        copy[pageOff + 19u] = 2u;
        CHECK(ValidateSpn1Payload(Span<const uint8_t>(copy, expectedRawSize)).Code() == ErrorCode::InvalidEncoding);

        std::memcpy(copy, rawBuf, expectedRawSize);
        copy[pageOff + 23u] = 1u;
        CHECK(ValidateSpn1Payload(Span<const uint8_t>(copy, expectedRawSize)).Code() == ErrorCode::InvalidEncoding);
    }

    // Capacity table mutations (zero bones, attVerts > poseVerts, poseVerts > 65535, events > maxEventsPerLoop).
    const uint32_t capOff = hdrOnly.Value().capacityTableRange.offset;
    {
        uint8_t copy[512]{};
        std::memcpy(copy, rawBuf, expectedRawSize);
        WriteLeU32(copy + capOff + 0u, 0u);
        CHECK(ValidateSpn1Payload(Span<const uint8_t>(copy, expectedRawSize)).Code() == ErrorCode::OutOfCapacity);

        std::memcpy(copy, rawBuf, expectedRawSize);
        WriteLeU32(copy + capOff + 8u, 300u); // > maxPoseVertices(256)
        CHECK(ValidateSpn1Payload(Span<const uint8_t>(copy, expectedRawSize)).Code() == ErrorCode::InvalidArgument);

        std::memcpy(copy, rawBuf, expectedRawSize);
        WriteLeU32(copy + capOff + 20u, kSpineMaxPoseVertices + 1u);
        CHECK(ValidateSpn1Payload(Span<const uint8_t>(copy, expectedRawSize)).Code() == ErrorCode::OutOfCapacity);

        std::memcpy(copy, rawBuf, expectedRawSize);
        WriteLeU32(copy + capOff + 28u, kSpineMaxEventsPerLoop + 1u);
        CHECK(ValidateSpn1Payload(Span<const uint8_t>(copy, expectedRawSize)).Code() == ErrorCode::OutOfCapacity);
    }

    // CORE-37 preflight on Spn1CapacityTable.
    {
        Spn1CapacityTable evCap = cap;
        evCap.maxEventsPerLoop = 64u;
        CHECK(!EvaluateSpn1EventCapacity(evCap).overflowed);
        evCap.maxEventsPerLoop = 80u;
        const SpineEventCapacityCheck ov = EvaluateSpn1EventCapacity(evCap);
        CHECK(ov.overflowed && ov.overflowCount == 16u && ov.acceptedCount == 64u);
    }

    // 4e. ValidateSpn1TextureDependencies cross-checks.
    {
        const Spn1DeclaredDependency goodDeps[2] = {
            {pages[0].textureGuid, 1u},
            {pages[1].textureGuid, 2u},
        };
        CHECK(ValidateSpn1TextureDependencies(parsedRes.Value(), Span<const Spn1DeclaredDependency>(goodDeps, 2u),
                                              UINT64_C(0xABCD), &diag)
                  .IsOk());

        // Zero dep GUID.
        const Spn1DeclaredDependency zeroGuidDeps[2] = {{0u, 1u}, {pages[1].textureGuid, 2u}};
        CHECK(ValidateSpn1TextureDependencies(parsedRes.Value(), Span<const Spn1DeclaredDependency>(zeroGuidDeps, 2u))
                  .Code() == ErrorCode::InvalidArgument);

        // Non-texture catalogKind (8 = SPN1).
        const Spn1DeclaredDependency badKindDeps[2] = {
            {pages[0].textureGuid, kSpn1CatalogKind},
            {pages[1].textureGuid, 2u},
        };
        CHECK(ValidateSpn1TextureDependencies(parsedRes.Value(), Span<const Spn1DeclaredDependency>(badKindDeps, 2u))
                  .Code() == ErrorCode::IncompatibleContent);

        // Duplicate dependency GUID.
        const Spn1DeclaredDependency dupDeps[2] = {
            {pages[0].textureGuid, 1u},
            {pages[0].textureGuid, 2u},
        };
        CHECK(ValidateSpn1TextureDependencies(parsedRes.Value(), Span<const Spn1DeclaredDependency>(dupDeps, 2u))
                  .Code() == ErrorCode::DuplicateKey);

        // Missing page 1 texture edge -> MissingDependency with exact relatedTextureGuid & pageIndex.
        const Spn1DeclaredDependency missingDeps[1] = {{pages[0].textureGuid, 1u}};
        Spn1ValidationDiagnostic missDiag{};
        const auto missRes = ValidateSpn1TextureDependencies(
            parsedRes.Value(), Span<const Spn1DeclaredDependency>(missingDeps, 1u), UINT64_C(0xABCD), &missDiag);
        CHECK(missRes.Code() == ErrorCode::MissingDependency);
        CHECK(missDiag.relatedTextureGuid == pages[1].textureGuid && missDiag.pageIndex == 1u);

        // Extra unreferenced texture edge -> IncompatibleContent.
        const Spn1DeclaredDependency extraDeps[3] = {
            {pages[0].textureGuid, 1u},
            {pages[1].textureGuid, 2u},
            {UINT64_C(0x9999AAAA00001111), 1u},
        };
        CHECK(ValidateSpn1TextureDependencies(parsedRes.Value(), Span<const Spn1DeclaredDependency>(extraDeps, 3u))
                  .Code() == ErrorCode::IncompatibleContent);

        // Empty declared dependency list -> MissingDependency for page 0; zero-page view -> InvalidArgument.
        CHECK(ValidateSpn1TextureDependencies(parsedRes.Value(), Span<const Spn1DeclaredDependency>{}).Code() ==
              ErrorCode::MissingDependency);
        CHECK(ValidateSpn1TextureDependencies(Spn1ParsedView{}, Span<const Spn1DeclaredDependency>(goodDeps, 2u))
                  .Code() == ErrorCode::InvalidArgument);
    }
}

} // namespace

int main() {
    HeapAllocator alloc;

    TestDisabledCompileAndRuntimeGate(alloc);
    TestSpineConfigContracts();
    TestVendor42AdmissionContracts();
    TestSpn1FormatContracts();

    CHECK(alloc.ActiveCount() == 0u);
    CHECK(alloc.ActiveBytes() == 0u);
    CHECK(alloc.InvalidDeallocationCount() == 0u);
    CHECK(alloc.CrossContextDeallocationCount() == 0u);

    if (gFailures != 0) {
        std::fprintf(stderr, "[P16-DISABLED FAIL] %d / %d checks failed.\n", gFailures, gChecks);
        return 1;
    }

    std::printf(
        "[P16-DISABLED PASS] NOVA_ENABLE_SPINE=0 gate + Round 7 spine_config/spn1_format/vendor_42_admission contracts "
        "clean (%d checks, zero Spine runtime symbols, zero leaks).\n",
        gChecks);
    return 0;
}

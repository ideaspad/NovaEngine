#include <stdio.h>

#include "memory/allocator.hpp"
#include "packaging.hpp"

int main() {
    using namespace nova;
    using namespace nova::pkg;
    using namespace nova::ext;

    HeapAllocator allocator;
    const uint8_t sample[4] = {'N', 'O', 'V', 'A'};
    const Digest32 d = ComputeSha256(Span<const uint8_t>(sample, 4));
    char hex[65]{};
    FormatDigestHex(d, hex);

    TargetReleaseRecord rec{};
    rec.target = PlatformTarget::IOS;
    rec.technicalStatus = TechnicalEvidenceStatus::Verified;
    rec.physicalDeviceStatus = TechnicalEvidenceStatus::BlockedMissingEnv;
    rec.channelReviewStatus = ChannelReviewStatus::PendingManualReview;
    rec.licensesComplete = true;
    rec.devToolsStripped = true;
    rec.reproducibleBuildVerified = true;
    const ReleaseGateResult gate = EvaluateReleaseGate(rec);
    if (gate.canMarkApproved || gate.verdict != ReleaseVerdict::Uncertified) {
        return 1;
    }

    PlatformExtensionHost host;
    host.Initialize(kTargetMaskDesktop, false);
    if (host.HasMockExtension()) {
        return 2;
    }

    SdkCompatibilityPolicy sdkPolicy{};
    sdkPolicy.sdkVersion = SemVer{0, 1, 0};
    sdkPolicy.minSupportedEngineVersion = SemVer{0, 1, 0};
    ConsumerSdkRequest sdkReq{};
    sdkReq.targetSdkVersion = SemVer{0, 1, 0};
    sdkReq.engineVersion = SemVer{0, 1, 0};
    if (NegotiateSdkCompatibility(sdkPolicy, sdkReq).classification != CompatibilityClassification::Compatible) {
        return 4;
    }

    if (allocator.ActiveCount() != 0 || allocator.ActiveBytes() != 0) {
        return 3;
    }

    printf("NOVA_PACKAGING_PURITY tag=%s sha8=%.8s ios_verdict=%s leaks=0 ok\n",
           PackagingVersionTag(), hex, ReleaseVerdictName(gate.verdict));
    return 0;
}

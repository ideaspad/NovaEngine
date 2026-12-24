#include <stdio.h>
#include <string.h>

#include "memory/allocator.hpp"
#include "packaging.hpp"

namespace {

using namespace nova;
using namespace nova::pkg;
using namespace nova::ext;

// Compile-time boundary verification across all packaging public headers.
static_assert(kPackagingHeaderAbiVersion == kPlatformExtensionAbiVersion);
static_assert(IsValidHexEncodedLength(kSha256HexLength, kSha256Size));
static_assert(!IsValidHexEncodedLength(0u, SIZE_MAX));
static_assert(!IsValidKeyId(0u) && IsValidKeyId(1u));
static_assert(!IsSupportedDistributionPlatform(PlatformTarget::OHOS));
static_assert(!IsSupportedDistributionPlatform(PlatformTarget::MinigameWx));
static_assert(!IsSupportedDistributionPlatform(PlatformTarget::MinigameTt));
static_assert(IsSecurityVersionAllowed(2u, 1u, 2u) && !IsSecurityVersionAllowed(1u, 1u, 2u));
static_assert(!IsValidExtensionTargetMask(kTargetMaskReservedRetired));
static_assert(!IsSingleCapabilityBit(kCapLogin | kCapIap));
static_assert(IsSemVerInRange(SemVer{0u, 1u, 0u}, SemVerRange{SemVer{0u, 1u, 0u}, SemVer{0u, 2u, 0u}, true}));
static_assert(!IsSemVerInRange(SemVer{0u, 2u, 0u}, SemVerRange{SemVer{0u, 1u, 0u}, SemVer{0u, 2u, 0u}, true}));

[[nodiscard]] bool VerifyCryptoBoundaries(Digest32& outSampleDigest, char outHex[kSha256HexBufferSize]) noexcept {
    const uint8_t sample[4] = {'N', 'O', 'V', 'A'};
    outSampleDigest = ComputeSha256(Span<const uint8_t>(sample, sizeof(sample)));
    FormatDigestHex(outSampleDigest, outHex);
    if (outSampleDigest.IsZero() || !IsValidHexBytesView(StringView(outHex, kSha256HexLength), kSha256Size)) {
        return false;
    }

    Digest32 parsed{};
    if (!ParseHexBytes(StringView(outHex, kSha256HexLength), parsed.bytes, kSha256Size) ||
        !parsed.Equals(outSampleDigest)) {
        return false;
    }

    uint8_t scratch[4]{};
    if (ParseHexBytes(StringView("abc", 3u), scratch, 2u) ||
        ParseHexBytes(StringView("00gg", 4u), scratch, 2u) ||
        ParseHexBytes(StringView("0011", 4u), nullptr, 2u) ||
        ParseHexBytes(StringView(), scratch, SIZE_MAX)) {
        return false;
    }

    const uint8_t a[4] = {1u, 2u, 3u, 4u};
    const uint8_t b[4] = {1u, 2u, 3u, 5u};
    if (!ConstantTimeEquals(nullptr, nullptr, 0u) ||
        ConstantTimeEquals(a, nullptr, 4u) ||
        !ConstantTimeEquals(a, a, 4u) ||
        ConstantTimeEquals(a, b, 4u)) {
        return false;
    }

    ReleaseKeyRing ring;
    ring.Reset();
    PublicKey32 zeroKey{};
    PublicKey32 nonZeroKey{};
    nonZeroKey.bytes[0] = 0x11u;
    if (ring.RegisterKey(0u, nonZeroKey) != ErrorCode::InvalidArgument ||
        ring.RegisterKey(1u, zeroKey) != ErrorCode::InvalidArgument ||
        ring.RegisterKey(1u, nonZeroKey) != ErrorCode::Ok ||
        ring.RegisterKey(1u, nonZeroKey) != ErrorCode::DuplicateKey ||
        ring.RevokeContentDigest(Digest32{}) != ErrorCode::InvalidArgument ||
        ring.RevokeKey(99u) != ErrorCode::NotFound ||
        ring.RevokeKey(1u) != ErrorCode::Ok ||
        !ring.IsKeyRevoked(1u)) {
        return false;
    }

    Signature64 zeroSig{};
    if (ring.VerifyDetached(99u, Span<const uint8_t>(sample, 4u), zeroSig) != KeyVerifyStatus::UnknownKey ||
        ring.VerifyDetached(1u, Span<const uint8_t>(sample, 4u), zeroSig) != KeyVerifyStatus::KeyRevoked) {
        return false;
    }
    return true;
}

[[nodiscard]] bool VerifyUpdatePolicyBoundaries() noexcept {
    if (DefaultAllowedRepresentations(FeatureProfileId::Release2DWebStatic, PlatformTarget::OHOS) != 0u ||
        DefaultAllowedRepresentations(FeatureProfileId::Release2DWebStatic, PlatformTarget::MinigameWx) != 0u ||
        DefaultAllowedRepresentations(FeatureProfileId::Release2DWebStatic, PlatformTarget::MinigameTt) != 0u ||
        DefaultAllowedRepresentations(FeatureProfileId::Release2DWebStatic, PlatformTarget::Windows) != 0u ||
        DefaultAllowedRepresentations(FeatureProfileId::Release2DWebStatic, static_cast<PlatformTarget>(2u)) != 0u ||
        DefaultAllowedRepresentations(static_cast<FeatureProfileId>(99u), PlatformTarget::Web) != 0u) {
        return false;
    }
    if ((DefaultAllowedRepresentations(FeatureProfileId::Release2DWebSource, PlatformTarget::IOS) &
         kRepSourceScript) != 0u ||
        (DefaultAllowedRepresentations(FeatureProfileId::DevDesktop, PlatformTarget::IOS) & kRepSourceScript) != 0u) {
        return false;
    }

    const uint8_t pe[4] = {'M', 'Z', 0x90u, 0x00u};
    const uint8_t elf[4] = {0x7fu, 'E', 'L', 'F'};
    const uint8_t wasm[4] = {0x00u, 'a', 's', 'm'};
    const uint8_t macho[4] = {0xcfu, 0xfau, 0xedu, 0xfeu};
    const uint8_t shebang[4] = {'#', '!', '/', 'b'};
    const uint8_t nvbc[4] = {'N', 'V', 'B', 'C'};
    const char* das = "options gen2\n";
    const char* plainJson = "{\"hp\":100}";
    if (DetectExecutableMagic(Span<const uint8_t>()) != ExecutableMagicKind::None ||
        DetectExecutableMagic(Span<const uint8_t>(reinterpret_cast<const uint8_t*>(plainJson), strlen(plainJson))) !=
            ExecutableMagicKind::None ||
        DetectExecutableMagic(Span<const uint8_t>(pe, sizeof(pe))) != ExecutableMagicKind::PeExecutable ||
        DetectExecutableMagic(Span<const uint8_t>(elf, sizeof(elf))) != ExecutableMagicKind::ElfBinary ||
        DetectExecutableMagic(Span<const uint8_t>(wasm, sizeof(wasm))) != ExecutableMagicKind::WasmModule ||
        DetectExecutableMagic(Span<const uint8_t>(macho, sizeof(macho))) != ExecutableMagicKind::MachOBinary ||
        DetectExecutableMagic(Span<const uint8_t>(shebang, sizeof(shebang))) != ExecutableMagicKind::ScriptShebang ||
        DetectExecutableMagic(Span<const uint8_t>(nvbc, sizeof(nvbc))) != ExecutableMagicKind::NovaBytecode ||
        DetectExecutableMagic(Span<const uint8_t>(reinterpret_cast<const uint8_t*>(das), strlen(das))) !=
            ExecutableMagicKind::DaScriptSource) {
        return false;
    }

    UpdateManifest manifest{};
    uint8_t buf[16]{};
    size_t written = 123u;
    if (CanonicalizeManifestForSigning(manifest, nullptr, sizeof(buf), written) || written != 0u ||
        CanonicalizeManifestForSigning(manifest, buf, sizeof(buf), written)) {
        return false;
    }
    manifest.itemCount = kMaxManifestItems + 1u;
    if (CanonicalizeManifestForSigning(manifest, buf, sizeof(buf), written)) {
        return false;
    }

    ShellCapabilities caps{};
    caps.platform = PlatformTarget::Web;
    ReleaseKeyRing emptyRing;
    emptyRing.Reset();

    UpdateManifest retiredManifest{};
    retiredManifest.platform = PlatformTarget::OHOS;
    retiredManifest.itemCount = 1u;
    const UpdatePayloadData onePayload[1] = {{Span<const uint8_t>(reinterpret_cast<const uint8_t*>(plainJson), 10u)}};
    if (VerifyContentUpdate(caps, emptyRing, retiredManifest, Span<const UpdatePayloadData>(onePayload, 1u)).reason !=
        VerifyRejectionReason::UnsupportedPlatform) {
        return false;
    }

    UpdateManifest emptyItems{};
    emptyItems.platform = PlatformTarget::Web;
    emptyItems.itemCount = 0u;
    if (VerifyContentUpdate(caps, emptyRing, emptyItems, Span<const UpdatePayloadData>()).reason !=
        VerifyRejectionReason::EmptyPayloadList) {
        return false;
    }

    emptyItems.itemCount = 1u;
    if (VerifyContentUpdate(caps, emptyRing, emptyItems, Span<const UpdatePayloadData>()).reason !=
        VerifyRejectionReason::PayloadCountMismatch) {
        return false;
    }
    if (VerifyContentUpdate(caps, emptyRing, emptyItems, Span<const UpdatePayloadData>(onePayload, 1u)).reason !=
        VerifyRejectionReason::UnknownKey) {
        return false;
    }
    return true;
}

[[nodiscard]] bool VerifyPlatformExtensionBoundaries() noexcept {
    MockPlatformSdkExtension mockExt;
    PlatformExtensionHost host;
    host.Initialize(kTargetMaskDesktop, false);
    if (host.HasMockExtension() ||
        host.RegisterExtension(nullptr) != ErrorCode::InvalidArgument ||
        host.RegisterExtension(&mockExt) != ErrorCode::IncompatibleContent ||
        host.HasMockExtension()) {
        return false;
    }
    if (host.BeginRequest(kCapLogin | kCapIap).Code() != ErrorCode::InvalidArgument) {
        return false;
    }

    ExtensionCallbackEnvelope stale{};
    stale.requestId = 1u;
    stale.sessionGeneration = 0u;
    if (host.DeliverCallback(stale) != CallbackDispatchStatus::RejectedStaleSession) {
        return false;
    }

    PlatformExtensionHost retiredHost;
    retiredHost.Initialize(kTargetMaskReservedRetired, true);
    if (retiredHost.RegisterExtension(&mockExt) != ErrorCode::UnsupportedPlatform ||
        retiredHost.BeginRequest(kCapLogin).Code() != ErrorCode::UnsupportedPlatform) {
        return false;
    }
    return true;
}

[[nodiscard]] bool VerifyReleaseAndSdkBoundaries(ReleaseGateResult& outIosGate) noexcept {
    TargetReleaseRecord rec{};
    rec.target = PlatformTarget::IOS;
    rec.technicalStatus = TechnicalEvidenceStatus::Verified;
    rec.physicalDeviceStatus = TechnicalEvidenceStatus::BlockedMissingEnv;
    rec.channelReviewStatus = ChannelReviewStatus::PendingManualReview;
    rec.licensesComplete = true;
    rec.devToolsStripped = true;
    rec.reproducibleBuildVerified = true;
    outIosGate = EvaluateReleaseGate(rec);
    if (outIosGate.canMarkApproved || outIosGate.verdict != ReleaseVerdict::Uncertified) {
        return false;
    }

    TargetReleaseRecord retiredRec = rec;
    retiredRec.target = PlatformTarget::OHOS;
    retiredRec.physicalDeviceStatus = TechnicalEvidenceStatus::Verified;
    retiredRec.channelReviewStatus = ChannelReviewStatus::Approved;
    retiredRec.signingComplete = true;
    const ReleaseGateResult retiredGate = EvaluateReleaseGate(retiredRec);
    if (retiredGate.canMarkApproved || retiredGate.verdict != ReleaseVerdict::Blocked ||
        (retiredGate.blockFlags & kBlockTechnicalFailed) == 0u) {
        return false;
    }

    TargetReleaseRecord mockRec = rec;
    mockRec.hasMockSdk = true;
    if (EvaluateReleaseGate(mockRec).verdict != ReleaseVerdict::Blocked) {
        return false;
    }

    SemVer parsed{};
    if (!ParseSemVer("0.1.0", parsed) || parsed.major != 0u || parsed.minor != 1u || parsed.patch != 0u ||
        !ParseSemVer("4294967295.0.0", parsed) || parsed.major != UINT32_MAX ||
        ParseSemVer("0.0.0", parsed) ||
        ParseSemVer("01.0.0", parsed) ||
        ParseSemVer("1.2", parsed) ||
        ParseSemVer("1.2.3.4", parsed) ||
        ParseSemVer("4294967296.0.0", parsed) ||
        ParseSemVer(StringView("0.1\0.0", 6u), parsed)) {
        return false;
    }

    SdkCompatibilityPolicy sdkPolicy{};
    sdkPolicy.sdkVersion = SemVer{0u, 1u, 0u};
    sdkPolicy.minSupportedEngineVersion = SemVer{0u, 1u, 0u};
    ConsumerSdkRequest sdkReq{};
    sdkReq.targetSdkVersion = SemVer{0u, 1u, 0u};
    sdkReq.engineVersion = SemVer{0u, 1u, 0u};
    if (NegotiateSdkCompatibility(sdkPolicy, sdkReq).classification != CompatibilityClassification::Compatible) {
        return false;
    }

    ConsumerSdkRequest previewReq = sdkReq;
    previewReq.channel = SdkReleaseChannel::Preview;
    if (NegotiateSdkCompatibility(sdkPolicy, previewReq).classification !=
        CompatibilityClassification::UnsupportedChannel) {
        return false;
    }

    SdkCompatibilityPolicy badEpochs = sdkPolicy;
    badEpochs.minSupportedAbiEpoch = 2u;
    badEpochs.abiEpoch = 1u;
    if (HasValidSdkCompatibilityPolicyEpochs(badEpochs) ||
        NegotiateSdkCompatibility(badEpochs, sdkReq).classification != CompatibilityClassification::BreakingUpgrade) {
        return false;
    }

    ConsumerManifestRequirements reqs{};
    reqs.installedSdkVersion = SemVer{0u, 1u, 0u};
    reqs.requiredPlatformMask = kSdkPlatformWeb;
    reqs.supportedPlatformMask = kSdkPlatformFormalFourMask | kSdkPlatformHeadless;
    if (!HasValidConsumerManifestRequirements(reqs)) {
        return false;
    }

    ExternalConsumerManifest manifest{};
    manifest.packageId = "com.nova.purity";
    manifest.consumerVersion = "1.0.0";
    manifest.supportedSdkRange = SemVerRange{SemVer{0u, 1u, 0u}, SemVer{0u, 2u, 0u}, true};
    manifest.declaredPlatformMask = kSdkPlatformFormalFourMask;
    manifest.primaryTarget = PlatformTarget::Web;
    manifest.contentDigest.bytes[0] = 0x5au;
    if (!VerifyExternalConsumerManifest(manifest, reqs).valid) {
        return false;
    }

    ExternalConsumerManifest zeroDigest = manifest;
    zeroDigest.contentDigest = Digest32{};
    if (VerifyExternalConsumerManifest(zeroDigest, reqs).primaryError != ConsumerManifestError::MissingContentDigest) {
        return false;
    }

    ExternalConsumerManifest ohosManifest = manifest;
    ohosManifest.primaryTarget = PlatformTarget::OHOS;
    if (VerifyExternalConsumerManifest(ohosManifest, reqs).primaryError !=
        ConsumerManifestError::UnsupportedPlatformRequested) {
        return false;
    }

    ExternalConsumerManifest traversalManifest = manifest;
    traversalManifest.packageId = "../escape";
    if (VerifyExternalConsumerManifest(traversalManifest, reqs).primaryError !=
        ConsumerManifestError::InvalidPackageId) {
        return false;
    }

    TrialSandboxGuard sandbox;
    sandbox.BeginTrial();
    if (sandbox.TryPayment() != ErrorCode::InvalidState ||
        sandbox.TryGrantReward() != ErrorCode::InvalidState ||
        sandbox.TryCloudWrite() != ErrorCode::InvalidState ||
        sandbox.TryOverwriteFormalSave() != ErrorCode::InvalidState ||
        sandbox.BlockedAttempts() != 4u) {
        return false;
    }
    sandbox.EndTrial();
    if (sandbox.TryPayment() != ErrorCode::Ok) {
        return false;
    }
    return true;
}

} // namespace

int main() {
    HeapAllocator allocator;
    Digest32 sampleDigest{};
    char hex[kSha256HexBufferSize]{};
    if (!VerifyCryptoBoundaries(sampleDigest, hex)) {
        return 1;
    }
    if (!VerifyUpdatePolicyBoundaries()) {
        return 2;
    }
    if (!VerifyPlatformExtensionBoundaries()) {
        return 3;
    }
    ReleaseGateResult gate{};
    if (!VerifyReleaseAndSdkBoundaries(gate)) {
        return 4;
    }
    if (allocator.ActiveCount() != 0 || allocator.ActiveBytes() != 0) {
        return 5;
    }

    printf("NOVA_PACKAGING_PURITY tag=%s sha8=%.8s ios_verdict=%s leaks=0 ok\n",
           PackagingVersionTag(), hex, ReleaseVerdictName(gate.verdict));
    return 0;
}

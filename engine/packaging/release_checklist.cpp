#include "release_checklist.hpp"

#include <limits.h>

namespace nova::pkg {

namespace {

[[nodiscard]] bool ParseDecimalComponent(StringView segment, uint32_t& outValue) noexcept {
    if (segment.IsEmpty() || segment.Data() == nullptr) {
        return false;
    }
    if (segment.Size() > 1u && segment[0] == '0') {
        return false; // Reject non-canonical leading zeros (SemVer 2.0.0 §2).
    }
    uint64_t acc = 0u;
    for (size_t i = 0; i < segment.Size(); ++i) {
        const char ch = segment[i];
        if (ch < '0' || ch > '9') {
            return false;
        }
        acc = acc * 10u + static_cast<uint64_t>(ch - '0');
        if (acc > UINT32_MAX) {
            return false;
        }
    }
    outValue = static_cast<uint32_t>(acc);
    return true;
}

[[nodiscard]] bool IsAsciiAlphaNum(char ch) noexcept {
    return (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9');
}

[[nodiscard]] bool IsValidFeatureProfile(FeatureProfileId profile) noexcept {
    switch (profile) {
        case FeatureProfileId::DevDesktop:
        case FeatureProfileId::Release2DWebStatic:
        case FeatureProfileId::Release2DWebSource:
        case FeatureProfileId::Experiment2DSerialized:
        case FeatureProfileId::Release2DMobile:
        case FeatureProfileId::OfflineHeadless:
            return true;
    }
    return false;
}

[[nodiscard]] bool IsValidConsumerPackageId(StringView packageId) noexcept {
    if (packageId.IsEmpty() || packageId.Data() == nullptr || packageId.Size() > 128u) {
        return false;
    }
    if (!IsAsciiAlphaNum(packageId[0]) || packageId[packageId.Size() - 1u] == '.') {
        return false;
    }
    for (size_t i = 0; i < packageId.Size(); ++i) {
        const char ch = packageId[i];
        const bool ok = IsAsciiAlphaNum(ch) || ch == '.' || ch == '_' || ch == '-';
        if (!ok) {
            return false;
        }
        if (ch == '.' && i + 1u < packageId.Size() && packageId[i + 1u] == '.') {
            return false; // Reject ".." traversal-like tokens.
        }
    }
    return true;
}

void RecordConsumerError(ConsumerManifestVerificationResult& result,
                         ConsumerManifestError err,
                         uint32_t flag) noexcept {
    if (result.primaryError == ConsumerManifestError::None) {
        result.primaryError = err;
    }
    result.errorFlags |= flag;
}

} // namespace

ReleaseGateResult EvaluateReleaseGate(const TargetReleaseRecord& record) noexcept {
    ReleaseGateResult result{};
    uint32_t blocks = kBlockNone;

    // Fail closed on retired/unapproved platforms (e.g. OHOS, MinigameWx, MinigameTt, unknown enum)
    // and invalid feature profile enum values.
    if (PlatformTargetToSdkBit(record.target) == kSdkPlatformNone || !IsValidFeatureProfile(record.profile)) {
        blocks |= kBlockTechnicalFailed;
    }
    if (record.technicalStatus != TechnicalEvidenceStatus::Verified) {
        blocks |= kBlockTechnicalFailed;
    }
    if (record.physicalDeviceStatus != TechnicalEvidenceStatus::Verified) {
        blocks |= kBlockMissingDeviceEvidence;
    }
    if (!record.licensesComplete || record.channelReviewStatus == ChannelReviewStatus::BlockedMissingLicense) {
        blocks |= kBlockMissingLicense;
    }
    if (!record.signingComplete || record.channelReviewStatus == ChannelReviewStatus::BlockedMissingSigning) {
        blocks |= kBlockMissingSigning;
    }
    if (record.channelReviewStatus != ChannelReviewStatus::Approved) {
        blocks |= kBlockChannelNotApproved;
    }
    if (record.hasMockSdk) {
        blocks |= kBlockMockSdkPresent;
    }
    if (!record.devToolsStripped) {
        blocks |= kBlockDevToolLeaked;
    }
    if (!record.reproducibleBuildVerified) {
        blocks |= kBlockReproducibilityUnverified;
    }

    result.blockFlags = blocks;
    if (blocks == kBlockNone) {
        result.verdict = ReleaseVerdict::Approved;
        result.canMarkApproved = true;
        return result;
    }

    // Hard blockers (technical failure, missing license, dev-tool leak, mock SDK present) -> Blocked.
    const uint32_t hardMask = kBlockTechnicalFailed | kBlockMissingLicense | kBlockMockSdkPresent | kBlockDevToolLeaked;
    if ((blocks & hardMask) != 0) {
        result.verdict = ReleaseVerdict::Blocked;
    } else {
        // Technically verified & license-clean, but missing physical device, signing, or manual channel review -> Uncertified.
        result.verdict = ReleaseVerdict::Uncertified;
    }
    result.canMarkApproved = false;
    return result;
}

const char* ReleaseVerdictName(ReleaseVerdict verdict) noexcept {
    switch (verdict) {
        case ReleaseVerdict::Approved: return "approved";
        case ReleaseVerdict::Uncertified: return "uncertified";
        case ReleaseVerdict::Blocked: return "blocked";
    }
    return "blocked";
}

bool ParseSemVer(StringView text, SemVer& outVersion) noexcept {
    outVersion = SemVer{};
    // Max canonical "4294967295.4294967295.4294967295" is 32 ASCII bytes.
    if (text.IsEmpty() || text.Data() == nullptr || text.Size() > 32u || text.ContainsEmbeddedNul()) {
        return false;
    }
    size_t dot1 = text.Size();
    size_t dot2 = text.Size();
    for (size_t i = 0; i < text.Size(); ++i) {
        if (text[i] == '.') {
            if (dot1 == text.Size()) {
                dot1 = i;
            } else if (dot2 == text.Size()) {
                dot2 = i;
            } else {
                return false; // More than two dots.
            }
        }
    }
    if (dot1 == text.Size() || dot2 == text.Size()) {
        return false;
    }
    SemVer parsed{};
    if (!ParseDecimalComponent(text.Substr(0u, dot1), parsed.major) ||
        !ParseDecimalComponent(text.Substr(dot1 + 1u, dot2 - dot1 - 1u), parsed.minor) ||
        !ParseDecimalComponent(text.Substr(dot2 + 1u, text.Size() - dot2 - 1u), parsed.patch)) {
        return false;
    }
    if (!IsValidSemVer(parsed)) {
        return false;
    }
    outVersion = parsed;
    return true;
}

SdkReleaseChannel ParseSdkReleaseChannel(StringView channelName) noexcept {
    if (channelName.Equals("stable")) {
        return SdkReleaseChannel::Stable;
    }
    if (channelName.Equals("candidate") || channelName.Equals("rc")) {
        return SdkReleaseChannel::Candidate;
    }
    if (channelName.Equals("preview")) {
        return SdkReleaseChannel::Preview;
    }
    if (channelName.Equals("lts")) {
        return SdkReleaseChannel::Lts;
    }
    if (channelName.Equals("deprecated")) {
        return SdkReleaseChannel::Deprecated;
    }
    return SdkReleaseChannel::Unknown;
}

const char* SdkReleaseChannelName(SdkReleaseChannel channel) noexcept {
    switch (channel) {
        case SdkReleaseChannel::Unknown: return "unknown";
        case SdkReleaseChannel::Stable: return "stable";
        case SdkReleaseChannel::Candidate: return "candidate";
        case SdkReleaseChannel::Preview: return "preview";
        case SdkReleaseChannel::Lts: return "lts";
        case SdkReleaseChannel::Deprecated: return "deprecated";
    }
    return "unknown";
}

const char* CompatibilityClassificationName(CompatibilityClassification classification) noexcept {
    switch (classification) {
        case CompatibilityClassification::Compatible: return "Compatible";
        case CompatibilityClassification::MigrationRequired: return "MigrationRequired";
        case CompatibilityClassification::BreakingUpgrade: return "BreakingUpgrade";
        case CompatibilityClassification::UnsupportedChannel: return "UnsupportedChannel";
    }
    return "BreakingUpgrade";
}

SdkCompatibilityResult NegotiateSdkCompatibility(const SdkCompatibilityPolicy& policy,
                                                 const ConsumerSdkRequest& request) noexcept {
    SdkCompatibilityResult result{};
    uint32_t flags = kCompatFlagNone;

    // 1. Channel eligibility check first (UnsupportedChannel).
    if (request.channel == SdkReleaseChannel::Deprecated || policy.channel == SdkReleaseChannel::Deprecated) {
        flags |= kCompatFlagChannelDeprecated | kCompatFlagUnsupportedChannel;
    }
    const uint32_t reqChannelBit = SdkReleaseChannelBit(request.channel);
    const uint32_t policyChannelBit = SdkReleaseChannelBit(policy.channel);
    if (reqChannelBit == kSdkChannelNone || policyChannelBit == kSdkChannelNone ||
        (reqChannelBit & policy.allowedChannelMask) == 0u) {
        flags |= kCompatFlagUnsupportedChannel;
        result.classification = CompatibilityClassification::UnsupportedChannel;
        result.flags = flags;
        result.canLoadWithoutMigration = false;
        result.requiresMigration = false;
        return result;
    }

    // 2. Version and policy sanity check (fail closed on zeroed epochs/versions).
    if (!IsValidSemVer(policy.sdkVersion) || !IsValidSemVer(request.targetSdkVersion) ||
        !IsValidSemVer(policy.minSupportedEngineVersion) || !IsValidSemVer(request.engineVersion) ||
        policy.abiEpoch == 0u || policy.minSupportedAbiEpoch == 0u ||
        policy.schemaVersion == 0u || policy.minSupportedSchemaVersion == 0u ||
        policy.minSupportedRuntimeVersion == 0u ||
        policy.minSupportedAbiEpoch > policy.abiEpoch ||
        policy.minSupportedSchemaVersion > policy.schemaVersion) {
        result.classification = CompatibilityClassification::BreakingUpgrade;
        result.flags = kCompatFlagInvalidVersion;
        result.canLoadWithoutMigration = false;
        result.requiresMigration = false;
        return result;
    }

    // 3. Collect breaking vs migration-required conditions.
    bool breaking = false;
    bool migration = false;

    if (request.targetSdkVersion.major != policy.sdkVersion.major) {
        flags |= kCompatFlagMajorMismatch;
        breaking = true;
    }
    if (CompareSemVer(request.targetSdkVersion, policy.sdkVersion) > 0) {
        flags |= kCompatFlagConsumerNewerThanSdk;
        breaking = true;
    }
    if (CompareSemVer(request.engineVersion, policy.minSupportedEngineVersion) < 0) {
        flags |= kCompatFlagEngineTooOld;
        breaking = true;
    }
    if (request.runtimeVersion < policy.minSupportedRuntimeVersion) {
        flags |= kCompatFlagRuntimeTooOld;
        breaking = true;
    }
    if (request.abiEpoch < policy.minSupportedAbiEpoch || request.abiEpoch > policy.abiEpoch) {
        flags |= kCompatFlagAbiEpochMismatch;
        breaking = true;
    } else if (request.abiEpoch < policy.abiEpoch) {
        flags |= kCompatFlagAbiMigrationNeeded;
        migration = true;
    }
    if (request.schemaVersion < policy.minSupportedSchemaVersion || request.schemaVersion > policy.schemaVersion) {
        flags |= kCompatFlagSchemaEpochMismatch;
        breaking = true;
    } else if (request.schemaVersion < policy.schemaVersion) {
        flags |= kCompatFlagSchemaMigrationNeeded;
        migration = true;
    }

    if (!breaking && request.targetSdkVersion.minor < policy.sdkVersion.minor && policy.requireMigrationOnMinorJump) {
        flags |= kCompatFlagMinorMigrationNeeded;
        migration = true;
    }

    result.flags = flags;
    if (breaking) {
        result.classification = CompatibilityClassification::BreakingUpgrade;
        result.canLoadWithoutMigration = false;
        result.requiresMigration = false;
    } else if (migration) {
        result.classification = CompatibilityClassification::MigrationRequired;
        result.canLoadWithoutMigration = false;
        result.requiresMigration = true;
    } else {
        result.classification = CompatibilityClassification::Compatible;
        result.canLoadWithoutMigration = true;
        result.requiresMigration = false;
    }
    return result;
}

ConsumerManifestVerificationResult VerifyExternalConsumerManifest(
    const ExternalConsumerManifest& manifest,
    const ConsumerManifestRequirements& requirements) noexcept {
    ConsumerManifestVerificationResult result{};

    if (!IsValidConsumerPackageId(manifest.packageId)) {
        RecordConsumerError(result, ConsumerManifestError::InvalidPackageId, kConsumerErrInvalidPackageId);
    }

    if (!IsValidSemVer(requirements.installedSdkVersion) || !IsValidSemVerRange(manifest.supportedSdkRange)) {
        RecordConsumerError(result, ConsumerManifestError::InvalidSdkVersionRange, kConsumerErrInvalidSdkRange);
    } else if (!IsSemVerInRange(requirements.installedSdkVersion, manifest.supportedSdkRange)) {
        RecordConsumerError(result, ConsumerManifestError::SdkVersionOutOfRange, kConsumerErrSdkOutOfRange);
    }

    const uint32_t channelBit = SdkReleaseChannelBit(manifest.channel);
    if (channelBit == kSdkChannelNone || (channelBit & requirements.allowedChannelMask) == 0u) {
        RecordConsumerError(result, ConsumerManifestError::UnsupportedChannel, kConsumerErrUnsupportedChannel);
    }

    if (requirements.sdkAbiEpoch == 0u || manifest.abiEpoch == 0u || manifest.abiEpoch != requirements.sdkAbiEpoch) {
        RecordConsumerError(result, ConsumerManifestError::AbiEpochMismatch, kConsumerErrAbiEpochMismatch);
    }

    if (requirements.minSupportedSchemaVersion == 0u || requirements.maxSupportedSchemaVersion == 0u ||
        manifest.schemaVersion == 0u ||
        requirements.minSupportedSchemaVersion > requirements.maxSupportedSchemaVersion ||
        manifest.schemaVersion < requirements.minSupportedSchemaVersion ||
        manifest.schemaVersion > requirements.maxSupportedSchemaVersion) {
        RecordConsumerError(result, ConsumerManifestError::SchemaVersionUnsupported, kConsumerErrSchemaUnsupported);
    }

    // Platform target audit: reject retired targets (including PlatformTarget::OHOS = 5) and unknown bits.
    const uint32_t allowedPlatforms = requirements.supportedPlatformMask & kSdkPlatformAllSupportedMask;
    const uint32_t primaryBit = PlatformTargetToSdkBit(manifest.primaryTarget);
    const uint32_t invalidDeclaredBits = manifest.declaredPlatformMask & ~allowedPlatforms;
    uint32_t unsupportedMask = invalidDeclaredBits;
    if (primaryBit != kSdkPlatformNone && (primaryBit & allowedPlatforms) == 0u) {
        unsupportedMask |= primaryBit;
    }
    if (primaryBit == kSdkPlatformNone || (primaryBit & allowedPlatforms) == 0u || invalidDeclaredBits != 0u) {
        result.unsupportedPlatformMask = unsupportedMask;
        RecordConsumerError(
            result, ConsumerManifestError::UnsupportedPlatformRequested, kConsumerErrUnsupportedPlatforms);
    }

    const uint32_t requiredMask = requirements.requiredPlatformMask | primaryBit;
    const uint32_t missingMask = requiredMask & ~manifest.declaredPlatformMask;
    if (manifest.declaredPlatformMask == kSdkPlatformNone || missingMask != kSdkPlatformNone) {
        result.missingPlatformMask = missingMask;
        RecordConsumerError(result, ConsumerManifestError::MissingRequiredPlatforms, kConsumerErrMissingPlatforms);
    }

    // Content digest presence checks (non-zero 32-byte SHA-256 required).
    if (manifest.contentDigest.IsZero()) {
        RecordConsumerError(result, ConsumerManifestError::MissingContentDigest, kConsumerErrMissingContentDigest);
    }
    if (manifest.requireHeaderAndTemplateDigests) {
        if (manifest.publicHeadersDigest.IsZero()) {
            RecordConsumerError(result, ConsumerManifestError::MissingHeaderDigest, kConsumerErrMissingHeaderDigest);
        }
        if (manifest.templatesDigest.IsZero()) {
            RecordConsumerError(result, ConsumerManifestError::MissingTemplateDigest, kConsumerErrMissingTemplateDigest);
        }
    }

    result.valid = (result.errorFlags == kConsumerErrNone);
    return result;
}

const char* ConsumerManifestErrorName(ConsumerManifestError error) noexcept {
    switch (error) {
        case ConsumerManifestError::None: return "None";
        case ConsumerManifestError::InvalidPackageId: return "InvalidPackageId";
        case ConsumerManifestError::InvalidSdkVersionRange: return "InvalidSdkVersionRange";
        case ConsumerManifestError::SdkVersionOutOfRange: return "SdkVersionOutOfRange";
        case ConsumerManifestError::UnsupportedChannel: return "UnsupportedChannel";
        case ConsumerManifestError::AbiEpochMismatch: return "AbiEpochMismatch";
        case ConsumerManifestError::SchemaVersionUnsupported: return "SchemaVersionUnsupported";
        case ConsumerManifestError::UnsupportedPlatformRequested: return "UnsupportedPlatformRequested";
        case ConsumerManifestError::MissingRequiredPlatforms: return "MissingRequiredPlatforms";
        case ConsumerManifestError::MissingContentDigest: return "MissingContentDigest";
        case ConsumerManifestError::MissingHeaderDigest: return "MissingHeaderDigest";
        case ConsumerManifestError::MissingTemplateDigest: return "MissingTemplateDigest";
    }
    return "InvalidPackageId";
}

} // namespace nova::pkg

#pragma once

#include <stddef.h>
#include <stdint.h>

#include "text/string_view.hpp"
#include "update_policy.hpp"

namespace nova::pkg {

enum class TechnicalEvidenceStatus : uint8_t {
    Verified = 0,
    Failed,
    BlockedMissingEnv,
    NotRun,
};

enum class ChannelReviewStatus : uint8_t {
    Approved = 0,
    PendingManualReview,
    BlockedMissingLicense,
    BlockedMissingSigning,
    Uncertified,
};

enum class ReleaseVerdict : uint8_t {
    Approved = 0,
    Uncertified,
    Blocked,
};

inline constexpr uint32_t kBlockNone = 0;
inline constexpr uint32_t kBlockTechnicalFailed = 1u << 0;
inline constexpr uint32_t kBlockMissingDeviceEvidence = 1u << 1;
inline constexpr uint32_t kBlockMissingLicense = 1u << 2;
inline constexpr uint32_t kBlockMissingSigning = 1u << 3;
inline constexpr uint32_t kBlockChannelNotApproved = 1u << 4;
inline constexpr uint32_t kBlockMockSdkPresent = 1u << 5;
inline constexpr uint32_t kBlockDevToolLeaked = 1u << 6;
inline constexpr uint32_t kBlockReproducibilityUnverified = 1u << 7;

// Separates technical build/test evidence from channel/store review status (REL-04).
struct TargetReleaseRecord {
    PlatformTarget target = PlatformTarget::Web;
    FeatureProfileId profile = FeatureProfileId::Release2DWebStatic;
    StringView targetName{};
    TechnicalEvidenceStatus technicalStatus = TechnicalEvidenceStatus::NotRun;
    TechnicalEvidenceStatus physicalDeviceStatus = TechnicalEvidenceStatus::BlockedMissingEnv;
    ChannelReviewStatus channelReviewStatus = ChannelReviewStatus::PendingManualReview;
    bool licensesComplete = false;
    bool signingComplete = false;
    bool hasMockSdk = false;
    bool devToolsStripped = false;
    bool reproducibleBuildVerified = false;
};

struct ReleaseGateResult {
    ReleaseVerdict verdict = ReleaseVerdict::Blocked;
    uint32_t blockFlags = kBlockNone;
    bool canMarkApproved = false;
};

// Evaluates per-target release readiness. Missing license, missing channel approval,
// missing signing/device evidence, leaked dev tools, or present Mock SDK NEVER mark approved.
[[nodiscard]] ReleaseGateResult EvaluateReleaseGate(const TargetReleaseRecord& record) noexcept;

[[nodiscard]] const char* ReleaseVerdictName(ReleaseVerdict verdict) noexcept;

// ---------------------------------------------------------------------------
// C25 Formal SDK Version / Channel Compatibility Negotiation & Consumer Audit
// ---------------------------------------------------------------------------

struct SemVer {
    uint32_t major = 0;
    uint32_t minor = 0;
    uint32_t patch = 0;
};

[[nodiscard]] constexpr bool IsValidSemVer(SemVer version) noexcept {
    return version.major != 0u || version.minor != 0u || version.patch != 0u;
}

[[nodiscard]] constexpr int32_t CompareSemVer(SemVer lhs, SemVer rhs) noexcept {
    if (lhs.major != rhs.major) {
        return lhs.major < rhs.major ? -1 : 1;
    }
    if (lhs.minor != rhs.minor) {
        return lhs.minor < rhs.minor ? -1 : 1;
    }
    if (lhs.patch != rhs.patch) {
        return lhs.patch < rhs.patch ? -1 : 1;
    }
    return 0;
}

// Strict zero-STL parser for canonical "MAJOR.MINOR.PATCH" ASCII strings.
[[nodiscard]] bool ParseSemVer(StringView text, SemVer& outVersion) noexcept;

struct SemVerRange {
    SemVer minInclusive{};
    SemVer maxExclusive{};
    bool hasMaxExclusive = false;
};

[[nodiscard]] constexpr bool IsValidSemVerRange(const SemVerRange& range) noexcept {
    if (!IsValidSemVer(range.minInclusive)) {
        return false;
    }
    if (range.hasMaxExclusive) {
        if (!IsValidSemVer(range.maxExclusive)) {
            return false;
        }
        return CompareSemVer(range.minInclusive, range.maxExclusive) < 0;
    }
    return true;
}

[[nodiscard]] constexpr bool IsSemVerInRange(SemVer version, const SemVerRange& range) noexcept {
    if (!IsValidSemVer(version) || !IsValidSemVerRange(range)) {
        return false;
    }
    if (CompareSemVer(version, range.minInclusive) < 0) {
        return false;
    }
    if (range.hasMaxExclusive && CompareSemVer(version, range.maxExclusive) >= 0) {
        return false;
    }
    return true;
}

enum class SdkReleaseChannel : uint8_t {
    Unknown = 0,
    Stable = 1,
    Candidate = 2,
    Preview = 3,
    Lts = 4,
    Deprecated = 5,
};

inline constexpr uint32_t kSdkChannelNone = 0u;
inline constexpr uint32_t kSdkChannelStable = 1u << 0;
inline constexpr uint32_t kSdkChannelCandidate = 1u << 1;
inline constexpr uint32_t kSdkChannelPreview = 1u << 2;
inline constexpr uint32_t kSdkChannelLts = 1u << 3;
inline constexpr uint32_t kSdkChannelDefaultAllowed = kSdkChannelStable | kSdkChannelLts | kSdkChannelCandidate;

[[nodiscard]] constexpr uint32_t SdkReleaseChannelBit(SdkReleaseChannel channel) noexcept {
    switch (channel) {
        case SdkReleaseChannel::Stable: return kSdkChannelStable;
        case SdkReleaseChannel::Candidate: return kSdkChannelCandidate;
        case SdkReleaseChannel::Preview: return kSdkChannelPreview;
        case SdkReleaseChannel::Lts: return kSdkChannelLts;
        case SdkReleaseChannel::Unknown:
        case SdkReleaseChannel::Deprecated:
            return kSdkChannelNone;
    }
    return kSdkChannelNone;
}

[[nodiscard]] SdkReleaseChannel ParseSdkReleaseChannel(StringView channelName) noexcept;
[[nodiscard]] const char* SdkReleaseChannelName(SdkReleaseChannel channel) noexcept;

enum class CompatibilityClassification : uint8_t {
    Compatible = 0,
    MigrationRequired = 1,
    BreakingUpgrade = 2,
    UnsupportedChannel = 3,
};

[[nodiscard]] const char* CompatibilityClassificationName(CompatibilityClassification classification) noexcept;

inline constexpr uint32_t kCompatFlagNone = 0u;
inline constexpr uint32_t kCompatFlagInvalidVersion = 1u << 0;
inline constexpr uint32_t kCompatFlagUnsupportedChannel = 1u << 1;
inline constexpr uint32_t kCompatFlagMajorMismatch = 1u << 2;
inline constexpr uint32_t kCompatFlagAbiEpochMismatch = 1u << 3;
inline constexpr uint32_t kCompatFlagSchemaEpochMismatch = 1u << 4;
inline constexpr uint32_t kCompatFlagConsumerNewerThanSdk = 1u << 5;
inline constexpr uint32_t kCompatFlagRuntimeTooOld = 1u << 6;
inline constexpr uint32_t kCompatFlagEngineTooOld = 1u << 7;
inline constexpr uint32_t kCompatFlagMinorMigrationNeeded = 1u << 8;
inline constexpr uint32_t kCompatFlagSchemaMigrationNeeded = 1u << 9;
inline constexpr uint32_t kCompatFlagAbiMigrationNeeded = 1u << 10;
inline constexpr uint32_t kCompatFlagChannelDeprecated = 1u << 11;

struct SdkCompatibilityPolicy {
    SemVer sdkVersion{};
    SemVer minSupportedEngineVersion{};
    uint32_t abiEpoch = 1;
    uint32_t minSupportedAbiEpoch = 1;
    uint32_t schemaVersion = 1;
    uint32_t minSupportedSchemaVersion = 1;
    uint32_t minSupportedRuntimeVersion = 1;
    SdkReleaseChannel channel = SdkReleaseChannel::Stable;
    uint32_t allowedChannelMask = kSdkChannelDefaultAllowed;
    bool requireMigrationOnMinorJump = true;
};

struct ConsumerSdkRequest {
    SemVer targetSdkVersion{};
    SemVer engineVersion{};
    uint32_t abiEpoch = 1;
    uint32_t schemaVersion = 1;
    uint32_t runtimeVersion = 1;
    SdkReleaseChannel channel = SdkReleaseChannel::Stable;
};

struct SdkCompatibilityResult {
    CompatibilityClassification classification = CompatibilityClassification::BreakingUpgrade;
    uint32_t flags = kCompatFlagNone;
    bool canLoadWithoutMigration = false;
    bool requiresMigration = false;
};

// Negotiates compatibility between an installed NovaEngine SDK policy and an external consumer request.
[[nodiscard]] SdkCompatibilityResult NegotiateSdkCompatibility(
    const SdkCompatibilityPolicy& policy,
    const ConsumerSdkRequest& request) noexcept;

// SDK target platform bitmask (ADR-0024 four formal platforms + auxiliary targets).
// Retired wire IDs (PlatformTarget::OHOS = 5, MinigameWx = 7, MinigameTt = 8) always map to kSdkPlatformNone.
inline constexpr uint32_t kSdkPlatformNone = 0u;
inline constexpr uint32_t kSdkPlatformWeb = 1u << 0;
inline constexpr uint32_t kSdkPlatformWindows = 1u << 1;
inline constexpr uint32_t kSdkPlatformAndroid = 1u << 2;
inline constexpr uint32_t kSdkPlatformIOS = 1u << 3;
inline constexpr uint32_t kSdkPlatformMacOS = 1u << 4;
inline constexpr uint32_t kSdkPlatformHeadless = 1u << 5;
inline constexpr uint32_t kSdkPlatformFormalFourMask =
    kSdkPlatformWeb | kSdkPlatformWindows | kSdkPlatformAndroid | kSdkPlatformIOS;
inline constexpr uint32_t kSdkPlatformAllSupportedMask =
    kSdkPlatformFormalFourMask | kSdkPlatformMacOS | kSdkPlatformHeadless;

[[nodiscard]] constexpr uint32_t PlatformTargetToSdkBit(PlatformTarget target) noexcept {
    switch (target) {
        case PlatformTarget::Web: return kSdkPlatformWeb;
        case PlatformTarget::Windows: return kSdkPlatformWindows;
        case PlatformTarget::Android: return kSdkPlatformAndroid;
        case PlatformTarget::IOS: return kSdkPlatformIOS;
        case PlatformTarget::MacOS: return kSdkPlatformMacOS;
        case PlatformTarget::Headless: return kSdkPlatformHeadless;
        case PlatformTarget::OHOS:
        case PlatformTarget::MinigameWx:
        case PlatformTarget::MinigameTt:
            return kSdkPlatformNone;
    }
    return kSdkPlatformNone;
}

enum class ConsumerManifestError : uint8_t {
    None = 0,
    InvalidPackageId,
    InvalidSdkVersionRange,
    SdkVersionOutOfRange,
    UnsupportedChannel,
    AbiEpochMismatch,
    SchemaVersionUnsupported,
    UnsupportedPlatformRequested,
    MissingRequiredPlatforms,
    MissingContentDigest,
    MissingHeaderDigest,
    MissingTemplateDigest,
};

inline constexpr uint32_t kConsumerErrNone = 0u;
inline constexpr uint32_t kConsumerErrInvalidPackageId = 1u << 0;
inline constexpr uint32_t kConsumerErrInvalidSdkRange = 1u << 1;
inline constexpr uint32_t kConsumerErrSdkOutOfRange = 1u << 2;
inline constexpr uint32_t kConsumerErrUnsupportedChannel = 1u << 3;
inline constexpr uint32_t kConsumerErrAbiEpochMismatch = 1u << 4;
inline constexpr uint32_t kConsumerErrSchemaUnsupported = 1u << 5;
inline constexpr uint32_t kConsumerErrUnsupportedPlatforms = 1u << 6;
inline constexpr uint32_t kConsumerErrMissingPlatforms = 1u << 7;
inline constexpr uint32_t kConsumerErrMissingContentDigest = 1u << 8;
inline constexpr uint32_t kConsumerErrMissingHeaderDigest = 1u << 9;
inline constexpr uint32_t kConsumerErrMissingTemplateDigest = 1u << 10;

struct ExternalConsumerManifest {
    StringView packageId{};
    StringView consumerVersion{};
    SemVerRange supportedSdkRange{};
    uint32_t abiEpoch = 1;
    uint32_t schemaVersion = 1;
    SdkReleaseChannel channel = SdkReleaseChannel::Stable;
    uint32_t declaredPlatformMask = kSdkPlatformNone;
    PlatformTarget primaryTarget = PlatformTarget::Web;
    Digest32 contentDigest{};
    Digest32 publicHeadersDigest{};
    Digest32 templatesDigest{};
    bool requireHeaderAndTemplateDigests = false;
};

struct ConsumerManifestRequirements {
    SemVer installedSdkVersion{};
    uint32_t sdkAbiEpoch = 1;
    uint32_t minSupportedSchemaVersion = 1;
    uint32_t maxSupportedSchemaVersion = 1;
    uint32_t allowedChannelMask = kSdkChannelDefaultAllowed;
    uint32_t requiredPlatformMask = kSdkPlatformWeb;
    uint32_t supportedPlatformMask = kSdkPlatformFormalFourMask | kSdkPlatformHeadless;
};

struct ConsumerManifestVerificationResult {
    bool valid = false;
    ConsumerManifestError primaryError = ConsumerManifestError::None;
    uint32_t errorFlags = kConsumerErrNone;
    uint32_t missingPlatformMask = kSdkPlatformNone;
    uint32_t unsupportedPlatformMask = kSdkPlatformNone;
};

// Verifies an external consumer package manifest against installed SDK requirements:
// validates package identity, SDK version range, release channel, ABI/schema epochs,
// required/supported platform targets (rejecting retired OHOS/minigame targets), and content digest presence.
[[nodiscard]] ConsumerManifestVerificationResult VerifyExternalConsumerManifest(
    const ExternalConsumerManifest& manifest,
    const ConsumerManifestRequirements& requirements) noexcept;

[[nodiscard]] const char* ConsumerManifestErrorName(ConsumerManifestError error) noexcept;

} // namespace nova::pkg

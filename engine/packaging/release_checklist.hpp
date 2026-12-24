#pragma once

#include <stddef.h>
#include <stdint.h>
#include <type_traits>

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
inline constexpr uint32_t kBlockAllKnownMask =
    kBlockTechnicalFailed | kBlockMissingDeviceEvidence | kBlockMissingLicense | kBlockMissingSigning |
    kBlockChannelNotApproved | kBlockMockSdkPresent | kBlockDevToolLeaked | kBlockReproducibilityUnverified;
inline constexpr uint32_t kBlockHardMask =
    kBlockTechnicalFailed | kBlockMissingLicense | kBlockMockSdkPresent | kBlockDevToolLeaked;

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
inline constexpr uint32_t kSdkChannelAllKnown =
    kSdkChannelStable | kSdkChannelCandidate | kSdkChannelPreview | kSdkChannelLts;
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
inline constexpr uint32_t kCompatFlagAllKnown =
    kCompatFlagInvalidVersion | kCompatFlagUnsupportedChannel | kCompatFlagMajorMismatch |
    kCompatFlagAbiEpochMismatch | kCompatFlagSchemaEpochMismatch | kCompatFlagConsumerNewerThanSdk |
    kCompatFlagRuntimeTooOld | kCompatFlagEngineTooOld | kCompatFlagMinorMigrationNeeded |
    kCompatFlagSchemaMigrationNeeded | kCompatFlagAbiMigrationNeeded | kCompatFlagChannelDeprecated;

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
inline constexpr uint32_t kConsumerErrAllKnown =
    kConsumerErrInvalidPackageId | kConsumerErrInvalidSdkRange | kConsumerErrSdkOutOfRange |
    kConsumerErrUnsupportedChannel | kConsumerErrAbiEpochMismatch | kConsumerErrSchemaUnsupported |
    kConsumerErrUnsupportedPlatforms | kConsumerErrMissingPlatforms | kConsumerErrMissingContentDigest |
    kConsumerErrMissingHeaderDigest | kConsumerErrMissingTemplateDigest;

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

// Pure constexpr enum, channel, platform-mask, and policy/requirements validators (zero STL, zero ABI impact).
[[nodiscard]] constexpr bool IsValidTechnicalEvidenceStatus(TechnicalEvidenceStatus status) noexcept {
    switch (status) {
        case TechnicalEvidenceStatus::Verified:
        case TechnicalEvidenceStatus::Failed:
        case TechnicalEvidenceStatus::BlockedMissingEnv:
        case TechnicalEvidenceStatus::NotRun:
            return true;
    }
    return false;
}

[[nodiscard]] constexpr bool IsValidChannelReviewStatus(ChannelReviewStatus status) noexcept {
    switch (status) {
        case ChannelReviewStatus::Approved:
        case ChannelReviewStatus::PendingManualReview:
        case ChannelReviewStatus::BlockedMissingLicense:
        case ChannelReviewStatus::BlockedMissingSigning:
        case ChannelReviewStatus::Uncertified:
            return true;
    }
    return false;
}

[[nodiscard]] constexpr bool IsValidReleaseVerdict(ReleaseVerdict verdict) noexcept {
    switch (verdict) {
        case ReleaseVerdict::Approved:
        case ReleaseVerdict::Uncertified:
        case ReleaseVerdict::Blocked:
            return true;
    }
    return false;
}

[[nodiscard]] constexpr bool IsValidSdkReleaseChannel(SdkReleaseChannel channel) noexcept {
    switch (channel) {
        case SdkReleaseChannel::Unknown:
        case SdkReleaseChannel::Stable:
        case SdkReleaseChannel::Candidate:
        case SdkReleaseChannel::Preview:
        case SdkReleaseChannel::Lts:
        case SdkReleaseChannel::Deprecated:
            return true;
    }
    return false;
}

[[nodiscard]] constexpr bool IsAllowedSdkReleaseChannel(
    SdkReleaseChannel channel,
    uint32_t allowedChannelMask = kSdkChannelDefaultAllowed) noexcept {
    const uint32_t bit = SdkReleaseChannelBit(channel);
    return bit != kSdkChannelNone && (bit & (allowedChannelMask & kSdkChannelAllKnown)) != 0u;
}

[[nodiscard]] constexpr bool IsValidCompatibilityClassification(CompatibilityClassification classification) noexcept {
    switch (classification) {
        case CompatibilityClassification::Compatible:
        case CompatibilityClassification::MigrationRequired:
        case CompatibilityClassification::BreakingUpgrade:
        case CompatibilityClassification::UnsupportedChannel:
            return true;
    }
    return false;
}

[[nodiscard]] constexpr bool IsValidConsumerManifestError(ConsumerManifestError error) noexcept {
    return static_cast<uint8_t>(error) <= static_cast<uint8_t>(ConsumerManifestError::MissingTemplateDigest);
}

[[nodiscard]] constexpr bool IsValidSdkPlatformMask(uint32_t mask) noexcept {
    return (mask & ~kSdkPlatformAllSupportedMask) == 0u;
}

[[nodiscard]] constexpr bool HasValidSdkCompatibilityPolicyEpochs(const SdkCompatibilityPolicy& policy) noexcept {
    return IsValidSemVer(policy.sdkVersion) &&
           IsValidSemVer(policy.minSupportedEngineVersion) &&
           policy.abiEpoch != 0u &&
           policy.minSupportedAbiEpoch != 0u &&
           policy.minSupportedAbiEpoch <= policy.abiEpoch &&
           policy.schemaVersion != 0u &&
           policy.minSupportedSchemaVersion != 0u &&
           policy.minSupportedSchemaVersion <= policy.schemaVersion &&
           policy.minSupportedRuntimeVersion != 0u &&
           SdkReleaseChannelBit(policy.channel) != kSdkChannelNone &&
           (policy.allowedChannelMask & kSdkChannelAllKnown) != 0u;
}

[[nodiscard]] constexpr bool HasValidConsumerManifestRequirements(
    const ConsumerManifestRequirements& requirements) noexcept {
    const uint32_t allowedPlatforms = requirements.supportedPlatformMask & kSdkPlatformAllSupportedMask;
    return IsValidSemVer(requirements.installedSdkVersion) &&
           requirements.sdkAbiEpoch != 0u &&
           requirements.minSupportedSchemaVersion != 0u &&
           requirements.maxSupportedSchemaVersion != 0u &&
           requirements.minSupportedSchemaVersion <= requirements.maxSupportedSchemaVersion &&
           (requirements.allowedChannelMask & kSdkChannelAllKnown) != 0u &&
           allowedPlatforms != kSdkPlatformNone &&
           IsValidSdkPlatformMask(requirements.supportedPlatformMask) &&
           IsValidSdkPlatformMask(requirements.requiredPlatformMask) &&
           (requirements.requiredPlatformMask & ~allowedPlatforms) == 0u;
}

// Layout, enum wire stability, bitmask, and version/range boundary static_asserts.
static_assert(sizeof(TechnicalEvidenceStatus) == 1u &&
                  static_cast<uint8_t>(TechnicalEvidenceStatus::Verified) == 0u &&
                  static_cast<uint8_t>(TechnicalEvidenceStatus::NotRun) == 3u,
              "TechnicalEvidenceStatus wire values must remain stable");
static_assert(sizeof(ChannelReviewStatus) == 1u &&
                  static_cast<uint8_t>(ChannelReviewStatus::Approved) == 0u &&
                  static_cast<uint8_t>(ChannelReviewStatus::Uncertified) == 4u,
              "ChannelReviewStatus wire values must remain stable");
static_assert(sizeof(ReleaseVerdict) == 1u &&
                  static_cast<uint8_t>(ReleaseVerdict::Approved) == 0u &&
                  static_cast<uint8_t>(ReleaseVerdict::Uncertified) == 1u &&
                  static_cast<uint8_t>(ReleaseVerdict::Blocked) == 2u,
              "ReleaseVerdict wire values must remain stable");
static_assert(sizeof(SdkReleaseChannel) == 1u &&
                  static_cast<uint8_t>(SdkReleaseChannel::Unknown) == 0u &&
                  static_cast<uint8_t>(SdkReleaseChannel::Stable) == 1u &&
                  static_cast<uint8_t>(SdkReleaseChannel::Candidate) == 2u &&
                  static_cast<uint8_t>(SdkReleaseChannel::Preview) == 3u &&
                  static_cast<uint8_t>(SdkReleaseChannel::Lts) == 4u &&
                  static_cast<uint8_t>(SdkReleaseChannel::Deprecated) == 5u,
              "SdkReleaseChannel wire values must remain stable");
static_assert(sizeof(CompatibilityClassification) == 1u &&
                  static_cast<uint8_t>(CompatibilityClassification::Compatible) == 0u &&
                  static_cast<uint8_t>(CompatibilityClassification::MigrationRequired) == 1u &&
                  static_cast<uint8_t>(CompatibilityClassification::BreakingUpgrade) == 2u &&
                  static_cast<uint8_t>(CompatibilityClassification::UnsupportedChannel) == 3u,
              "CompatibilityClassification wire values must remain stable");
static_assert(sizeof(ConsumerManifestError) == 1u &&
                  static_cast<uint8_t>(ConsumerManifestError::None) == 0u &&
                  static_cast<uint8_t>(ConsumerManifestError::MissingTemplateDigest) == 11u,
              "ConsumerManifestError wire values must remain stable");

static_assert(kBlockAllKnownMask == 0xffu && (kBlockHardMask & ~kBlockAllKnownMask) == 0u,
              "Release gate block flags must form a contiguous 8-bit mask");
static_assert(kSdkChannelAllKnown == 0x0fu &&
                  (kSdkChannelDefaultAllowed & ~kSdkChannelAllKnown) == 0u &&
                  (kSdkChannelDefaultAllowed & kSdkChannelPreview) == 0u,
              "Default allowed SDK channels must exclude preview and stay within known bits");
static_assert(kCompatFlagAllKnown == 0x0fffu, "Compatibility flags must form a contiguous 12-bit mask");
static_assert(kSdkPlatformFormalFourMask == 0x0fu &&
                  kSdkPlatformAllSupportedMask == 0x3fu &&
                  (kSdkPlatformFormalFourMask & ~kSdkPlatformAllSupportedMask) == 0u,
              "SDK platform masks must cover the 4 formal and 2 auxiliary targets");
static_assert(kConsumerErrAllKnown == 0x07ffu, "Consumer manifest error flags must form a contiguous 11-bit mask");

static_assert(sizeof(SemVer) == 12u && alignof(SemVer) == 4u &&
                  offsetof(SemVer, major) == 0u &&
                  offsetof(SemVer, minor) == 4u &&
                  offsetof(SemVer, patch) == 8u,
              "SemVer binary layout must remain three contiguous uint32_t fields");
static_assert(std::is_standard_layout_v<SemVer> && std::is_trivially_copyable_v<SemVer> &&
                  std::is_standard_layout_v<SemVerRange> && std::is_trivially_copyable_v<SemVerRange>,
              "SemVer and SemVerRange must remain standard-layout and trivially copyable");
static_assert(std::is_standard_layout_v<TargetReleaseRecord> && std::is_trivially_copyable_v<TargetReleaseRecord> &&
                  std::is_standard_layout_v<ReleaseGateResult> && std::is_trivially_copyable_v<ReleaseGateResult>,
              "Release gate structs must remain standard-layout and trivially copyable");
static_assert(std::is_standard_layout_v<SdkCompatibilityPolicy> &&
                  std::is_trivially_copyable_v<SdkCompatibilityPolicy> &&
                  std::is_standard_layout_v<ConsumerSdkRequest> &&
                  std::is_trivially_copyable_v<ConsumerSdkRequest> &&
                  std::is_standard_layout_v<SdkCompatibilityResult> &&
                  std::is_trivially_copyable_v<SdkCompatibilityResult>,
              "SDK compatibility negotiation structs must remain standard-layout and trivially copyable");
static_assert(std::is_standard_layout_v<ExternalConsumerManifest> &&
                  std::is_trivially_copyable_v<ExternalConsumerManifest> &&
                  std::is_standard_layout_v<ConsumerManifestRequirements> &&
                  std::is_trivially_copyable_v<ConsumerManifestRequirements> &&
                  std::is_standard_layout_v<ConsumerManifestVerificationResult> &&
                  std::is_trivially_copyable_v<ConsumerManifestVerificationResult>,
              "External consumer manifest structs must remain standard-layout and trivially copyable");

static_assert(!IsValidSemVer(SemVer{0u, 0u, 0u}) &&
                  IsValidSemVer(SemVer{0u, 0u, 1u}) &&
                  IsValidSemVer(SemVer{UINT32_MAX, UINT32_MAX, UINT32_MAX}),
              "SemVer validity must reject 0.0.0 and accept non-zero versions");
static_assert(CompareSemVer(SemVer{0u, 1u, 0u}, SemVer{0u, 1u, 0u}) == 0 &&
                  CompareSemVer(SemVer{0u, 1u, 0u}, SemVer{0u, 1u, 1u}) < 0 &&
                  CompareSemVer(SemVer{1u, 0u, 0u}, SemVer{0u, 99u, 99u}) > 0,
              "SemVer comparison ordering must be total and strict");
static_assert(IsValidSemVerRange(SemVerRange{SemVer{0u, 1u, 0u}, SemVer{}, false}) &&
                  IsValidSemVerRange(SemVerRange{SemVer{0u, 1u, 0u}, SemVer{0u, 2u, 0u}, true}) &&
                  !IsValidSemVerRange(SemVerRange{SemVer{0u, 0u, 0u}, SemVer{0u, 2u, 0u}, true}) &&
                  !IsValidSemVerRange(SemVerRange{SemVer{0u, 2u, 0u}, SemVer{0u, 2u, 0u}, true}) &&
                  !IsValidSemVerRange(SemVerRange{SemVer{0u, 3u, 0u}, SemVer{0u, 2u, 0u}, true}),
              "SemVerRange validator must enforce non-zero bounds and min < maxExclusive");
static_assert(IsSemVerInRange(SemVer{0u, 1u, 0u}, SemVerRange{SemVer{0u, 1u, 0u}, SemVer{0u, 2u, 0u}, true}) &&
                  !IsSemVerInRange(SemVer{0u, 2u, 0u}, SemVerRange{SemVer{0u, 1u, 0u}, SemVer{0u, 2u, 0u}, true}) &&
                  !IsSemVerInRange(SemVer{0u, 0u, 9u}, SemVerRange{SemVer{0u, 1u, 0u}, SemVer{0u, 2u, 0u}, true}),
              "SemVerRange membership must be half-open [minInclusive, maxExclusive)");
static_assert(IsAllowedSdkReleaseChannel(SdkReleaseChannel::Stable) &&
                  IsAllowedSdkReleaseChannel(SdkReleaseChannel::Lts) &&
                  !IsAllowedSdkReleaseChannel(SdkReleaseChannel::Preview) &&
                  !IsAllowedSdkReleaseChannel(SdkReleaseChannel::Deprecated) &&
                  !IsAllowedSdkReleaseChannel(SdkReleaseChannel::Unknown),
              "Default SDK channel allowlist must reject preview, deprecated, and unknown channels");
static_assert(PlatformTargetToSdkBit(PlatformTarget::Web) == kSdkPlatformWeb &&
                  PlatformTargetToSdkBit(PlatformTarget::Windows) == kSdkPlatformWindows &&
                  PlatformTargetToSdkBit(PlatformTarget::Android) == kSdkPlatformAndroid &&
                  PlatformTargetToSdkBit(PlatformTarget::IOS) == kSdkPlatformIOS &&
                  PlatformTargetToSdkBit(PlatformTarget::OHOS) == kSdkPlatformNone &&
                  PlatformTargetToSdkBit(PlatformTarget::MinigameWx) == kSdkPlatformNone &&
                  PlatformTargetToSdkBit(PlatformTarget::MinigameTt) == kSdkPlatformNone &&
                  PlatformTargetToSdkBit(static_cast<PlatformTarget>(2u)) == kSdkPlatformNone,
              "PlatformTargetToSdkBit must reject retired and unknown wire IDs");
static_assert(HasValidSdkCompatibilityPolicyEpochs(
                  SdkCompatibilityPolicy{SemVer{0u, 1u, 0u}, SemVer{0u, 1u, 0u}, 1u, 1u, 1u, 1u, 1u,
                                         SdkReleaseChannel::Stable, kSdkChannelDefaultAllowed, true}) &&
                  !HasValidSdkCompatibilityPolicyEpochs(
                      SdkCompatibilityPolicy{SemVer{0u, 1u, 0u}, SemVer{0u, 1u, 0u}, 1u, 2u, 1u, 1u, 1u,
                                             SdkReleaseChannel::Stable, kSdkChannelDefaultAllowed, true}),
              "SdkCompatibilityPolicy epoch validator must reject inverted min/max epochs");
static_assert(HasValidConsumerManifestRequirements(
                  ConsumerManifestRequirements{SemVer{0u, 1u, 0u}, 1u, 1u, 1u, kSdkChannelDefaultAllowed,
                                               kSdkPlatformWeb, kSdkPlatformFormalFourMask}) &&
                  !HasValidConsumerManifestRequirements(
                      ConsumerManifestRequirements{SemVer{0u, 1u, 0u}, 1u, 2u, 1u, kSdkChannelDefaultAllowed,
                                                   kSdkPlatformWeb, kSdkPlatformFormalFourMask}) &&
                  !HasValidConsumerManifestRequirements(
                      ConsumerManifestRequirements{SemVer{0u, 1u, 0u}, 1u, 1u, 1u, kSdkChannelDefaultAllowed,
                                                   kSdkPlatformMacOS, kSdkPlatformFormalFourMask}),
              "ConsumerManifestRequirements validator must reject inverted schema bounds or unsupported required targets");

} // namespace nova::pkg

#pragma once

#include <stddef.h>
#include <stdint.h>
#include <type_traits>

#include "crypto_verify.hpp"
#include "sequence/span.hpp"
#include "text/string_view.hpp"

namespace nova::pkg {

enum class FeatureProfileId : uint8_t {
    DevDesktop = 0,
    Release2DWebStatic = 1,
    Release2DWebSource = 2,
    Experiment2DSerialized = 3,
    Release2DMobile = 4,
    OfflineHeadless = 5,
};

// Keep existing wire IDs stable: retired/unsupported targets (Windows player distribution
// packages pending rebuild, OHOS, MinigameWx, MinigameTt) retain their numeric values without
// recycling to avoid ABI/wire collisions, and are explicitly rejected at policy boundaries.
enum class PlatformTarget : uint8_t {
    Windows = 0,    // Pending rebuild in builder/distribution policy; wire ID reserved.
    MacOS = 1,
    Android = 3,    // Keep existing wire IDs stable.
    IOS = 4,
    OHOS = 5,       // Removed from current scope (ADR-0024/0027); wire ID reserved, always rejected.
    Web = 6,
    MinigameWx = 7, // Retired under ADR-0020; wire ID reserved, always rejected.
    MinigameTt = 8, // Retired under ADR-0020; wire ID reserved, always rejected.
    Headless = 9,
};

[[nodiscard]] constexpr bool IsValidFeatureProfileId(FeatureProfileId profile) noexcept {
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

[[nodiscard]] constexpr bool IsKnownPlatformTarget(PlatformTarget platform) noexcept {
    switch (platform) {
        case PlatformTarget::Windows:
        case PlatformTarget::MacOS:
        case PlatformTarget::Android:
        case PlatformTarget::IOS:
        case PlatformTarget::OHOS:
        case PlatformTarget::Web:
        case PlatformTarget::MinigameWx:
        case PlatformTarget::MinigameTt:
        case PlatformTarget::Headless:
            return true;
    }
    return false;
}

[[nodiscard]] constexpr bool IsRetiredPlatformTarget(PlatformTarget platform) noexcept {
    switch (platform) {
        case PlatformTarget::OHOS:
        case PlatformTarget::MinigameWx:
        case PlatformTarget::MinigameTt:
            return true;
        case PlatformTarget::Windows:
        case PlatformTarget::MacOS:
        case PlatformTarget::Android:
        case PlatformTarget::IOS:
        case PlatformTarget::Web:
        case PlatformTarget::Headless:
            return false;
    }
    return false;
}

// Returns true if the platform target is an active distribution/verification target in current code.
// Retired/unsupported targets (Windows player packages pending rebuild, OHOS, MinigameWx, MinigameTt)
// and unknown IDs return false.
[[nodiscard]] constexpr bool IsSupportedDistributionPlatform(PlatformTarget platform) noexcept {
    switch (platform) {
        case PlatformTarget::MacOS:
        case PlatformTarget::Android:
        case PlatformTarget::IOS:
        case PlatformTarget::Web:
        case PlatformTarget::Headless:
            return true;
        case PlatformTarget::Windows:
        case PlatformTarget::OHOS:
        case PlatformTarget::MinigameWx:
        case PlatformTarget::MinigameTt:
            return false;
    }
    return false;
}

// Bitmask of program representations accepted by a shell / policy.
inline constexpr uint32_t kRepDataOnly = 1u << 0;
inline constexpr uint32_t kRepStaticAotOnly = 1u << 1;
inline constexpr uint32_t kRepSourceScript = 1u << 2;
inline constexpr uint32_t kRepSerializedProgram = 1u << 3;
inline constexpr uint32_t kRepWasmModule = 1u << 4;
inline constexpr uint32_t kRepNativeDynamicLib = 1u << 5;
inline constexpr uint32_t kRepAllKnownMask =
    kRepDataOnly | kRepStaticAotOnly | kRepSourceScript | kRepSerializedProgram | kRepWasmModule | kRepNativeDynamicLib;
inline constexpr uint32_t kRepRemoteLogicMask = kRepSourceScript | kRepSerializedProgram | kRepWasmModule;

[[nodiscard]] constexpr bool IsValidRepresentationMask(uint32_t mask) noexcept {
    return (mask & ~kRepAllKnownMask) == 0u;
}

[[nodiscard]] constexpr bool IsSingleRepresentationBit(uint32_t mask) noexcept {
    return mask != 0u && (mask & (mask - 1u)) == 0u && IsValidRepresentationMask(mask);
}

enum class UpdateKind : uint8_t {
    DataContent = 0,
    ExecutableLogic,
};

enum class ExecutableMagicKind : uint8_t {
    None = 0,
    PeExecutable,
    ElfBinary,
    MachOBinary,
    WasmModule,
    ScriptShebang,
    NovaBytecode,
    DaScriptSource,
};

enum class VerifyRejectionReason : uint8_t {
    None = 0,
    InvalidArgument,
    UnknownKey,
    KeyRevoked,
    InvalidSignature,
    RevokedContent,
    GameIdMismatch,
    ChannelMismatch,
    PlatformMismatch,
    AbiMismatch,
    EngineAbiMismatch,
    SchemaHashMismatch,
    FeatureHashMismatch,
    MinRuntimeUnsatisfied,
    SecurityVersionDowngrade,
    RemoteLogicDisallowed,
    UnsupportedRepresentation,
    SpoofedExecutableExtension,
    EmptyPayloadList,
    PayloadCountMismatch,
    PayloadSizeMismatch,
    PayloadChecksumMismatch,
    UnsupportedPlatform,
};

struct ShellCapabilities {
    StringView gameId{};
    StringView channel{};
    PlatformTarget platform = PlatformTarget::Web;
    StringView abi{};
    uint32_t engineAbiVersion = 1;
    uint32_t runtimeVersion = 1;
    FeatureProfileId featureProfile = FeatureProfileId::Release2DWebStatic;
    uint32_t allowedRepresentationsMask = kRepDataOnly | kRepStaticAotOnly;
    bool allowRemoteLogicUpdate = false;
    uint32_t minSecurityVersion = 1;
    uint64_t schemaHash = 0;
    uint64_t featureHash = 0;
};

struct UpdatePayloadItem {
    StringView path{};
    UpdateKind declaredKind = UpdateKind::DataContent;
    uint32_t representationBit = kRepDataOnly;
    uint64_t sizeBytes = 0;
    Digest32 sha256{};
};

struct UpdatePayloadData {
    Span<const uint8_t> bytes{};
};

inline constexpr size_t kMaxManifestItems = 16;

struct UpdateManifest {
    StringView gameId{};
    StringView channel{};
    PlatformTarget platform = PlatformTarget::Web;
    StringView abi{};
    uint32_t engineAbiVersion = 1;
    uint32_t minRuntimeVersion = 1;
    uint64_t schemaHash = 0;
    uint64_t featureHash = 0;
    uint32_t contentVersion = 1;
    uint32_t securityVersion = 1;
    uint32_t minSecurityVersionFloor = 1;
    UpdateKind updateKind = UpdateKind::DataContent;
    uint32_t requiredRepresentationBit = kRepDataOnly;
    Digest32 shellDigest{};
    Digest32 logicContentDigest{};
    Digest32 derivedDigest{};
    uint32_t keyId = 0;
    Signature64 signature{};
    UpdatePayloadItem items[kMaxManifestItems]{};
    size_t itemCount = 0;
};

struct UpdateVerificationReport {
    bool accepted = false;
    VerifyRejectionReason reason = VerifyRejectionReason::None;
    size_t failingItemIndex = static_cast<size_t>(-1);
    ExecutableMagicKind detectedMagic = ExecutableMagicKind::None;
    uint32_t effectiveMinSecurityVersion = 0;
};

// Returns the default representation mask permitted for a (profile, platform) pair.
[[nodiscard]] uint32_t DefaultAllowedRepresentations(FeatureProfileId profile, PlatformTarget platform) noexcept;

// Sniffs payload bytes for executable / script magic even when disguised under a data extension.
[[nodiscard]] ExecutableMagicKind DetectExecutableMagic(Span<const uint8_t> payloadBytes) noexcept;

// Deterministically serializes the signable portion of UpdateManifest (excluding keyId/signature).
[[nodiscard]] bool CanonicalizeManifestForSigning(const UpdateManifest& manifest,
                                                  uint8_t* outBuffer,
                                                  size_t outCapacity,
                                                  size_t& outWritten) noexcept;

// Verifies an incoming update manifest + payload buffers against shell capabilities and keyring (REL-01).
[[nodiscard]] UpdateVerificationReport VerifyContentUpdate(const ShellCapabilities& capabilities,
                                                           const ReleaseKeyRing& keyRing,
                                                           const UpdateManifest& manifest,
                                                           Span<const UpdatePayloadData> payloads) noexcept;

[[nodiscard]] const char* VerifyRejectionReasonName(VerifyRejectionReason reason) noexcept;

// Pure constexpr range, enum, and anti-downgrade validators (zero STL, zero ABI impact).
[[nodiscard]] constexpr bool IsKnownUpdateKind(UpdateKind kind) noexcept {
    return kind == UpdateKind::DataContent || kind == UpdateKind::ExecutableLogic;
}

[[nodiscard]] constexpr bool IsValidExecutableMagicKind(ExecutableMagicKind kind) noexcept {
    switch (kind) {
        case ExecutableMagicKind::None:
        case ExecutableMagicKind::PeExecutable:
        case ExecutableMagicKind::ElfBinary:
        case ExecutableMagicKind::MachOBinary:
        case ExecutableMagicKind::WasmModule:
        case ExecutableMagicKind::ScriptShebang:
        case ExecutableMagicKind::NovaBytecode:
        case ExecutableMagicKind::DaScriptSource:
            return true;
    }
    return false;
}

[[nodiscard]] constexpr bool IsValidVerifyRejectionReason(VerifyRejectionReason reason) noexcept {
    return static_cast<uint8_t>(reason) <= static_cast<uint8_t>(VerifyRejectionReason::UnsupportedPlatform);
}

[[nodiscard]] constexpr bool IsValidManifestItemCount(size_t itemCount) noexcept {
    return itemCount > 0u && itemCount <= kMaxManifestItems;
}

[[nodiscard]] constexpr uint32_t EffectiveSecurityVersionFloor(uint32_t activeMinSecurityVersion,
                                                               uint32_t keyMinSecurityVersion = 0u) noexcept {
    const uint32_t capFloor = activeMinSecurityVersion > 1u ? activeMinSecurityVersion : 1u;
    return keyMinSecurityVersion > capFloor ? keyMinSecurityVersion : capFloor;
}

[[nodiscard]] constexpr bool IsSecurityVersionAllowed(uint32_t candidateSecurityVersion,
                                                      uint32_t activeMinSecurityVersion,
                                                      uint32_t keyMinSecurityVersion = 0u) noexcept {
    return candidateSecurityVersion != 0u &&
           candidateSecurityVersion >= EffectiveSecurityVersionFloor(activeMinSecurityVersion, keyMinSecurityVersion);
}

// Layout, enum wire stability, bitmask, and boundary static_asserts.
static_assert(sizeof(FeatureProfileId) == 1u &&
                  static_cast<uint8_t>(FeatureProfileId::DevDesktop) == 0u &&
                  static_cast<uint8_t>(FeatureProfileId::Release2DWebStatic) == 1u &&
                  static_cast<uint8_t>(FeatureProfileId::Release2DWebSource) == 2u &&
                  static_cast<uint8_t>(FeatureProfileId::Experiment2DSerialized) == 3u &&
                  static_cast<uint8_t>(FeatureProfileId::Release2DMobile) == 4u &&
                  static_cast<uint8_t>(FeatureProfileId::OfflineHeadless) == 5u,
              "FeatureProfileId wire values must remain stable");
static_assert(sizeof(PlatformTarget) == 1u &&
                  static_cast<uint8_t>(PlatformTarget::Windows) == 0u &&
                  static_cast<uint8_t>(PlatformTarget::MacOS) == 1u &&
                  static_cast<uint8_t>(PlatformTarget::Android) == 3u &&
                  static_cast<uint8_t>(PlatformTarget::IOS) == 4u &&
                  static_cast<uint8_t>(PlatformTarget::OHOS) == 5u &&
                  static_cast<uint8_t>(PlatformTarget::Web) == 6u &&
                  static_cast<uint8_t>(PlatformTarget::MinigameWx) == 7u &&
                  static_cast<uint8_t>(PlatformTarget::MinigameTt) == 8u &&
                  static_cast<uint8_t>(PlatformTarget::Headless) == 9u,
              "PlatformTarget wire IDs must never be recycled or shifted");
static_assert(sizeof(UpdateKind) == 1u &&
                  static_cast<uint8_t>(UpdateKind::DataContent) == 0u &&
                  static_cast<uint8_t>(UpdateKind::ExecutableLogic) == 1u,
              "UpdateKind wire values must remain stable");
static_assert(sizeof(ExecutableMagicKind) == 1u &&
                  static_cast<uint8_t>(ExecutableMagicKind::None) == 0u &&
                  static_cast<uint8_t>(ExecutableMagicKind::DaScriptSource) == 7u,
              "ExecutableMagicKind wire values must remain stable");
static_assert(sizeof(VerifyRejectionReason) == 1u &&
                  static_cast<uint8_t>(VerifyRejectionReason::None) == 0u &&
                  static_cast<uint8_t>(VerifyRejectionReason::UnsupportedPlatform) == 22u,
              "VerifyRejectionReason wire values must remain stable");

static_assert((kRepDataOnly + kRepStaticAotOnly + kRepSourceScript + kRepSerializedProgram +
               kRepWasmModule + kRepNativeDynamicLib) == kRepAllKnownMask,
              "Representation bitmask flags must be pairwise disjoint");
static_assert((kRepRemoteLogicMask & (kRepDataOnly | kRepStaticAotOnly | kRepNativeDynamicLib)) == 0u,
              "Remote logic representation mask must exclude data-only, static AOT, and native dynamic libs");
static_assert(kMaxManifestItems > 0u && kMaxManifestItems <= 64u, "kMaxManifestItems must be bounded and positive");

static_assert(std::is_standard_layout_v<ShellCapabilities> && std::is_trivially_copyable_v<ShellCapabilities>,
              "ShellCapabilities must remain standard-layout and trivially copyable");
static_assert(std::is_standard_layout_v<UpdatePayloadItem> && std::is_trivially_copyable_v<UpdatePayloadItem>,
              "UpdatePayloadItem must remain standard-layout and trivially copyable");
static_assert(std::is_standard_layout_v<UpdatePayloadData> && std::is_trivially_copyable_v<UpdatePayloadData>,
              "UpdatePayloadData must remain standard-layout and trivially copyable");
static_assert(std::is_standard_layout_v<UpdateManifest> && std::is_trivially_copyable_v<UpdateManifest>,
              "UpdateManifest must remain standard-layout and trivially copyable");
static_assert(std::is_standard_layout_v<UpdateVerificationReport> &&
                  std::is_trivially_copyable_v<UpdateVerificationReport>,
              "UpdateVerificationReport must remain standard-layout and trivially copyable");

static_assert(IsValidFeatureProfileId(FeatureProfileId::Release2DWebStatic) &&
                  !IsValidFeatureProfileId(static_cast<FeatureProfileId>(99u)),
              "FeatureProfileId validator must reject unknown enum values");
static_assert(IsKnownPlatformTarget(PlatformTarget::Web) &&
                  !IsKnownPlatformTarget(static_cast<PlatformTarget>(2u)) &&
                  !IsKnownPlatformTarget(static_cast<PlatformTarget>(99u)),
              "PlatformTarget validator must reject unallocated wire IDs (including reserved gap 2)");
static_assert(IsRetiredPlatformTarget(PlatformTarget::OHOS) &&
                  IsRetiredPlatformTarget(PlatformTarget::MinigameWx) &&
                  IsRetiredPlatformTarget(PlatformTarget::MinigameTt) &&
                  !IsRetiredPlatformTarget(PlatformTarget::Web),
              "Retired platform targets must be explicitly classified");
static_assert(IsSupportedDistributionPlatform(PlatformTarget::Web) &&
                  IsSupportedDistributionPlatform(PlatformTarget::Android) &&
                  IsSupportedDistributionPlatform(PlatformTarget::IOS) &&
                  !IsSupportedDistributionPlatform(PlatformTarget::OHOS) &&
                  !IsSupportedDistributionPlatform(PlatformTarget::MinigameWx) &&
                  !IsSupportedDistributionPlatform(PlatformTarget::MinigameTt) &&
                  !IsSupportedDistributionPlatform(PlatformTarget::Windows) &&
                  !IsSupportedDistributionPlatform(static_cast<PlatformTarget>(2u)),
              "Retired and unknown platform targets must fail distribution support checks");
static_assert(IsSingleRepresentationBit(kRepDataOnly) &&
                  !IsSingleRepresentationBit(0u) &&
                  !IsSingleRepresentationBit(kRepDataOnly | kRepSourceScript) &&
                  !IsSingleRepresentationBit(1u << 31),
              "Single representation bit validator must reject zero, multi-bit, and unknown bits");
static_assert(!IsValidManifestItemCount(0u) &&
                  IsValidManifestItemCount(1u) &&
                  IsValidManifestItemCount(kMaxManifestItems) &&
                  !IsValidManifestItemCount(kMaxManifestItems + 1u),
              "Manifest item count validator must enforce 1..kMaxManifestItems");
static_assert(!IsSecurityVersionAllowed(0u, 0u, 0u) &&
                  IsSecurityVersionAllowed(1u, 0u, 0u) &&
                  !IsSecurityVersionAllowed(2u, 3u, 1u) &&
                  !IsSecurityVersionAllowed(2u, 1u, 3u) &&
                  IsSecurityVersionAllowed(3u, 2u, 3u) &&
                  IsSecurityVersionAllowed(UINT32_MAX, UINT32_MAX, UINT32_MAX),
              "Security version validator must enforce non-zero version and max(1, capFloor, keyFloor)");

} // namespace nova::pkg

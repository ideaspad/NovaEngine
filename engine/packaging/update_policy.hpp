#pragma once

#include <stddef.h>
#include <stdint.h>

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

} // namespace nova::pkg

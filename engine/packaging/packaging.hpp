#pragma once

// Nova Packaging & Release Compliance umbrella header.
// Every included header compiles standalone with zero STL and links ONLY nova_foundation.

#include <stdint.h>
#include <type_traits>

#include "crypto_verify.hpp"
#include "paired_commit.hpp"
#include "platform_extension.hpp"
#include "release_checklist.hpp"
#include "update_policy.hpp"

namespace nova::pkg {

inline constexpr uint32_t kPackagingHeaderAbiVersion = 1u;
inline constexpr char kPackagingVersionTagLiteral[] = "nova_packaging/0.4-rel";

[[nodiscard]] inline constexpr const char* PackagingVersionTag() noexcept {
    return kPackagingVersionTagLiteral;
}

static_assert(kPackagingHeaderAbiVersion == 1u, "Packaging umbrella ABI version must remain stable");
static_assert(kPackagingHeaderAbiVersion == nova::ext::kPlatformExtensionAbiVersion,
              "Packaging umbrella ABI version must align with PlatformExtension ABI version");
static_assert(PackagingVersionTag()[0] == 'n' && sizeof(kPackagingVersionTagLiteral) == 23u,
              "PackagingVersionTag must remain 'nova_packaging/0.4-rel'");

// Cross-header paired_commit & platform contract assertions (zero ABI drift).
static_assert(sizeof(UpdateStage) == 1u && static_cast<uint8_t>(UpdateStage::Idle) == 0u &&
                  static_cast<uint8_t>(UpdateStage::RepairRequired) == 11u,
              "UpdateStage wire values must remain stable");
static_assert(sizeof(FaultPoint) == 1u && static_cast<uint8_t>(FaultPoint::None) == 0u &&
                  static_cast<uint8_t>(FaultPoint::QuotaExhausted) == 8u,
              "FaultPoint wire values must remain stable");
static_assert(sizeof(RecoveryOutcome) == 1u && static_cast<uint8_t>(RecoveryOutcome::CleanActive) == 0u &&
                  static_cast<uint8_t>(RecoveryOutcome::RepairRequiredRevokedFallback) == 5u,
              "RecoveryOutcome wire values must remain stable");
static_assert(kMaxSavePartitions > 0u, "kMaxSavePartitions must be positive");
static_assert(std::is_standard_layout_v<PairedRecord> && std::is_trivially_copyable_v<PairedRecord>,
              "PairedRecord must remain standard-layout and trivially copyable");
static_assert(sizeof(PairedRecord) >= kSha256Size, "PairedRecord must contain a full 32-byte digest");
static_assert(std::is_standard_layout_v<SavePartitionState> && std::is_trivially_copyable_v<SavePartitionState>,
              "SavePartitionState must remain standard-layout and trivially copyable");
static_assert(std::is_standard_layout_v<TrialMarker> && std::is_trivially_copyable_v<TrialMarker>,
              "TrialMarker must remain standard-layout and trivially copyable");
static_assert(std::is_standard_layout_v<UpdateTransactionReport> &&
                  std::is_trivially_copyable_v<UpdateTransactionReport>,
              "UpdateTransactionReport must remain standard-layout and trivially copyable");
static_assert(!IsSupportedDistributionPlatform(PlatformTarget::OHOS) &&
                  PlatformTargetToSdkBit(PlatformTarget::OHOS) == kSdkPlatformNone &&
                  (nova::ext::kTargetMaskAll & nova::ext::kTargetMaskReservedRetiredOHOS) == 0u,
              "OHOS must remain uniformly rejected across update_policy, release_checklist, and platform_extension");
static_assert(!IsSupportedDistributionPlatform(PlatformTarget::MinigameWx) &&
                  !IsSupportedDistributionPlatform(PlatformTarget::MinigameTt) &&
                  PlatformTargetToSdkBit(PlatformTarget::MinigameWx) == kSdkPlatformNone &&
                  PlatformTargetToSdkBit(PlatformTarget::MinigameTt) == kSdkPlatformNone &&
                  (nova::ext::kTargetMaskAll & nova::ext::kTargetMaskReservedRetiredMinigame) == 0u,
              "Retired minigame targets must remain uniformly rejected across all packaging headers");

} // namespace nova::pkg

#pragma once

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

} // namespace nova::pkg

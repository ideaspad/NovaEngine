#include "release_checklist.hpp"

namespace nova::pkg {

ReleaseGateResult EvaluateReleaseGate(const TargetReleaseRecord& record) noexcept {
    ReleaseGateResult result{};
    uint32_t blocks = kBlockNone;

    if (record.technicalStatus != TechnicalEvidenceStatus::Verified) {
        blocks |= kBlockTechnicalFailed;
    }
    if (record.physicalDeviceStatus != TechnicalEvidenceStatus::Verified) {
        blocks |= kBlockMissingDeviceEvidence;
    }
    if (!record.licensesComplete) {
        blocks |= kBlockMissingLicense;
    }
    if (!record.signingComplete) {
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

} // namespace nova::pkg

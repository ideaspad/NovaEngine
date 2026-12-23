#include "vfx_plan.hpp"

#include "hash/hash.hpp"

namespace nova::vfx {

namespace {

void MixU32Local(uint64_t& h, uint32_t v) noexcept {
    for (uint32_t s = 0u; s < 32u; s += 8u) {
        h ^= static_cast<uint64_t>((v >> s) & 0xFFu);
        h *= kFnvPrime64;
    }
}

void RecordExclusion(VfxGroupPlanDecision& dec, uint8_t pathBit, VfxExclusionReason reason, uint32_t emitterId,
                     uint32_t outputRow = UINT32_MAX) noexcept {
    dec.rejectedMask = static_cast<uint8_t>(dec.rejectedMask | pathBit);
    if (dec.exclusionCount < dec.exclusions.Size()) {
        VfxCandidateExclusion& ex = dec.exclusions[dec.exclusionCount++];
        ex.pathBit = pathBit;
        ex.reason = reason;
        ex.offendingEmitterId = emitterId;
        ex.offendingOutputRow = outputRow;
    }
}

[[nodiscard]] VfxExclusionReason CheckAnalyticCandidate(const Nef1Plan& plan, uint32_t groupRow,
                                                        const VfxInjectedCapabilities& caps,
                                                        uint32_t& outOffendingEmitter,
                                                        uint32_t& outOffendingOutput) noexcept {
    const Nef1GroupRow& g = plan.Groups().Data()[groupRow];
    outOffendingEmitter = g.minEmitterId;
    outOffendingOutput = UINT32_MAX;

    if ((g.semanticCandidates & Nef1Path_Analytic) == 0u) {
        return VfxExclusionReason::SemanticExcluded;
    }
    if ((g.bundledCandidates & Nef1Path_Analytic) == 0u) {
        return VfxExclusionReason::NotBundled;
    }
    if (!caps.analyticPathVerified) {
        return VfxExclusionReason::UnverifiedGpuPathClosed;
    }
    if (!caps.analyticIntVertexAttrib) {
        return VfxExclusionReason::MissingIntVertexAttrib;
    }
    // Check if any node in this group uses curves (requires vertex sampling & curve slot)
    bool needsCurveSampling = false;
    const Span<const Nef1NodeRow> nodes = plan.Nodes();
    for (size_t i = 0u; i < nodes.Size(); ++i) {
        if (nodes.Data()[i].groupRow != groupRow) {
            continue;
        }
        if ((nodes.Data()[i].featureBits & Nef1Feature_AlphaCurve) != 0u || nodes.Data()[i].alphaKeys.count > 0u) {
            needsCurveSampling = true;
            outOffendingEmitter = nodes.Data()[i].emitterId;
            break;
        }
    }
    if (needsCurveSampling) {
        if (!caps.analyticVertexSampling) {
            return VfxExclusionReason::MissingVertexSampling;
        }
        if (!caps.analyticCurveSlotAvailable) {
            return VfxExclusionReason::MissingCurveSlot;
        }
    }
    if (plan.Header().recovery == static_cast<uint8_t>(Nef1RecoveryPolicy::Continuous) &&
        !caps.continuousRecoveryHistoryAvailable) {
        return VfxExclusionReason::MissingRecoveryHistory;
    }
    return VfxExclusionReason::None;
}

[[nodiscard]] VfxExclusionReason CheckComputeCandidate(const Nef1Plan& plan, uint32_t groupRow,
                                                       const VfxInjectedCapabilities& caps,
                                                       uint32_t& outOffendingEmitter,
                                                       uint32_t& outOffendingOutput) noexcept {
    const Nef1GroupRow& g = plan.Groups().Data()[groupRow];
    outOffendingEmitter = g.minEmitterId;
    outOffendingOutput = UINT32_MAX;

    if ((g.semanticCandidates & Nef1Path_Compute) == 0u) {
        return VfxExclusionReason::SemanticExcluded;
    }
    if ((g.bundledCandidates & Nef1Path_Compute) == 0u) {
        return VfxExclusionReason::NotBundled;
    }
    if (!caps.computePathVerified) {
        return VfxExclusionReason::UnverifiedGpuPathClosed;
    }
    if (!rhi::HasFeature(caps.deviceCaps.features, rhi::Feature::Compute)) {
        return VfxExclusionReason::MissingComputeFeature;
    }
    if (!rhi::HasFeature(caps.deviceCaps.features, rhi::Feature::StorageBuffer)) {
        return VfxExclusionReason::MissingStorageBuffer;
    }
    if (g.maxParentEventsPerStep > 0u && !caps.computeEventQueueAvailable) {
        return VfxExclusionReason::MissingEventQueue;
    }
    if (g.maxHistoryPoints > 0u && !caps.computeHistoryPageAvailable) {
        return VfxExclusionReason::MissingHistoryPage;
    }
    if (!caps.computeDirectDrawAvailable && !caps.computeIndirectDrawAvailable) {
        return VfxExclusionReason::MissingDrawSupport;
    }
    if (!caps.computeReadbackReceiptAvailable) {
        return VfxExclusionReason::MissingReadbackReceipt;
    }
    if (plan.Header().recovery == static_cast<uint8_t>(Nef1RecoveryPolicy::Continuous) &&
        !caps.continuousRecoveryHistoryAvailable) {
        return VfxExclusionReason::MissingRecoveryHistory;
    }
    return VfxExclusionReason::None;
}

[[nodiscard]] VfxExclusionReason CheckCpuCandidate(const Nef1Plan& plan, uint32_t groupRow,
                                                   const VfxInjectedCapabilities& caps,
                                                   uint32_t& outOffendingEmitter) noexcept {
    const Nef1GroupRow& g = plan.Groups().Data()[groupRow];
    outOffendingEmitter = g.minEmitterId;
    if ((g.semanticCandidates & Nef1Path_Cpu) == 0u) {
        return VfxExclusionReason::SemanticExcluded;
    }
    if ((g.bundledCandidates & Nef1Path_Cpu) == 0u) {
        return VfxExclusionReason::NotBundled;
    }
    if (plan.Header().recovery == static_cast<uint8_t>(Nef1RecoveryPolicy::Continuous) &&
        !caps.continuousRecoveryHistoryAvailable) {
        return VfxExclusionReason::MissingRecoveryHistory;
    }
    return VfxExclusionReason::None;
}

} // namespace

VfxPlanSelectionResult SelectExecutionPlan(const Nef1Plan& plan, Nef1SimMode requestedMode,
                                           const VfxInjectedCapabilities& caps) noexcept {
    VfxPlanSelectionResult out{};
    out.requestedMode = requestedMode;

    if (!plan.IsValid()) {
        out.supported = false;
        out.errorCode = ErrorCode::InvalidArgument;
        out.diagnostic = CapabilityDiagnosticCode::InvalidConfig;
        return out;
    }

    const Nef1Header& hdr = plan.Header();
    const Span<const Nef1GroupRow> groups = plan.Groups();
    out.groupCount = static_cast<uint32_t>(groups.Size());
    const Nef1BudgetReport budget = EstimateNef1PlanBudget(plan);

    // Instance-wide budget check before selecting any group.
    if ((caps.maxLiveSlotsBudget != 0u && hdr.maxLiveSlots > caps.maxLiveSlotsBudget) ||
        (caps.maxHistoryPointsBudget != 0u && hdr.maxHistoryPoints > caps.maxHistoryPointsBudget)) {
        out.supported = false;
        out.errorCode = ErrorCode::OutOfCapacity;
        out.diagnostic = CapabilityDiagnosticCode::UnsupportedCapability;
        out.firstFailedGroupRow = 0u;
        for (uint32_t g = 0u; g < out.groupCount; ++g) {
            VfxGroupPlanDecision& dec = out.groups[g];
            dec.groupRow = g;
            dec.minEmitterId = groups.Data()[g].minEmitterId;
            dec.requestedMode = requestedMode;
            dec.semanticCandidates = groups.Data()[g].semanticCandidates;
            dec.bundledCandidates = groups.Data()[g].bundledCandidates;
            RecordExclusion(dec, Nef1Path_Cpu, VfxExclusionReason::BudgetExceeded, dec.minEmitterId);
            RecordExclusion(dec, Nef1Path_Analytic, VfxExclusionReason::BudgetExceeded, dec.minEmitterId);
            RecordExclusion(dec, Nef1Path_Compute, VfxExclusionReason::BudgetExceeded, dec.minEmitterId);
        }
        return out;
    }

    bool allResolved = true;
    bool anyFallbackToCpu = false;
    bool anyByteBudgetExceeded = false;
    uint64_t accumCpuBytes = 0u;
    uint64_t accumAnalyticBytes = 0u;
    uint64_t accumComputeBytes = 0u;

    auto fitsCpuBudget = [&](uint64_t addBytes) noexcept -> bool {
        if (caps.maxCpuMemoryBytesBudget == 0u) {
            return true;
        }
        return addBytes <= caps.maxCpuMemoryBytesBudget && accumCpuBytes <= caps.maxCpuMemoryBytesBudget - addBytes;
    };
    auto fitsGpuBudget = [&](uint64_t addBytes) noexcept -> bool {
        if (caps.maxGpuMemoryBytesBudget == 0u) {
            return true;
        }
        const uint64_t curGpu = accumAnalyticBytes + accumComputeBytes;
        return addBytes <= caps.maxGpuMemoryBytesBudget && curGpu <= caps.maxGpuMemoryBytesBudget - addBytes;
    };

    for (uint32_t g = 0u; g < out.groupCount; ++g) {
        const Nef1GroupRow& gr = groups.Data()[g];
        const Nef1GroupBudgetEstimate& ge = budget.groups[g];
        VfxGroupPlanDecision& dec = out.groups[g];
        dec = VfxGroupPlanDecision{};
        dec.groupRow = g;
        dec.minEmitterId = gr.minEmitterId;
        dec.requestedMode = requestedMode;
        dec.semanticCandidates = gr.semanticCandidates;
        dec.bundledCandidates = gr.bundledCandidates;

        uint32_t offenderId = gr.minEmitterId;
        uint32_t offenderOut = UINT32_MAX;

        if (requestedMode == Nef1SimMode::CpuOnly) {
            RecordExclusion(dec, Nef1Path_Analytic, VfxExclusionReason::ModeDisallowed, gr.minEmitterId);
            RecordExclusion(dec, Nef1Path_Compute, VfxExclusionReason::ModeDisallowed, gr.minEmitterId);
            VfxExclusionReason cpuRes = CheckCpuCandidate(plan, g, caps, offenderId);
            if (cpuRes == VfxExclusionReason::None && !fitsCpuBudget(ge.peakCpuBytes)) {
                cpuRes = VfxExclusionReason::BudgetExceeded;
                anyByteBudgetExceeded = true;
            }
            if (cpuRes == VfxExclusionReason::None) {
                dec.selectedPath = VfxSelectedPath::Cpu;
                accumCpuBytes += ge.peakCpuBytes;
            } else {
                RecordExclusion(dec, Nef1Path_Cpu, cpuRes, offenderId);
                allResolved = false;
                if (out.firstFailedGroupRow == UINT32_MAX) {
                    out.firstFailedGroupRow = g;
                }
            }
        } else if (requestedMode == Nef1SimMode::ForceGpu) {
            RecordExclusion(dec, Nef1Path_Cpu, VfxExclusionReason::ModeDisallowed, gr.minEmitterId);
            VfxExclusionReason anaRes = CheckAnalyticCandidate(plan, g, caps, offenderId, offenderOut);
            if (anaRes == VfxExclusionReason::None && !fitsGpuBudget(ge.peakAnalyticBytes)) {
                anaRes = VfxExclusionReason::BudgetExceeded;
                anyByteBudgetExceeded = true;
            }
            if (anaRes == VfxExclusionReason::None) {
                dec.selectedPath = VfxSelectedPath::AnalyticGpu;
                accumAnalyticBytes += ge.peakAnalyticBytes;
            } else {
                RecordExclusion(dec, Nef1Path_Analytic, anaRes, offenderId, offenderOut);
                VfxExclusionReason cmpRes = CheckComputeCandidate(plan, g, caps, offenderId, offenderOut);
                if (cmpRes == VfxExclusionReason::None && !fitsGpuBudget(ge.peakComputeBytes)) {
                    cmpRes = VfxExclusionReason::BudgetExceeded;
                    anyByteBudgetExceeded = true;
                }
                if (cmpRes == VfxExclusionReason::None) {
                    dec.selectedPath = VfxSelectedPath::ComputeGpu;
                    accumComputeBytes += ge.peakComputeBytes;
                } else {
                    RecordExclusion(dec, Nef1Path_Compute, cmpRes, offenderId, offenderOut);
                    allResolved = false;
                    if (out.firstFailedGroupRow == UINT32_MAX) {
                        out.firstFailedGroupRow = g;
                    }
                }
            }
        } else if (requestedMode == Nef1SimMode::Auto) {
            // Priority: Analytic -> Compute -> CPU (effect-cook.md §3, vfx.md §2)
            VfxExclusionReason anaRes = CheckAnalyticCandidate(plan, g, caps, offenderId, offenderOut);
            if (anaRes == VfxExclusionReason::None && !fitsGpuBudget(ge.peakAnalyticBytes)) {
                anaRes = VfxExclusionReason::BudgetExceeded;
                anyByteBudgetExceeded = true;
            }
            if (anaRes == VfxExclusionReason::None) {
                dec.selectedPath = VfxSelectedPath::AnalyticGpu;
                accumAnalyticBytes += ge.peakAnalyticBytes;
            } else {
                RecordExclusion(dec, Nef1Path_Analytic, anaRes, offenderId, offenderOut);
                VfxExclusionReason cmpRes = CheckComputeCandidate(plan, g, caps, offenderId, offenderOut);
                if (cmpRes == VfxExclusionReason::None && !fitsGpuBudget(ge.peakComputeBytes)) {
                    cmpRes = VfxExclusionReason::BudgetExceeded;
                    anyByteBudgetExceeded = true;
                }
                if (cmpRes == VfxExclusionReason::None) {
                    dec.selectedPath = VfxSelectedPath::ComputeGpu;
                    accumComputeBytes += ge.peakComputeBytes;
                } else {
                    RecordExclusion(dec, Nef1Path_Compute, cmpRes, offenderId, offenderOut);
                    VfxExclusionReason cpuRes = CheckCpuCandidate(plan, g, caps, offenderId);
                    if (cpuRes == VfxExclusionReason::None && !fitsCpuBudget(ge.peakCpuBytes)) {
                        cpuRes = VfxExclusionReason::BudgetExceeded;
                        anyByteBudgetExceeded = true;
                    }
                    if (cpuRes == VfxExclusionReason::None) {
                        dec.selectedPath = VfxSelectedPath::Cpu;
                        accumCpuBytes += ge.peakCpuBytes;
                        anyFallbackToCpu = true;
                    } else {
                        RecordExclusion(dec, Nef1Path_Cpu, cpuRes, offenderId);
                        allResolved = false;
                        if (out.firstFailedGroupRow == UINT32_MAX) {
                            out.firstFailedGroupRow = g;
                        }
                    }
                }
            }
        } else {
            out.supported = false;
            out.errorCode = ErrorCode::InvalidArgument;
            out.diagnostic = CapabilityDiagnosticCode::InvalidConfig;
            out.firstFailedGroupRow = g;
            return out;
        }
    }

    if (!allResolved) {
        out.supported = false;
        out.errorCode = anyByteBudgetExceeded ? ErrorCode::OutOfCapacity : ErrorCode::UnsupportedPlatform;
        out.diagnostic = CapabilityDiagnosticCode::UnsupportedCapability;
        return out;
    }

    out.supported = true;
    out.errorCode = ErrorCode::Ok;
    out.diagnostic = (requestedMode == Nef1SimMode::Auto && anyFallbackToCpu) ? CapabilityDiagnosticCode::FallbackToCpu
                                                                              : CapabilityDiagnosticCode::Ok;
    out.estimatedCpuMemoryBytes = accumCpuBytes;
    out.estimatedAnalyticMemoryBytes = accumAnalyticBytes;
    out.estimatedComputeMemoryBytes = accumComputeBytes;

    uint64_t h = kFnvOffsetBasis64 ^ Mix64(plan.PlanDigest64());
    MixU32Local(h, static_cast<uint32_t>(requestedMode));
    MixU32Local(h, out.groupCount);
    for (uint32_t g = 0u; g < out.groupCount; ++g) {
        MixU32Local(h, out.groups[g].minEmitterId);
        MixU32Local(h, static_cast<uint32_t>(out.groups[g].selectedPath));
    }
    out.selectionDigest64 = h;
    return out;
}

VfxPlanBudgetSummary EstimateSelectedPlanBudget(const Nef1Plan& plan,
                                                const VfxPlanSelectionResult& selection) noexcept {
    VfxPlanBudgetSummary sum{};
    if (!plan.IsValid() || !selection.supported) {
        return sum;
    }
    const Nef1BudgetReport budget = EstimateNef1PlanBudget(plan);
    sum.planBodyBytes = budget.planBodyBytes;
    const uint32_t count = selection.groupCount <= budget.groupCount ? selection.groupCount : budget.groupCount;
    for (uint32_t g = 0u; g < count; ++g) {
        const Nef1GroupBudgetEstimate& ge = budget.groups[g];
        switch (selection.groups[g].selectedPath) {
            case VfxSelectedPath::Cpu:
                sum.cpuBytes += ge.peakCpuBytes;
                ++sum.cpuGroupCount;
                break;
            case VfxSelectedPath::AnalyticGpu:
                sum.analyticBytes += ge.peakAnalyticBytes;
                ++sum.analyticGroupCount;
                break;
            case VfxSelectedPath::ComputeGpu:
                sum.computeBytes += ge.peakComputeBytes;
                ++sum.computeGroupCount;
                break;
            case VfxSelectedPath::None:
                break;
        }
    }
    sum.totalGpuBytes = sum.analyticBytes + sum.computeBytes;
    return sum;
}

// ============================================================================
// Drain Latch & Delayed Completion Receipt Protocol
// ============================================================================

void VfxDrainLatchState::Initialize(uint64_t wk, uint64_t instId, uint32_t playGen, uint32_t numGroups) noexcept {
    *this = VfxDrainLatchState{};
    worldKey = wk;
    instanceId = instId;
    playGeneration = playGen;
    groupCount = numGroups <= kNef1MaxNodes ? numGroups : kNef1MaxNodes;
}

void VfxDrainLatchState::LatchGroupDrained(uint32_t groupRow, uint64_t step) noexcept {
    if (groupRow >= groupCount) {
        return;
    }
    VfxGroupDrainLatch& g = groups[groupRow];
    if (!g.latched) {
        g.latched = true;
        g.firstDrainStep = step;
    }
}

bool VfxDrainLatchState::AllGroupsLatched() const noexcept {
    if (groupCount == 0u) {
        return false;
    }
    for (uint32_t i = 0u; i < groupCount; ++i) {
        if (!groups[i].latched) {
            return false;
        }
    }
    return true;
}

uint64_t VfxDrainLatchState::MaxLatchedStep() const noexcept {
    uint64_t maxStep = 0u;
    for (uint32_t i = 0u; i < groupCount; ++i) {
        if (groups[i].latched && groups[i].firstDrainStep > maxStep) {
            maxStep = groups[i].firstDrainStep;
        }
    }
    return maxStep;
}

bool VfxDrainLatchState::TryEnqueueReceipt(uint32_t groupRow, uint64_t advanceSeq, uint32_t ringBudgetLimit) noexcept {
    if (groupRow >= groupCount || !groups[groupRow].latched) {
        return false;
    }
    if (groups[groupRow].receiptSubmitted) {
        return true;
    }
    const uint32_t effectiveCap =
        (ringBudgetLimit < kReceiptRingCap) ? ringBudgetLimit : static_cast<uint32_t>(kReceiptRingCap);
    if (pendingReceiptCount >= effectiveCap) {
        ++deferredRingFullRounds;
        return false;
    }
    VfxCompletionSummary summary{};
    summary.worldKey = worldKey;
    summary.instanceId = instanceId;
    summary.playGeneration = playGeneration;
    summary.groupRow = static_cast<uint16_t>(groupRow);
    summary.advanceSeq = advanceSeq;
    summary.drained = true;
    summary.firstDrainStep = groups[groupRow].firstDrainStep;
    summary.errorBits = 0u;
    pendingReceipts[pendingReceiptCount++] = summary;
    groups[groupRow].receiptSubmitted = true;
    return true;
}

bool VfxDrainLatchState::ConsumeReceipt(const VfxCompletionSummary& summary) noexcept {
    if (summary.worldKey != worldKey || summary.instanceId != instanceId || summary.playGeneration != playGeneration ||
        summary.groupRow >= groupCount || !summary.drained || summary.errorBits != 0u) {
        return false;
    }
    VfxGroupDrainLatch& g = groups[summary.groupRow];
    if (!g.latched) {
        g.latched = true;
        g.firstDrainStep = summary.firstDrainStep;
    }
    g.receiptAcknowledged = true;

    if (canceled || completionDispatched) {
        return false;
    }
    for (uint32_t i = 0u; i < groupCount; ++i) {
        if (!groups[i].latched || !groups[i].receiptAcknowledged) {
            return false;
        }
    }
    // Single-shot dispatch transition: claim flag BEFORE notifying.
    completionDispatched = true;
    ++completionDispatchCount;
    instanceCompletionStep = MaxLatchedStep();
    return true;
}

bool VfxDrainLatchState::PollQueuedReceipts() noexcept {
    bool dispatched = false;
    for (uint32_t i = 0u; i < pendingReceiptCount; ++i) {
        if (ConsumeReceipt(pendingReceipts[i])) {
            dispatched = true;
        }
    }
    pendingReceiptCount = 0u;
    return dispatched;
}

void VfxDrainLatchState::Cancel() noexcept {
    canceled = true;
    pendingReceiptCount = 0u;
}

// ============================================================================
// Bounded Continuous Recovery Input Log
// ============================================================================

Result<void> VfxRecoveryInputLog::Initialize(AllocatorContext allocator, uint32_t maxSamples, uint64_t seed,
                                             uint64_t bindingVersion) noexcept {
    if (!allocator.IsValid() || maxSamples == 0u) {
        return Result<void>::Failure(Error{ErrorCode::InvalidArgument, StringView("VFX.RecoveryLog"),
                                           StringView("invalid allocator or maxSamples == 0"), 0u});
    }
    Reset();
    m_samples = Array<VfxAnchorSample>(allocator);
    if (!m_samples.Reserve(maxSamples)) {
        return Result<void>::Failure(
            Error{ErrorCode::OutOfMemory, StringView("VFX.RecoveryLog"), StringView("OOM reserving recovery log"), 0u});
    }
    m_maxSamples = maxSamples;
    m_seed = seed;
    m_bindingVersion = bindingVersion;
    return Result<void>::Success();
}

void VfxRecoveryInputLog::Reset() noexcept {
    m_samples.Reset();
    m_maxSamples = 0u;
    m_seed = 0u;
    m_bindingVersion = 0u;
    m_lastAcceptedCommitSeq = 0u;
    m_lastCommittedStep = 0u;
    m_overflowed = false;
}

bool VfxRecoveryInputLog::TryRecordSample(const VfxAnchorSample& sample) noexcept {
    if (m_samples.Size() >= m_maxSamples) {
        m_overflowed = true;
        return false;
    }
    if (!m_samples.TryPushBack(sample)) {
        m_overflowed = true;
        return false;
    }
    return true;
}

void VfxRecoveryInputLog::SetLastAcceptedCommit(uint64_t commitSeq, uint64_t committedStep) noexcept {
    m_lastAcceptedCommitSeq = commitSeq;
    m_lastCommittedStep = committedStep;
}

} // namespace nova::vfx

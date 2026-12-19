#include "target_graph_preflight.hpp"

#include <cstdint>

namespace nova::presentation::targets {

namespace {

constexpr const char* kPreflightSource = "Targets.GraphPreflight";

[[nodiscard]] inline Error MakeError(ErrorCode code, const char* message) noexcept {
    return Error{code, StringView(kPreflightSource), StringView(message), 0};
}

[[nodiscard]] inline bool IsWriteAccess(PassResourceAccess access) noexcept {
    return access == PassResourceAccess::WriteAttachment || access == PassResourceAccess::WriteCopyDst;
}

[[nodiscard]] inline bool IsReadAccess(PassResourceAccess access) noexcept {
    return access == PassResourceAccess::ReadSampled || access == PassResourceAccess::ReadCopySrc;
}

// Two resource declarations alias if they share the same logical target handle
// OR the same non-zero physical allocation ID, AND their subresource ranges overlap.
[[nodiscard]] inline bool ResourcesAlias(const PassResourceDecl& a, const PassResourceDecl& b) noexcept {
    const bool sameLogical = a.logicalHandle.IsValid() && b.logicalHandle.IsValid() &&
                             (a.logicalHandle == b.logicalHandle);
    const bool samePhysical = a.physicalAllocId.IsValid() && b.physicalAllocId.IsValid() &&
                              (a.physicalAllocId == b.physicalAllocId);
    if (!sameLogical && !samePhysical) {
        return false;
    }
    return a.subresource.Overlaps(b.subresource);
}

[[nodiscard]] inline bool SameTargetIdentity(const PassResourceDecl& a, const PassResourceDecl& b) noexcept {
    const bool sameLogical = a.logicalHandle.IsValid() && b.logicalHandle.IsValid() &&
                             (a.logicalHandle == b.logicalHandle);
    const bool samePhysical = a.physicalAllocId.IsValid() && b.physicalAllocId.IsValid() &&
                              (a.physicalAllocId == b.physicalAllocId);
    return sameLogical || samePhysical;
}

[[nodiscard]] inline bool HasRequiredUsage(const PassResourceDecl& res) noexcept {
    switch (res.access) {
        case PassResourceAccess::WriteAttachment: {
            const bool needsColor = HasAspect(res.subresource.aspects, SubresourceAspect::Color);
            const bool needsDs = HasAspect(res.subresource.aspects, SubresourceAspect::Depth) ||
                                 HasAspect(res.subresource.aspects, SubresourceAspect::Stencil);
            if (needsColor && !HasUsage(res.declaredTargetUsage, TargetUsageFlags::ColorAttachment)) {
                return false;
            }
            if (needsDs && !HasUsage(res.declaredTargetUsage, TargetUsageFlags::DepthStencilAttachment)) {
                return false;
            }
            return needsColor || needsDs;
        }
        case PassResourceAccess::ReadSampled:
            return HasUsage(res.declaredTargetUsage, TargetUsageFlags::Sampled);
        case PassResourceAccess::ReadCopySrc:
            return HasUsage(res.declaredTargetUsage, TargetUsageFlags::CopySrc);
        case PassResourceAccess::WriteCopyDst:
            return HasUsage(res.declaredTargetUsage, TargetUsageFlags::CopyDst);
    }
    return false;
}

[[nodiscard]] inline Result<GraphPreflightReport> FailReport(ErrorCode code, uint32_t passId, uint32_t secondaryPassId,
                                                             LogicalTargetHandle target, const char* msg) noexcept {
    (void)passId;
    (void)secondaryPassId;
    (void)target;
    return Result<GraphPreflightReport>::Failure(MakeError(code, msg));
}

} // namespace

Result<GraphPreflightReport> PreflightTargetGraph(Span<const TargetPassDecl> passes,
                                                  uint32_t currentDeviceEpoch) noexcept {
    if (passes.Size() > GraphPreflightReport::kMaxPasses) {
        return Result<GraphPreflightReport>::Failure(
            MakeError(ErrorCode::OutOfCapacity, "pass count exceeds GraphPreflightReport::kMaxPasses"));
    }
    if (currentDeviceEpoch == 0u) {
        return Result<GraphPreflightReport>::Failure(
            MakeError(ErrorCode::InvalidArgument, "currentDeviceEpoch must be non-zero"));
    }

    const size_t n = passes.Size();

    // Pass 1: Validate all enabled passes (even branches that may later be culled).
    for (size_t i = 0; i < n; ++i) {
        const TargetPassDecl& pass = passes[i];
        if (!pass.enabled) {
            continue;
        }
        if (pass.passId == 0u) {
            return FailReport(ErrorCode::InvalidArgument, 0u, 0u, LogicalTargetHandle{},
                              "enabled pass must have non-zero passId");
        }
        if (pass.resourceCount > TargetPassDecl::kMaxResourcesPerPass) {
            return FailReport(ErrorCode::InvalidArgument, pass.passId, 0u, LogicalTargetHandle{},
                              "pass resourceCount exceeds maximum");
        }
        for (size_t j = 0; j < i; ++j) {
            if (passes[j].enabled && passes[j].passId == pass.passId) {
                return FailReport(ErrorCode::DuplicateKey, pass.passId, passes[j].passId, LogicalTargetHandle{},
                                  "duplicate enabled passId");
            }
        }

        for (uint32_t r = 0; r < pass.resourceCount; ++r) {
            const PassResourceDecl& res = pass.resources[r];
            if (!res.logicalHandle.IsValid() && !res.physicalAllocId.IsValid()) {
                return FailReport(ErrorCode::InvalidHandle, pass.passId, 0u, res.logicalHandle,
                                  "pass resource has neither valid logical handle nor physical allocation");
            }
            if (!res.subresource.IsValid()) {
                return FailReport(ErrorCode::InvalidArgument, pass.passId, 0u, res.logicalHandle,
                                  "pass resource has invalid subresource range");
            }
            if (res.deviceEpoch != currentDeviceEpoch) {
                return FailReport(ErrorCode::DeviceLost, pass.passId, 0u, res.logicalHandle,
                                  "pass resource deviceEpoch mismatches current device epoch");
            }
            if (!HasRequiredUsage(res)) {
                return FailReport(ErrorCode::InvalidState, pass.passId, 0u, res.logicalHandle,
                                  "target missing required usage flag for pass resource access");
            }

            // Same-pass feedback loop & duplicate write checks (by logical handle OR physical aliasing).
            for (uint32_t q = 0; q < r; ++q) {
                const PassResourceDecl& prevRes = pass.resources[q];
                if (!ResourcesAlias(prevRes, res)) {
                    continue;
                }
                const bool aWrite = IsWriteAccess(prevRes.access);
                const bool bWrite = IsWriteAccess(res.access);
                const bool aRead = IsReadAccess(prevRes.access);
                const bool bRead = IsReadAccess(res.access);
                if ((aWrite && bRead) || (bWrite && aRead)) {
                    return FailReport(ErrorCode::CyclicDependency, pass.passId, pass.passId, res.logicalHandle,
                                      "same-pass feedback loop: writing and reading overlapping target subresource");
                }
                if (aWrite && bWrite) {
                    return FailReport(ErrorCode::AlreadyExists, pass.passId, pass.passId, res.logicalHandle,
                                      "same-pass overlapping writes to identical target subresource");
                }
            }
        }
    }

    // Pass 2: Build true data-flow adjacency (`rawAdj`: RAW & Write-to-Load edges ONLY)
    // and check multi-write, LoadOp::Load, forward refs, discarded reads, partial-write full reads,
    // and cross-pass cycles.
    // Note: WAR and non-Load WAW ordering edges constrain execution order only when BOTH endpoints
    // are live; they MUST NOT be traversed by reverse liveness BFS (otherwise dead readers/writers
    // before a Clear overwrite are falsely kept alive).
    bool rawAdj[GraphPreflightReport::kMaxPasses][GraphPreflightReport::kMaxPasses] = {};

    for (size_t i = 0; i < n; ++i) {
        const TargetPassDecl& pass = passes[i];
        if (!pass.enabled) {
            continue;
        }
        for (uint32_t r = 0; r < pass.resourceCount; ++r) {
            const PassResourceDecl& res = pass.resources[r];

            // Check same-version multi-write across distinct passes.
            if (IsWriteAccess(res.access)) {
                for (size_t prevIdx = 0; prevIdx < i; ++prevIdx) {
                    const TargetPassDecl& prevPass = passes[prevIdx];
                    if (!prevPass.enabled) continue;
                    for (uint32_t pr = 0; pr < prevPass.resourceCount; ++pr) {
                        const PassResourceDecl& prevRes = prevPass.resources[pr];
                        if (!IsWriteAccess(prevRes.access) || !ResourcesAlias(prevRes, res)) {
                            continue;
                        }
                        if (res.contentVersion != 0u && prevRes.contentVersion == res.contentVersion) {
                            return FailReport(ErrorCode::AlreadyExists, pass.passId, prevPass.passId, res.logicalHandle,
                                              "overlapping writes to the same target contentVersion");
                        }
                    }
                }

                // LoadOp::Load consumes the latest prior stored write (true data-flow edge).
                // First-frame LoadOp::Load without prior producer or valid imported content -> reject!
                if (res.access == PassResourceAccess::WriteAttachment && res.loadOp == AttachmentLoadOp::Load) {
                    bool hasPriorStoredWrite = false;
                    size_t lastPriorStoredWriteIdx = 0;
                    for (size_t prevIdx = 0; prevIdx < i; ++prevIdx) {
                        const TargetPassDecl& prevPass = passes[prevIdx];
                        if (!prevPass.enabled) continue;
                        for (uint32_t pr = 0; pr < prevPass.resourceCount; ++pr) {
                            const PassResourceDecl& prevRes = prevPass.resources[pr];
                            if (IsWriteAccess(prevRes.access) && ResourcesAlias(prevRes, res) &&
                                prevRes.storeOp == AttachmentStoreOp::Store) {
                                hasPriorStoredWrite = true;
                                lastPriorStoredWriteIdx = prevIdx;
                            }
                        }
                    }
                    if (hasPriorStoredWrite) {
                        rawAdj[lastPriorStoredWriteIdx][i] = true;
                    } else if (!res.hasValidImportedContent) {
                        return FailReport(ErrorCode::InvalidState, pass.passId, 0u, res.logicalHandle,
                                          "LoadOp::Load on target with no prior producer or valid imported content");
                    }
                }
            }

            if (IsReadAccess(res.access)) {
                // Find matching producer across ALL passes (earlier and later) to detect cycles & forward refs.
                bool foundEarlierProducer = false;
                size_t lastEarlierProducerIdx = 0;
                const PassResourceDecl* lastEarlierProducerDecl = nullptr;

                bool foundLaterProducer = false;
                size_t firstLaterProducerIdx = 0;

                for (size_t otherIdx = 0; otherIdx < n; ++otherIdx) {
                    if (otherIdx == i || !passes[otherIdx].enabled) continue;
                    const TargetPassDecl& otherPass = passes[otherIdx];
                    for (uint32_t orIdx = 0; orIdx < otherPass.resourceCount; ++orIdx) {
                        const PassResourceDecl& otherRes = otherPass.resources[orIdx];
                        if (!IsWriteAccess(otherRes.access) || !ResourcesAlias(otherRes, res)) {
                            continue;
                        }
                        const bool versionMatches =
                            (res.contentVersion == 0u || otherRes.contentVersion == 0u ||
                             res.contentVersion == otherRes.contentVersion);
                        if (!versionMatches) {
                            continue;
                        }
                        if (otherIdx < i) {
                            foundEarlierProducer = true;
                            lastEarlierProducerIdx = otherIdx;
                            lastEarlierProducerDecl = &otherRes;
                        } else {
                            if (!foundLaterProducer) {
                                foundLaterProducer = true;
                                firstLaterProducerIdx = otherIdx;
                            }
                        }
                    }
                }

                if (foundEarlierProducer) {
                    // Validate producer stored its content and did not leave uninitialized remainder.
                    if (lastEarlierProducerDecl->storeOp == AttachmentStoreOp::DontCare) {
                        return FailReport(ErrorCode::InvalidState, pass.passId, passes[lastEarlierProducerIdx].passId,
                                          res.logicalHandle, "pass reads content discarded by StoreOp::DontCare");
                    }
                    if (lastEarlierProducerDecl->partialWriteOnly && res.readsFullImage &&
                        !lastEarlierProducerDecl->hasValidImportedContent && !res.hasValidImportedContent) {
                        return FailReport(ErrorCode::InvalidState, pass.passId, passes[lastEarlierProducerIdx].passId,
                                          res.logicalHandle,
                                          "full-image read after partial-only write without prior initialization");
                    }
                    rawAdj[lastEarlierProducerIdx][i] = true;
                } else if (foundLaterProducer) {
                    // Forward reference or mutual dependency cycle (A reads B written later, B reads A).
                    // Never reorder passes to mask the error!
                    return FailReport(ErrorCode::CyclicDependency, pass.passId, passes[firstLaterProducerIdx].passId,
                                      res.logicalHandle,
                                      "forward reference or cross-pass cycle: reader precedes producer in frozen order");
                } else if (!res.hasValidImportedContent) {
                    return FailReport(ErrorCode::MissingDependency, pass.passId, 0u, res.logicalHandle,
                                      "pass reads target with no producer and no valid imported content");
                }
            }
        }
    }

    // Reverse liveness analysis from roots over true data-flow edges (`rawAdj`) ONLY.
    bool live[GraphPreflightReport::kMaxPasses] = {};
    size_t queue[GraphPreflightReport::kMaxPasses] = {};
    size_t qHead = 0;
    size_t qTail = 0;

    bool anyMainSurface = false;
    for (size_t i = 0; i < n; ++i) {
        if (!passes[i].enabled) continue;
        if (passes[i].writesMainSurface) {
            anyMainSurface = true;
        }
        if (passes[i].writesMainSurface || passes[i].isPersistentOutputRoot || passes[i].isReadbackPass) {
            live[i] = true;
            queue[qTail++] = i;
        }
    }

    while (qHead < qTail) {
        const size_t cur = queue[qHead++];
        for (size_t pred = 0; pred < n; ++pred) {
            if (!passes[pred].enabled || live[pred]) continue;
            if (rawAdj[pred][cur]) {
                live[pred] = true;
                queue[qTail++] = pred;
            }
        }
    }

    GraphPreflightReport report{};
    report.valid = true;
    report.firstError = ErrorCode::Ok;
    report.presentCount = anyMainSurface ? 1u : 0u;

    bool hasPrevLive = false;
    size_t prevLiveIdx = 0;
    for (size_t i = 0; i < n; ++i) {
        if (!passes[i].enabled) continue;
        if (live[i]) {
            report.livePassIds[report.livePassCount++] = passes[i].passId;
            if (hasPrevLive) {
                // Sampling, readback copy, or switching write targets cuts physical pass merge.
                bool cutsMerge = passes[i].isReadbackPass || passes[prevLiveIdx].isReadbackPass ||
                                 (passes[i].writesMainSurface != passes[prevLiveIdx].writesMainSurface);
                if (!cutsMerge) {
                    // Check if current pass reads anything produced by previous pass or writes a different target.
                    for (uint32_t r = 0; r < passes[i].resourceCount && !cutsMerge; ++r) {
                        if (IsReadAccess(passes[i].resources[r].access)) {
                            for (uint32_t pr = 0; pr < passes[prevLiveIdx].resourceCount; ++pr) {
                                if (IsWriteAccess(passes[prevLiveIdx].resources[pr].access) &&
                                    SameTargetIdentity(passes[prevLiveIdx].resources[pr], passes[i].resources[r])) {
                                    cutsMerge = true;
                                    break;
                                }
                            }
                        }
                    }
                }
                if (cutsMerge) {
                    ++report.physicalPassSplits;
                }
            }
            hasPrevLive = true;
            prevLiveIdx = i;
        } else {
            ++report.culledPassCount;
        }
    }

    return Result<GraphPreflightReport>::Success(report);
}

} // namespace nova::presentation::targets

#include "target_graph_preflight.hpp"

#include <cstdint>

namespace nova::presentation::targets {

namespace {

constexpr const char* kPreflightSource = "Targets.GraphPreflight";
constexpr uint8_t kValidAspectMask = static_cast<uint8_t>(SubresourceAspect::Color) |
                                     static_cast<uint8_t>(SubresourceAspect::Depth) |
                                     static_cast<uint8_t>(SubresourceAspect::Stencil);
constexpr uint32_t kValidUsageMask = static_cast<uint32_t>(TargetUsageFlags::ColorAttachment) |
                                     static_cast<uint32_t>(TargetUsageFlags::DepthStencilAttachment) |
                                     static_cast<uint32_t>(TargetUsageFlags::Sampled) |
                                     static_cast<uint32_t>(TargetUsageFlags::CopySrc) |
                                     static_cast<uint32_t>(TargetUsageFlags::CopyDst);

[[nodiscard]] inline Error MakeError(ErrorCode code, const char* message, uint32_t position = 0u) noexcept {
    return Error{code, StringView(kPreflightSource), StringView(message), position};
}

[[nodiscard]] inline bool IsValidAccess(PassResourceAccess access) noexcept {
    switch (access) {
        case PassResourceAccess::WriteAttachment:
        case PassResourceAccess::ReadSampled:
        case PassResourceAccess::ReadCopySrc:
        case PassResourceAccess::WriteCopyDst:
            return true;
    }
    return false;
}

[[nodiscard]] inline bool IsValidLoadOp(AttachmentLoadOp op) noexcept {
    switch (op) {
        case AttachmentLoadOp::Clear:
        case AttachmentLoadOp::Load:
        case AttachmentLoadOp::DontCare:
            return true;
    }
    return false;
}

[[nodiscard]] inline bool IsValidStoreOp(AttachmentStoreOp op) noexcept {
    switch (op) {
        case AttachmentStoreOp::Store:
        case AttachmentStoreOp::DontCare:
            return true;
    }
    return false;
}

[[nodiscard]] inline bool IsEmptyLogicalHandle(const LogicalTargetHandle& h) noexcept {
    return h.worldKey == 0u && h.slot == 0u && h.generation == 0u;
}

[[nodiscard]] inline bool IsWriteAccess(PassResourceAccess access) noexcept {
    return access == PassResourceAccess::WriteAttachment || access == PassResourceAccess::WriteCopyDst;
}

[[nodiscard]] inline bool IsReadAccess(PassResourceAccess access) noexcept {
    return access == PassResourceAccess::ReadSampled || access == PassResourceAccess::ReadCopySrc;
}

[[nodiscard]] inline bool IsCopyAccess(PassResourceAccess access) noexcept {
    return access == PassResourceAccess::ReadCopySrc || access == PassResourceAccess::WriteCopyDst;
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

// True when two declarations refer to the same physical backing storage.
// When both carry valid physical allocation IDs, identity is strictly physical
// (so double-buffered history or resized allocations do not false-alias each other).
// Otherwise (logical-only preflight before physical assignment), falls back to logical handle.
[[nodiscard]] inline bool SamePhysicalBacking(const PassResourceDecl& a, const PassResourceDecl& b) noexcept {
    if (a.physicalAllocId.IsValid() && b.physicalAllocId.IsValid()) {
        return a.physicalAllocId == b.physicalAllocId;
    }
    return a.logicalHandle.IsValid() && b.logicalHandle.IsValid() && (a.logicalHandle == b.logicalHandle);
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
    (void)secondaryPassId;
    (void)target;
    return Result<GraphPreflightReport>::Failure(MakeError(code, msg, passId));
}

// Disjoint half-open subresource box for exact multi-producer coverage tracking without dynamic allocation.
struct SubresourceBox {
    uint32_t mipStart = 0u;
    uint32_t mipEnd = 0u;
    uint32_t layerStart = 0u;
    uint32_t layerEnd = 0u;
    uint8_t aspectBit = 0u;

    [[nodiscard]] bool IntersectsRange(const SubresourceRange& r) const noexcept {
        if ((static_cast<uint8_t>(r.aspects) & aspectBit) == 0u) {
            return false;
        }
        const uint32_t rMipEnd = r.baseMip + r.mipCount;
        const uint32_t rLayerEnd = r.baseLayer + r.layerCount;
        return mipStart < rMipEnd && r.baseMip < mipEnd && layerStart < rLayerEnd && r.baseLayer < layerEnd;
    }

    [[nodiscard]] bool IntersectsBoth(const SubresourceRange& a, const SubresourceRange& b) const noexcept {
        if ((static_cast<uint8_t>(a.aspects) & static_cast<uint8_t>(b.aspects) & aspectBit) == 0u) {
            return false;
        }
        const uint32_t aMipEnd = a.baseMip + a.mipCount;
        const uint32_t bMipEnd = b.baseMip + b.mipCount;
        const uint32_t aLayerEnd = a.baseLayer + a.layerCount;
        const uint32_t bLayerEnd = b.baseLayer + b.layerCount;
        const uint32_t maxMipStart = (mipStart > a.baseMip ? (mipStart > b.baseMip ? mipStart : b.baseMip)
                                                           : (a.baseMip > b.baseMip ? a.baseMip : b.baseMip));
        const uint32_t minMipEnd =
            (mipEnd < aMipEnd ? (mipEnd < bMipEnd ? mipEnd : bMipEnd) : (aMipEnd < bMipEnd ? aMipEnd : bMipEnd));
        if (maxMipStart >= minMipEnd) {
            return false;
        }
        const uint32_t maxLayerStart =
            (layerStart > a.baseLayer ? (layerStart > b.baseLayer ? layerStart : b.baseLayer)
                                      : (a.baseLayer > b.baseLayer ? a.baseLayer : b.baseLayer));
        const uint32_t minLayerEnd =
            (layerEnd < aLayerEnd ? (layerEnd < bLayerEnd ? layerEnd : bLayerEnd)
                                  : (aLayerEnd < bLayerEnd ? aLayerEnd : bLayerEnd));
        return maxLayerStart < minLayerEnd;
    }
};

struct UncoveredSubresources {
    static constexpr size_t kMaxBoxes = 128u;

    FixedArray<SubresourceBox, kMaxBoxes> boxes{};
    size_t count = 0u;

    void InitFrom(const SubresourceRange& r) noexcept {
        count = 0u;
        const uint32_t mipEnd = r.baseMip + r.mipCount;
        const uint32_t layerEnd = r.baseLayer + r.layerCount;
        const uint8_t mask = static_cast<uint8_t>(r.aspects);
        constexpr uint8_t kAspectBits[3] = {
            static_cast<uint8_t>(SubresourceAspect::Color),
            static_cast<uint8_t>(SubresourceAspect::Depth),
            static_cast<uint8_t>(SubresourceAspect::Stencil),
        };
        for (size_t a = 0u; a < 3u; ++a) {
            if ((mask & kAspectBits[a]) != 0u) {
                boxes[count++] = SubresourceBox{r.baseMip, mipEnd, r.baseLayer, layerEnd, kAspectBits[a]};
            }
        }
    }

    [[nodiscard]] bool IsEmpty() const noexcept { return count == 0u; }

    [[nodiscard]] bool Intersects(const SubresourceRange& r) const noexcept {
        for (size_t i = 0u; i < count; ++i) {
            if (boxes[i].IntersectsRange(r)) {
                return true;
            }
        }
        return false;
    }

    [[nodiscard]] bool IntersectsBoth(const SubresourceRange& a, const SubresourceRange& b) const noexcept {
        for (size_t i = 0u; i < count; ++i) {
            if (boxes[i].IntersectsBoth(a, b)) {
                return true;
            }
        }
        return false;
    }

    // Subtracts `r` from all uncovered boxes. Returns false on fixed-buffer overflow.
    [[nodiscard]] bool Subtract(const SubresourceRange& r) noexcept {
        FixedArray<SubresourceBox, kMaxBoxes> next{};
        size_t nextCount = 0u;
        const uint32_t rMipEnd = r.baseMip + r.mipCount;
        const uint32_t rLayerEnd = r.baseLayer + r.layerCount;

        auto tryEmit = [&](SubresourceBox b) noexcept -> bool {
            if (nextCount >= kMaxBoxes) {
                return false;
            }
            next[nextCount++] = b;
            return true;
        };

        for (size_t i = 0u; i < count; ++i) {
            const SubresourceBox& b = boxes[i];
            if (!b.IntersectsRange(r)) {
                if (!tryEmit(b)) {
                    return false;
                }
                continue;
            }
            const uint32_t ix0 = b.mipStart > r.baseMip ? b.mipStart : r.baseMip;
            const uint32_t ix1 = b.mipEnd < rMipEnd ? b.mipEnd : rMipEnd;
            const uint32_t iy0 = b.layerStart > r.baseLayer ? b.layerStart : r.baseLayer;
            const uint32_t iy1 = b.layerEnd < rLayerEnd ? b.layerEnd : rLayerEnd;

            if (b.mipStart < ix0) {
                if (!tryEmit(SubresourceBox{b.mipStart, ix0, b.layerStart, b.layerEnd, b.aspectBit})) {
                    return false;
                }
            }
            if (ix1 < b.mipEnd) {
                if (!tryEmit(SubresourceBox{ix1, b.mipEnd, b.layerStart, b.layerEnd, b.aspectBit})) {
                    return false;
                }
            }
            if (b.layerStart < iy0) {
                if (!tryEmit(SubresourceBox{ix0, ix1, b.layerStart, iy0, b.aspectBit})) {
                    return false;
                }
            }
            if (iy1 < b.layerEnd) {
                if (!tryEmit(SubresourceBox{ix0, ix1, iy1, b.layerEnd, b.aspectBit})) {
                    return false;
                }
            }
        }

        for (size_t i = 0u; i < nextCount; ++i) {
            boxes[i] = next[i];
        }
        count = nextCount;
        return true;
    }
};

[[nodiscard]] bool PassesHaveCompatibleWriteTargets(const TargetPassDecl& prev, const TargetPassDecl& cur) noexcept {
    // Any copy access or differing write attachment set or incompatible load/store op cuts physical pass merge.
    for (uint32_t pr = 0u; pr < prev.resourceCount; ++pr) {
        const PassResourceDecl& pRes = prev.resources[pr];
        if (IsCopyAccess(pRes.access)) {
            return false;
        }
        if (!IsWriteAccess(pRes.access)) {
            continue;
        }
        bool matchedInCur = false;
        for (uint32_t r = 0u; r < cur.resourceCount; ++r) {
            const PassResourceDecl& cRes = cur.resources[r];
            if (IsWriteAccess(cRes.access) && SameTargetIdentity(pRes, cRes) && pRes.subresource == cRes.subresource) {
                if (pRes.storeOp == AttachmentStoreOp::DontCare || cRes.loadOp == AttachmentLoadOp::Clear) {
                    return false;
                }
                matchedInCur = true;
                break;
            }
        }
        if (!matchedInCur) {
            return false;
        }
    }
    for (uint32_t r = 0u; r < cur.resourceCount; ++r) {
        const PassResourceDecl& cRes = cur.resources[r];
        if (IsCopyAccess(cRes.access)) {
            return false;
        }
        if (!IsWriteAccess(cRes.access)) {
            continue;
        }
        bool matchedInPrev = false;
        for (uint32_t pr = 0u; pr < prev.resourceCount; ++pr) {
            const PassResourceDecl& pRes = prev.resources[pr];
            if (IsWriteAccess(pRes.access) && SameTargetIdentity(pRes, cRes) && pRes.subresource == cRes.subresource) {
                matchedInPrev = true;
                break;
            }
        }
        if (!matchedInPrev) {
            return false;
        }
    }
    return true;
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
            if (!IsEmptyLogicalHandle(res.logicalHandle) && !res.logicalHandle.IsValid()) {
                return FailReport(ErrorCode::InvalidHandle, pass.passId, 0u, res.logicalHandle,
                                  "partially initialized LogicalTargetHandle");
            }
            if (!res.logicalHandle.IsValid() && !res.physicalAllocId.IsValid()) {
                return FailReport(ErrorCode::InvalidHandle, pass.passId, 0u, res.logicalHandle,
                                  "pass resource has neither valid logical handle nor physical allocation");
            }
            if (!res.subresource.IsValid() ||
                (static_cast<uint8_t>(res.subresource.aspects) & ~kValidAspectMask) != 0u) {
                return FailReport(ErrorCode::InvalidArgument, pass.passId, 0u, res.logicalHandle,
                                  "pass resource has invalid subresource range");
            }
            if (!IsValidAccess(res.access) || !IsValidLoadOp(res.loadOp) || !IsValidStoreOp(res.storeOp) ||
                (static_cast<uint32_t>(res.declaredTargetUsage) & ~kValidUsageMask) != 0u) {
                return FailReport(ErrorCode::InvalidArgument, pass.passId, 0u, res.logicalHandle,
                                  "pass resource has invalid access, load/store op, or usage bitmask");
            }
            if (res.deviceEpoch != currentDeviceEpoch) {
                return FailReport(ErrorCode::DeviceLost, pass.passId, 0u, res.logicalHandle,
                                  "pass resource deviceEpoch mismatches current device epoch");
            }
            if (!HasRequiredUsage(res)) {
                return FailReport(ErrorCode::InvalidState, pass.passId, 0u, res.logicalHandle,
                                  "target missing required usage flag for pass resource access");
            }

            // Reject stale/conflicting LogicalTargetHandle generation for the same (worldKey, slot)
            // anywhere within this frozen frame graph.
            if (res.logicalHandle.IsValid()) {
                for (uint32_t q = 0; q < r; ++q) {
                    const PassResourceDecl& prevRes = pass.resources[q];
                    if (prevRes.logicalHandle.IsValid() &&
                        prevRes.logicalHandle.worldKey == res.logicalHandle.worldKey &&
                        prevRes.logicalHandle.slot == res.logicalHandle.slot &&
                        prevRes.logicalHandle.generation != res.logicalHandle.generation) {
                        return FailReport(ErrorCode::InvalidHandle, pass.passId, pass.passId, res.logicalHandle,
                                          "stale or conflicting LogicalTargetHandle generation in same pass");
                    }
                }
                for (size_t prevPassIdx = 0; prevPassIdx < i; ++prevPassIdx) {
                    const TargetPassDecl& prevPass = passes[prevPassIdx];
                    if (!prevPass.enabled) {
                        continue;
                    }
                    for (uint32_t pr = 0; pr < prevPass.resourceCount; ++pr) {
                        const PassResourceDecl& prevRes = prevPass.resources[pr];
                        if (prevRes.logicalHandle.IsValid() &&
                            prevRes.logicalHandle.worldKey == res.logicalHandle.worldKey &&
                            prevRes.logicalHandle.slot == res.logicalHandle.slot &&
                            prevRes.logicalHandle.generation != res.logicalHandle.generation) {
                            return FailReport(ErrorCode::InvalidHandle, pass.passId, prevPass.passId, res.logicalHandle,
                                              "stale or conflicting LogicalTargetHandle generation across passes");
                        }
                    }
                }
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
    // and check multi-write, LoadOp::Load, forward refs, discarded reads, clobbered versions,
    // mismatched physical bindings, partial-write full reads, and cross-pass/multi-hop cycles.
    // Note: WAR and non-Load WAW ordering edges constrain execution order only when BOTH endpoints
    // are live; they MUST NOT be traversed by reverse liveness BFS (otherwise dead readers/writers
    // before a Clear overwrite are falsely kept alive).
    bool rawAdj[GraphPreflightReport::kMaxPasses][GraphPreflightReport::kMaxPasses] = {};
    bool writeFullyInitialized[GraphPreflightReport::kMaxPasses][TargetPassDecl::kMaxResourcesPerPass] = {};

    for (size_t i = 0; i < n; ++i) {
        const TargetPassDecl& pass = passes[i];
        if (!pass.enabled) {
            continue;
        }
        for (uint32_t r = 0; r < pass.resourceCount; ++r) {
            const PassResourceDecl& res = pass.resources[r];

            // Check same-version multi-write across distinct passes and LoadOp::Load coverage.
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

                // LoadOp::Load consumes the latest prior write(s) on the same physical backing covering `res.subresource`.
                // Rejects uninitialized first-frame Load AND Load after an intervening StoreOp::DontCare overwrite!
                bool loadSourcesFullyInitialized = true;
                if (res.access == PassResourceAccess::WriteAttachment && res.loadOp == AttachmentLoadOp::Load) {
                    UncoveredSubresources uncovered{};
                    uncovered.InitFrom(res.subresource);

                    for (size_t rev = i; rev > 0u && !uncovered.IsEmpty(); --rev) {
                        const size_t prevIdx = rev - 1u;
                        const TargetPassDecl& prevPass = passes[prevIdx];
                        if (!prevPass.enabled) continue;
                        for (uint32_t pr = 0; pr < prevPass.resourceCount && !uncovered.IsEmpty(); ++pr) {
                            const PassResourceDecl& prevRes = prevPass.resources[pr];
                            if (!IsWriteAccess(prevRes.access) || !SamePhysicalBacking(prevRes, res)) {
                                continue;
                            }
                            if (!uncovered.Intersects(prevRes.subresource)) {
                                continue;
                            }
                            if (prevRes.storeOp == AttachmentStoreOp::DontCare) {
                                return FailReport(ErrorCode::InvalidState, pass.passId, prevPass.passId,
                                                  res.logicalHandle,
                                                  "LoadOp::Load on target content discarded by StoreOp::DontCare");
                            }
                            if (!writeFullyInitialized[prevIdx][pr]) {
                                loadSourcesFullyInitialized = false;
                            }
                            rawAdj[prevIdx][i] = true;
                            if (!uncovered.Subtract(prevRes.subresource)) {
                                return FailReport(ErrorCode::OutOfCapacity, pass.passId, prevPass.passId,
                                                  res.logicalHandle,
                                                  "subresource coverage tracking exceeded fixed capacity");
                            }
                        }
                    }

                    if (!uncovered.IsEmpty() && !res.hasValidImportedContent) {
                        return FailReport(ErrorCode::InvalidState, pass.passId, 0u, res.logicalHandle,
                                          "LoadOp::Load on target with no prior producer or valid imported content");
                    }
                }

                if (!res.partialWriteOnly || res.hasValidImportedContent) {
                    writeFullyInitialized[i][r] = true;
                } else if (res.access == PassResourceAccess::WriteAttachment && res.loadOp == AttachmentLoadOp::Load) {
                    writeFullyInitialized[i][r] = loadSourcesFullyInitialized;
                } else {
                    writeFullyInitialized[i][r] = false;
                }
            }

            if (IsReadAccess(res.access)) {
                // Step 1: Reject any later write with the exact same non-zero contentVersion overlapping `res`
                // (always a forward reference or cycle in frozen pass order).
                if (res.contentVersion != 0u) {
                    for (size_t otherIdx = i + 1u; otherIdx < n; ++otherIdx) {
                        const TargetPassDecl& otherPass = passes[otherIdx];
                        if (!otherPass.enabled) continue;
                        for (uint32_t orIdx = 0; orIdx < otherPass.resourceCount; ++orIdx) {
                            const PassResourceDecl& otherRes = otherPass.resources[orIdx];
                            if (!IsWriteAccess(otherRes.access) || !ResourcesAlias(otherRes, res)) {
                                continue;
                            }
                            if (otherRes.contentVersion == res.contentVersion) {
                                if (!SamePhysicalBacking(otherRes, res)) {
                                    return FailReport(
                                        ErrorCode::StaleLease, pass.passId, otherPass.passId, res.logicalHandle,
                                        "read physicalAllocId mismatches writer for same logical target and contentVersion");
                                }
                                return FailReport(
                                    ErrorCode::CyclicDependency, pass.passId, otherPass.passId, res.logicalHandle,
                                    "forward reference or cross-pass cycle: reader precedes producer in frozen order");
                            }
                        }
                    }
                }

                // Step 2: Walk earlier writes in reverse pass order to resolve exact multi-subresource producers,
                // catch discarded StoreOp::DontCare, clobbered versions, mismatched physical bindings, and partial writes.
                UncoveredSubresources uncovered{};
                uncovered.InitFrom(res.subresource);

                for (size_t rev = i; rev > 0u && !uncovered.IsEmpty(); --rev) {
                    const size_t prevIdx = rev - 1u;
                    const TargetPassDecl& prevPass = passes[prevIdx];
                    if (!prevPass.enabled) continue;
                    for (uint32_t pr = 0; pr < prevPass.resourceCount && !uncovered.IsEmpty(); ++pr) {
                        const PassResourceDecl& prevRes = prevPass.resources[pr];
                        if (!IsWriteAccess(prevRes.access) || !ResourcesAlias(prevRes, res)) {
                            continue;
                        }
                        if (!uncovered.Intersects(prevRes.subresource)) {
                            continue;
                        }

                        const bool sameBacking = SamePhysicalBacking(prevRes, res);
                        const bool exactSameVersion =
                            (res.contentVersion != 0u && prevRes.contentVersion == res.contentVersion);
                        if (!sameBacking) {
                            // Distinct physical allocations for the same logical handle: only an error if they
                            // claim the exact same non-zero contentVersion (stale/mismatched physical binding).
                            if (exactSameVersion) {
                                return FailReport(
                                    ErrorCode::StaleLease, pass.passId, prevPass.passId, res.logicalHandle,
                                    "read physicalAllocId mismatches producer for same logical target and contentVersion");
                            }
                            continue;
                        }

                        const bool versionMatches =
                            (res.contentVersion == 0u || prevRes.contentVersion == 0u || exactSameVersion);
                        if (!versionMatches) {
                            // Same physical backing was overwritten by `prevRes` with a different non-zero version.
                            // If `res` relies on imported content or an even earlier producer of `res.contentVersion`,
                            // that content was clobbered before this read.
                            if (res.hasValidImportedContent) {
                                return FailReport(ErrorCode::VersionMismatch, pass.passId, prevPass.passId,
                                                  res.logicalHandle,
                                                  "imported target contentVersion was overwritten before read");
                            }
                            for (size_t earlierIdx = 0u; earlierIdx < prevIdx; ++earlierIdx) {
                                const TargetPassDecl& earlierPass = passes[earlierIdx];
                                if (!earlierPass.enabled) continue;
                                for (uint32_t er = 0u; er < earlierPass.resourceCount; ++er) {
                                    const PassResourceDecl& earlierRes = earlierPass.resources[er];
                                    if (!IsWriteAccess(earlierRes.access) || !SamePhysicalBacking(earlierRes, res)) {
                                        continue;
                                    }
                                    if (earlierRes.contentVersion == res.contentVersion &&
                                        uncovered.IntersectsBoth(prevRes.subresource, earlierRes.subresource)) {
                                        return FailReport(
                                            ErrorCode::VersionMismatch, pass.passId, prevPass.passId, res.logicalHandle,
                                            "target contentVersion was overwritten by a later pass before read");
                                    }
                                }
                            }
                            continue;
                        }

                        if (prevRes.storeOp == AttachmentStoreOp::DontCare) {
                            return FailReport(ErrorCode::InvalidState, pass.passId, prevPass.passId, res.logicalHandle,
                                              "pass reads content discarded by StoreOp::DontCare");
                        }
                        if (res.readsFullImage && !writeFullyInitialized[prevIdx][pr] && !res.hasValidImportedContent) {
                            return FailReport(ErrorCode::InvalidState, pass.passId, prevPass.passId, res.logicalHandle,
                                              "full-image read after partial-only write without prior initialization");
                        }

                        rawAdj[prevIdx][i] = true;
                        if (!uncovered.Subtract(prevRes.subresource)) {
                            return FailReport(ErrorCode::OutOfCapacity, pass.passId, prevPass.passId, res.logicalHandle,
                                              "subresource coverage tracking exceeded fixed capacity");
                        }
                    }
                }

                // Step 3: Any subresource still uncovered after scanning earlier passes must not reference a later
                // writer (forward ref / cycle) and must be backed by valid imported content.
                if (!uncovered.IsEmpty()) {
                    for (size_t otherIdx = i + 1u; otherIdx < n; ++otherIdx) {
                        const TargetPassDecl& otherPass = passes[otherIdx];
                        if (!otherPass.enabled) continue;
                        for (uint32_t orIdx = 0; orIdx < otherPass.resourceCount; ++orIdx) {
                            const PassResourceDecl& otherRes = otherPass.resources[orIdx];
                            if (!IsWriteAccess(otherRes.access) || !SamePhysicalBacking(otherRes, res)) {
                                continue;
                            }
                            const bool versionMatches =
                                (res.contentVersion == 0u || otherRes.contentVersion == 0u ||
                                 res.contentVersion == otherRes.contentVersion);
                            if (!versionMatches) {
                                continue;
                            }
                            if (uncovered.Intersects(otherRes.subresource)) {
                                return FailReport(
                                    ErrorCode::CyclicDependency, pass.passId, otherPass.passId, res.logicalHandle,
                                    "forward reference or cross-pass cycle: reader precedes producer in frozen order");
                            }
                        }
                    }

                    if (!res.hasValidImportedContent) {
                        return FailReport(ErrorCode::MissingDependency, pass.passId, 0u, res.logicalHandle,
                                          "pass reads target with no producer and no valid imported content");
                    }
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
                // Sampling, readback copy, switching write targets, or incompatible load/store ops
                // cuts physical pass merge.
                bool cutsMerge = passes[i].isReadbackPass || passes[prevLiveIdx].isReadbackPass ||
                                 (passes[i].writesMainSurface != passes[prevLiveIdx].writesMainSurface) ||
                                 !PassesHaveCompatibleWriteTargets(passes[prevLiveIdx], passes[i]);
                if (!cutsMerge) {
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

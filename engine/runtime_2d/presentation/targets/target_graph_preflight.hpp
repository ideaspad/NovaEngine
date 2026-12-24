#pragma once

#include <cstddef>
#include <cstdint>

#include "sequence/error.hpp"
#include "sequence/fixed_array.hpp"
#include "sequence/span.hpp"
#include "target_types.hpp"

namespace nova::presentation::targets {

enum class PassResourceAccess : uint8_t {
    WriteAttachment = 0,
    ReadSampled = 1,
    ReadCopySrc = 2,
    WriteCopyDst = 3,
};

enum class AttachmentLoadOp : uint8_t {
    Clear = 0,
    Load = 1,
    DontCare = 2,
};

enum class AttachmentStoreOp : uint8_t {
    Store = 0,
    DontCare = 1,
};

// One resource access declared by a logical render/copy pass (target-backends.md §3).
struct PassResourceDecl {
    LogicalTargetHandle logicalHandle{};
    PhysicalAllocationId physicalAllocId{};
    uint64_t contentVersion = 0u;
    uint32_t deviceEpoch = 0u;
    SubresourceRange subresource{};
    PassResourceAccess access = PassResourceAccess::ReadSampled;
    AttachmentLoadOp loadOp = AttachmentLoadOp::Clear;
    AttachmentStoreOp storeOp = AttachmentStoreOp::Store;
    TargetUsageFlags declaredTargetUsage = TargetUsageFlags::None;
    bool hasValidImportedContent = false;
    bool partialWriteOnly = false;
    bool readsFullImage = true;
};

// One logical pass in frozen frame order (camera-target.md §5).
struct TargetPassDecl {
    static constexpr size_t kMaxResourcesPerPass = 16;

    uint32_t passId = 0u;
    bool enabled = true;
    bool writesMainSurface = false;
    bool isReadbackPass = false;
    bool isPersistentOutputRoot = false;
    FixedArray<PassResourceDecl, kMaxResourcesPerPass> resources{};
    uint32_t resourceCount = 0u;

    [[nodiscard]] bool TryAddResource(const PassResourceDecl& decl) noexcept {
        if (resourceCount >= kMaxResourcesPerPass) {
            return false;
        }
        resources[resourceCount++] = decl;
        return true;
    }
};

// Full preflight report produced BEFORE any GPU command recording or upload (V13).
struct GraphPreflightReport {
    static constexpr size_t kMaxPasses = 32;

    bool valid = false;
    ErrorCode firstError = ErrorCode::Ok;
    uint32_t offendingPassId = 0u;
    uint32_t secondaryPassId = 0u;
    LogicalTargetHandle offendingTarget{};
    const char* diagnostic = "";

    uint32_t livePassCount = 0u;
    FixedArray<uint32_t, kMaxPasses> livePassIds{};
    uint32_t culledPassCount = 0u;
    uint32_t presentCount = 0u;      // 0 for offscreen/readback-only frames; 1 for main surface frames
    uint32_t physicalPassSplits = 0u;
};

// Validates ALL enabled passes in frozen order before liveness culling:
// - Rejects invalid/empty/partially-initialized handles, stale/conflicting handle generations,
//   epoch mismatch, invalid enum/bitmask values, and missing declared usage flags.
// - Rejects same-pass feedback loops by logical handle OR physical allocation aliasing.
// - Rejects cross-pass cycles, multi-hop cycles, and partial/full forward references without reordering passes.
// - Rejects uninitialized first-frame Load, reading/loading discarded StoreOp::DontCare content,
//   reading clobbered/stale contentVersion or mismatched physical allocations, and reading full image
//   after partial-only uninitialized write.
// - Preserves full multi-subresource readback and persistent-output producer chains via reverse liveness analysis.
[[nodiscard]] Result<GraphPreflightReport> PreflightTargetGraph(Span<const TargetPassDecl> passes,
                                                                uint32_t currentDeviceEpoch) noexcept;

} // namespace nova::presentation::targets

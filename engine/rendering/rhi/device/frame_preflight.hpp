#pragma once

#include "device/handles.hpp"
#include "device/rhi_types.hpp"
#include "sequence/error.hpp"
#include "sequence/span.hpp"
#include "text/string_view.hpp"

namespace nova::rhi {

class CommandBuffer;

// Ordered planned upload declaration for whole-frame preflight validation
// (RHI §7.3). CPU buffer writes execute prior to their segment's Submit;
// in-stream copies execute at their recorded command byte offset.
struct PlannedUploadDesc {
    u32 segmentIndex = 0;
    u32 uploadIndex = 0;
    // kInvalidIndex32 means CPU WriteBuffer before segment Submit (consumes
    // UploadRing); otherwise byte offset of the in-stream copy command.
    u32 commandByteOffset = kInvalidIndex32;
    ResourceKind kind = ResourceKind::Buffer;
    u64 handleRaw = 0;
    u64 byteOffset = 0;
    u64 byteSize = 0;
    u32 mipLevel = 0;
    u32 arrayLayer = 0;
    Origin3D origin{};
    Extent3D extent{};
    u32 bytesPerRow = 0;
    u32 rowsPerImage = 0;
};

struct PlannedSegmentDesc {
    const CommandBuffer* commandBuffer = nullptr;
    u32 logicalPassId = 0;
};

struct FramePreflightRequest {
    u64 frameId = 0;
    u32 expectedEpoch = 0;
    Span<const PlannedSegmentDesc> segments;
    Span<const PlannedUploadDesc> uploads;
};

struct FramePreflightError {
    ErrorCode code = ErrorCode::Ok;
    u64 frameId = 0;
    u32 segmentIndex = kInvalidIndex32;
    u32 logicalPassId = kInvalidIndex32;
    u32 commandByteOffset = kInvalidIndex32;
    u32 uploadIndex = kInvalidIndex32;
    ResourceKind resourceKind = ResourceKind::Buffer;
    u64 resourceHandle = 0;
    StringView message;
};

struct FramePreflightResult {
    bool ok = false;
    u64 reservationId = 0;
    u32 epoch = 0;
    u32 segmentCount = 0;
    u64 reservedUploadBytes = 0;
    FramePreflightError firstError{};
};

struct FramePreflightBudget {
    u64 cpuBufferUploadBytes = 0;
    u64 alignedCpuBufferUploadBytes = 0;
    u64 inStreamBufferCopyBytes = 0;
    u64 textureUploadBytes = 0;
    u64 totalUploadBytes = 0;
};

[[nodiscard]] constexpr bool CheckedAddU64(u64 a, u64 b, u64& out) noexcept {
    if (b > UINT64_MAX - a) {
        return false;
    }
    out = a + b;
    return true;
}

[[nodiscard]] constexpr bool CheckedAlignUpU64(u64 value, u64 alignment, u64& outAligned) noexcept {
    if (alignment == 0u || (alignment & (alignment - 1u)) != 0u) {
        return false;
    }
    const u64 mask = alignment - 1u;
    if (value > UINT64_MAX - mask) {
        return false;
    }
    outAligned = (value + mask) & ~mask;
    return true;
}

[[nodiscard]] constexpr bool CheckPreflightBufferRange(u64 byteOffset, u64 byteSize) noexcept {
    return byteOffset <= UINT64_MAX - byteSize;
}

[[nodiscard]] constexpr bool CheckPreflightTextureUploadBytes(const PlannedUploadDesc& upload,
                                                              u64& outBytes) noexcept {
    if (upload.origin.x > UINT32_MAX - upload.extent.width ||
        upload.origin.y > UINT32_MAX - upload.extent.height ||
        upload.origin.z > UINT32_MAX - upload.extent.depth) {
        return false;
    }
    if (upload.bytesPerRow == 0u || upload.rowsPerImage == 0u || upload.extent.depth == 0u) {
        outBytes = 0u;
        return true;
    }
    const u64 sliceBytes = static_cast<u64>(upload.bytesPerRow) * static_cast<u64>(upload.rowsPerImage);
    if (sliceBytes > UINT64_MAX / static_cast<u64>(upload.extent.depth)) {
        return false;
    }
    outBytes = sliceBytes * static_cast<u64>(upload.extent.depth);
    return true;
}

[[nodiscard]] inline Result<FramePreflightBudget> ComputeFramePreflightBudget(
        Span<const PlannedUploadDesc> uploads, u64 cpuUploadAlignment = 1u,
        u32* outFailingIndex = nullptr) noexcept {
    if (outFailingIndex != nullptr) {
        *outFailingIndex = kInvalidIndex32;
    }
    if (uploads.Size() != 0u && uploads.Data() == nullptr) {
        return Result<FramePreflightBudget>::Failure(NOVA_RHI_MAKE_ERROR(
                ErrorCode::InvalidArgument, "RHI.Preflight", "non-empty uploads span has null data", 0u));
    }
    if (cpuUploadAlignment == 0u || (cpuUploadAlignment & (cpuUploadAlignment - 1u)) != 0u) {
        return Result<FramePreflightBudget>::Failure(NOVA_RHI_MAKE_ERROR(
                ErrorCode::InvalidAlignment, "RHI.Preflight", "cpu upload alignment must be a power of two", 0u));
    }
    FramePreflightBudget budget{};
    for (size_t i = 0; i < uploads.Size(); ++i) {
        const PlannedUploadDesc& up = uploads[i];
        if (up.kind == ResourceKind::Buffer) {
            if (!CheckPreflightBufferRange(up.byteOffset, up.byteSize)) {
                if (outFailingIndex != nullptr) {
                    *outFailingIndex = static_cast<u32>(i);
                }
                return Result<FramePreflightBudget>::Failure(NOVA_RHI_MAKE_ERROR(
                        ErrorCode::OutOfCapacity, "RHI.Preflight", "planned buffer upload offset + size overflow",
                        static_cast<u32>(i + 1u)));
            }
            if (up.commandByteOffset == kInvalidIndex32) {
                if (up.byteSize > 0u) {
                    u64 alignedBytes = 0u;
                    if (!CheckedAlignUpU64(up.byteSize, cpuUploadAlignment, alignedBytes) ||
                        !CheckedAddU64(budget.cpuBufferUploadBytes, up.byteSize, budget.cpuBufferUploadBytes) ||
                        !CheckedAddU64(budget.alignedCpuBufferUploadBytes, alignedBytes,
                                       budget.alignedCpuBufferUploadBytes) ||
                        !CheckedAddU64(budget.totalUploadBytes, up.byteSize, budget.totalUploadBytes)) {
                        if (outFailingIndex != nullptr) {
                            *outFailingIndex = static_cast<u32>(i);
                        }
                        return Result<FramePreflightBudget>::Failure(NOVA_RHI_MAKE_ERROR(
                                ErrorCode::OutOfCapacity, "RHI.Preflight", "planned cpu upload budget overflow",
                                static_cast<u32>(i + 1u)));
                    }
                }
            } else if (up.byteSize > 0u) {
                if (!CheckedAddU64(budget.inStreamBufferCopyBytes, up.byteSize, budget.inStreamBufferCopyBytes) ||
                    !CheckedAddU64(budget.totalUploadBytes, up.byteSize, budget.totalUploadBytes)) {
                    if (outFailingIndex != nullptr) {
                        *outFailingIndex = static_cast<u32>(i);
                    }
                    return Result<FramePreflightBudget>::Failure(NOVA_RHI_MAKE_ERROR(
                            ErrorCode::OutOfCapacity, "RHI.Preflight", "planned in-stream buffer copy budget overflow",
                            static_cast<u32>(i + 1u)));
                }
            }
        } else if (up.kind == ResourceKind::Texture) {
            u64 texBytes = 0u;
            if (!CheckPreflightTextureUploadBytes(up, texBytes) ||
                !CheckedAddU64(budget.textureUploadBytes, texBytes, budget.textureUploadBytes) ||
                !CheckedAddU64(budget.totalUploadBytes, texBytes, budget.totalUploadBytes)) {
                if (outFailingIndex != nullptr) {
                    *outFailingIndex = static_cast<u32>(i);
                }
                return Result<FramePreflightBudget>::Failure(NOVA_RHI_MAKE_ERROR(
                        ErrorCode::OutOfCapacity, "RHI.Preflight", "planned texture upload budget overflow",
                        static_cast<u32>(i + 1u)));
            }
        }
    }
    return Result<FramePreflightBudget>::Success(budget);
}

// Non-virtual device-paired whole-frame preflight entry (preserves IDevice
// vtable while allowing RenderCore/Runtime2D to validate all segments before
// the first device write).
struct DevicePreflightHandle {
    void* context = nullptr;
    u32 epoch = 0;
    Result<FramePreflightResult> (*preflight)(void* context, const FramePreflightRequest& request) noexcept = nullptr;
    void (*releaseReservation)(void* context, u64 reservationId) noexcept = nullptr;

    [[nodiscard]] constexpr bool IsValid() const noexcept {
        return context != nullptr && epoch != 0u && epoch <= kHandleEpochMask && preflight != nullptr &&
               releaseReservation != nullptr;
    }

    [[nodiscard]] Result<FramePreflightResult> Preflight(const FramePreflightRequest& request) const noexcept {
        if (!IsValid()) {
            return Result<FramePreflightResult>::Failure(NOVA_RHI_MAKE_ERROR(
                    ErrorCode::InvalidState, "RHI.Preflight", "preflight handle is not bound to a device", 0u));
        }
        if (request.expectedEpoch == 0u || request.expectedEpoch != epoch) {
            return Result<FramePreflightResult>::Failure(NOVA_RHI_MAKE_ERROR(
                    ErrorCode::CrossContext, "RHI.Preflight",
                    "preflight handle belongs to a different device epoch", 0u));
        }
        if (request.segments.Size() != 0u && request.segments.Data() == nullptr) {
            return Result<FramePreflightResult>::Failure(NOVA_RHI_MAKE_ERROR(
                    ErrorCode::InvalidArgument, "RHI.Preflight", "non-empty segments span has null data", 0u));
        }
        if (request.uploads.Size() != 0u && request.uploads.Data() == nullptr) {
            return Result<FramePreflightResult>::Failure(NOVA_RHI_MAKE_ERROR(
                    ErrorCode::InvalidArgument, "RHI.Preflight", "non-empty uploads span has null data", 0u));
        }
        if (request.segments.Size() > static_cast<size_t>(UINT32_MAX)) {
            return Result<FramePreflightResult>::Failure(NOVA_RHI_MAKE_ERROR(
                    ErrorCode::OutOfCapacity, "RHI.Preflight", "preflight segment count exceeds u32 limit", 0u));
        }
        u32 failingUploadIdx = kInvalidIndex32;
        const Result<FramePreflightBudget> budget =
                ComputeFramePreflightBudget(request.uploads, 1u, &failingUploadIdx);
        if (budget.IsErr()) {
            FramePreflightResult failed{};
            failed.ok = false;
            failed.epoch = epoch;
            failed.segmentCount = static_cast<u32>(request.segments.Size());
            failed.firstError.code = budget.Code();
            failed.firstError.frameId = request.frameId;
            if (failingUploadIdx != kInvalidIndex32 && failingUploadIdx < request.uploads.Size()) {
                const PlannedUploadDesc& up = request.uploads[failingUploadIdx];
                failed.firstError.segmentIndex = up.segmentIndex;
                failed.firstError.uploadIndex = up.uploadIndex;
                failed.firstError.resourceKind = up.kind;
                failed.firstError.resourceHandle = up.handleRaw;
            }
#if !(defined(NOVA_SHIPPING) && NOVA_SHIPPING)
            failed.firstError.message = budget.GetError().message;
#endif
            return Result<FramePreflightResult>::Success(failed);
        }
        const Result<FramePreflightResult> res = preflight(context, request);
        if (res.IsOk() && res.Value().ok && (res.Value().epoch != epoch || res.Value().reservationId == 0u)) {
            return Result<FramePreflightResult>::Failure(NOVA_RHI_MAKE_ERROR(
                    ErrorCode::InvalidState, "RHI.Preflight",
                    "preflight callback returned an inconsistent reservation", 0u));
        }
        return res;
    }

    void Release(u64 reservationId) const noexcept {
        if (IsValid() && reservationId != 0) {
            releaseReservation(context, reservationId);
        }
    }
};

} // namespace nova::rhi

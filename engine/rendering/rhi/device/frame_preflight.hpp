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

// Non-virtual device-paired whole-frame preflight entry (preserves IDevice
// vtable while allowing RenderCore/Runtime2D to validate all segments before
// the first device write).
struct DevicePreflightHandle {
    void* context = nullptr;
    u32 epoch = 0;
    Result<FramePreflightResult> (*preflight)(void* context, const FramePreflightRequest& request) noexcept = nullptr;
    void (*releaseReservation)(void* context, u64 reservationId) noexcept = nullptr;

    [[nodiscard]] constexpr bool IsValid() const noexcept {
        return context != nullptr && epoch != 0 && preflight != nullptr && releaseReservation != nullptr;
    }

    [[nodiscard]] Result<FramePreflightResult> Preflight(const FramePreflightRequest& request) const noexcept {
        if (!IsValid()) {
#if defined(NOVA_SHIPPING) && NOVA_SHIPPING
            return Result<FramePreflightResult>::Failure(Error{ErrorCode::InvalidState, StringView(), StringView(), 0});
#else
            return Result<FramePreflightResult>::Failure(
                    Error{ErrorCode::InvalidState, StringView("RHI.Preflight"),
                          StringView("preflight handle is not bound to a device"), 0});
#endif
        }
        if (request.expectedEpoch != epoch) {
#if defined(NOVA_SHIPPING) && NOVA_SHIPPING
            return Result<FramePreflightResult>::Failure(Error{ErrorCode::CrossContext, StringView(), StringView(), 0});
#else
            return Result<FramePreflightResult>::Failure(
                    Error{ErrorCode::CrossContext, StringView("RHI.Preflight"),
                          StringView("preflight handle belongs to a different device epoch"), 0});
#endif
        }
        return preflight(context, request);
    }

    void Release(u64 reservationId) const noexcept {
        if (IsValid() && reservationId != 0) {
            releaseReservation(context, reservationId);
        }
    }
};

} // namespace nova::rhi

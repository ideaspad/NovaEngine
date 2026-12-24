#include "core/compute_dispatch.hpp"

#include <string.h>

namespace nova::render {

using rhi::u32;
using rhi::u64;
using rhi::u8;

namespace {

[[nodiscard]] bool IsComputeCapableCaps(const rhi::compute::ComputeCapabilities& caps) noexcept {
    if (rhi::compute::IsBaseNonComputeProfile(caps.profile) || caps.backend == rhi::BackendType::WebGL2 ||
        caps.backend == rhi::BackendType::Auto || !caps.supportsComputeQueue) {
        return false;
    }
    if (caps.backend != rhi::BackendType::Null) {
        if (caps.profile == rhi::GraphicsProfile::Invalid || rhi::GraphicsBackend(caps.profile) != caps.backend) {
            return false;
        }
    }
    return true;
}

[[nodiscard]] const rhi::compute::ComputeBufferResourceSpec* FindBufferSpec(
        Span<const rhi::compute::ComputeBufferResourceSpec> buffers, rhi::BufferHandle handle) noexcept {
    for (size_t i = 0; i < buffers.Size(); ++i) {
        if (buffers[i].handle == handle) {
            return &buffers[i];
        }
    }
    return nullptr;
}

} // namespace

Result<void> ComputeDispatchSession::Initialize(AllocatorContext allocator,
                                                const rhi::compute::ComputeCapabilities& caps, u64 worldKey,
                                                u64 playGeneration) noexcept {
    if (!allocator.IsValid() || caps.deviceEpoch == 0u || worldKey == 0u || playGeneration == 0u) {
        return Result<void>::Failure(Error{ErrorCode::InvalidArgument, StringView("Render.ComputeDispatch"),
                                           StringView("invalid ComputeDispatchSession parameters"), 1});
    }
    if (!IsComputeCapableCaps(caps)) {
        return Result<void>::Failure(Error{ErrorCode::UnsupportedPlatform, StringView("Render.ComputeDispatch"),
                                           StringView("ComputeDispatchSession rejected on non-compute backend"), 3});
    }
    m_allocator = allocator;
    m_caps = caps;
    m_worldKey = worldKey;
    m_playGeneration = playGeneration;
    m_retiredPages = Array<RetiredComputePage>(allocator);
    m_pendingSummaries = Array<PendingSummaryEntry>(allocator);
    if (!m_retiredPages.Reserve(16u) || !m_pendingSummaries.Reserve(16u)) {
        m_retiredPages.Reset();
        m_pendingSummaries.Reset();
        return Result<void>::Failure(Error{ErrorCode::OutOfMemory, StringView("Render.ComputeDispatch"),
                                           StringView("compute dispatch table allocation failed"), 2});
    }
    m_hasCommittedBaseline = false;
    m_committedStateBuffer = rhi::BufferHandle{};
    m_committedContentVersion = 0;
    m_committedInputCursor = 0;
    m_committedSubmitSequence = 0;
    m_committedPageReaderCount = 0;
    m_completedFenceValue = 0;
    m_reclaimedPageCount = 0;
    m_failedSubmitCount = 0;
    m_drainDelivered = false;
    m_drainNotificationCount = 0;
    m_lastCompletedSummary = ComputeCompletionSummary{};
    m_initialized = true;
    return Result<void>::Success();
}

Result<void> ComputeDispatchSession::SetCommittedBaseline(rhi::BufferHandle stateBuffer, u64 contentVersion,
                                                          u64 inputCursor) noexcept {
    if (!m_initialized || m_caps.deviceEpoch == 0u) {
        return Result<void>::Failure(Error{ErrorCode::InvalidState, StringView("Render.ComputeDispatch"),
                                           StringView("session not initialized or device epoch invalid"), 1});
    }
    if (!IsComputeCapableCaps(m_caps)) {
        return Result<void>::Failure(Error{ErrorCode::UnsupportedPlatform, StringView("Render.ComputeDispatch"),
                                           StringView("baseline state rejected on non-compute backend"), 3});
    }
    if (!stateBuffer.IsValid() || stateBuffer.DeviceEpoch() != m_caps.deviceEpoch) {
        return Result<void>::Failure(Error{ErrorCode::CrossContext, StringView("Render.ComputeDispatch"),
                                           StringView("baseline state buffer invalid or stale device epoch"), 2});
    }
    m_committedStateBuffer = stateBuffer;
    m_committedContentVersion = contentVersion;
    m_committedInputCursor = inputCursor;
    m_hasCommittedBaseline = true;
    return Result<void>::Success();
}

ComputeSegmentedPreflightResult ComputeDispatchSession::PreflightSegmentedFrame(
        const ComputeTurnRequest& request) const noexcept {
    ComputeSegmentedPreflightResult out{};
    if (!m_initialized || m_caps.deviceEpoch == 0u) {
        out.code = ErrorCode::InvalidState;
        out.message = "ComputeDispatchSession not initialized or device epoch invalid";
        return out;
    }
    if (!IsComputeCapableCaps(m_caps)) {
        out.code = ErrorCode::UnsupportedPlatform;
        out.message = "ComputeDispatchSession preflight rejected on non-compute backend";
        return out;
    }
    if (request.segments.IsEmpty()) {
        out.code = ErrorCode::InvalidArgument;
        out.message = "ComputeTurnRequest requires at least one segment";
        return out;
    }
    if (request.segments.Size() > static_cast<size_t>(UINT32_MAX)) {
        out.code = ErrorCode::OutOfCapacity;
        out.message = "ComputeTurnRequest segment count exceeds u32 range";
        return out;
    }
    if (request.substepEnd < request.substepStart) {
        out.code = ErrorCode::InvalidArgument;
        out.message = "ComputeTurnRequest substepEnd < substepStart";
        return out;
    }
    if (request.candidateStateBuffer.IsValid()) {
        if (request.candidateStateBuffer.DeviceEpoch() != m_caps.deviceEpoch) {
            out.code = ErrorCode::CrossContext;
            out.message = "candidate state buffer belongs to stale device epoch";
            return out;
        }
        // Preserve previous committed state page so pre-submit or mid-submit failure
        // never clobbers the redrawable baseline (particle-compute.md §6).
        if (m_hasCommittedBaseline && request.candidateStateBuffer == m_committedStateBuffer) {
            out.code = ErrorCode::InvalidState;
            out.message = "candidate state page must not overwrite active committed state page in place";
            return out;
        }
    }

    rhi::compute::ComputePreflightContext preflightCtx;
    const Result<void> ctxInit = preflightCtx.Initialize(m_allocator, request.buffers);
    if (ctxInit.IsErr()) {
        out.code = ctxInit.Code();
        out.message = ctxInit.GetError().message.Data();
        return out;
    }

    u32 summarySegmentCount = 0;
    for (size_t i = 0; i < request.segments.Size(); ++i) {
        const ComputeSubmissionSegment& seg = request.segments[i];
        if (seg.commandBuffer == nullptr || !seg.commandBuffer->IsSealed()) {
            out.code = ErrorCode::InvalidArgument;
            out.failedSegmentIndex = static_cast<u32>(i);
            out.message = "segment has null or unsealed ComputeCommandBuffer";
            return out;
        }
        if (seg.writesCandidatePage) {
            if (!seg.candidateStateBuffer.IsValid()) {
                out.code = ErrorCode::InvalidHandle;
                out.failedSegmentIndex = static_cast<u32>(i);
                out.message = "segment writesCandidatePage requires valid candidateStateBuffer";
                return out;
            }
            if (seg.candidateStateBuffer.DeviceEpoch() != m_caps.deviceEpoch) {
                out.code = ErrorCode::CrossContext;
                out.failedSegmentIndex = static_cast<u32>(i);
                out.message = "segment candidateStateBuffer belongs to stale device epoch";
                return out;
            }
            if (m_hasCommittedBaseline && seg.candidateStateBuffer == m_committedStateBuffer) {
                out.code = ErrorCode::InvalidState;
                out.failedSegmentIndex = static_cast<u32>(i);
                out.message = "segment candidateStateBuffer must not overwrite active committed page";
                return out;
            }
            if (request.candidateStateBuffer.IsValid() && seg.candidateStateBuffer != request.candidateStateBuffer) {
                out.code = ErrorCode::InvalidArgument;
                out.failedSegmentIndex = static_cast<u32>(i);
                out.message = "segment candidateStateBuffer mismatches ComputeTurnRequest candidateStateBuffer";
                return out;
            }
        }
        if (seg.hasCompletionSummary) {
            ++summarySegmentCount;
            if (summarySegmentCount > 1u) {
                out.code = ErrorCode::InvalidArgument;
                out.failedSegmentIndex = static_cast<u32>(i);
                out.message = "multiple completion summary segments in a single compute turn";
                return out;
            }
            if (!seg.deviceSummaryBuffer.IsValid() || !seg.hostStagingBuffer.IsValid() ||
                seg.deviceSummaryBuffer.DeviceEpoch() != m_caps.deviceEpoch ||
                seg.hostStagingBuffer.DeviceEpoch() != m_caps.deviceEpoch) {
                out.code = ErrorCode::CrossContext;
                out.failedSegmentIndex = static_cast<u32>(i);
                out.message = "completion summary buffer invalid or stale epoch";
                return out;
            }
            if ((seg.deviceSummaryOffset % 4u) != 0u || (seg.hostStagingOffset % 4u) != 0u) {
                out.code = ErrorCode::InvalidAlignment;
                out.failedSegmentIndex = static_cast<u32>(i);
                out.message = "completion summary buffer offset must be 4-byte aligned";
                return out;
            }
            const rhi::compute::ComputeBufferResourceSpec* devSpec =
                    FindBufferSpec(request.buffers, seg.deviceSummaryBuffer);
            const rhi::compute::ComputeBufferResourceSpec* hostSpec =
                    FindBufferSpec(request.buffers, seg.hostStagingBuffer);
            if (devSpec == nullptr || hostSpec == nullptr) {
                out.code = ErrorCode::NotFound;
                out.failedSegmentIndex = static_cast<u32>(i);
                out.message = "completion summary buffer is not registered in request buffers";
                return out;
            }
            if (!rhi::HasUsage(devSpec->desc.usage, rhi::BufferUsage::CopySrc) ||
                !rhi::HasUsage(hostSpec->desc.usage, rhi::BufferUsage::CopyDst) ||
                !rhi::HasUsage(hostSpec->desc.usage, rhi::BufferUsage::MapRead)) {
                out.code = ErrorCode::InvalidState;
                out.failedSegmentIndex = static_cast<u32>(i);
                out.message = "completion summary buffers lack required CopySrc/CopyDst/MapRead usage";
                return out;
            }
            if (!rhi::compute::CheckByteRangeU64(devSpec->desc.size, seg.deviceSummaryOffset,
                                                 sizeof(ComputeCompletionPayload)) ||
                !rhi::compute::CheckByteRangeU64(hostSpec->desc.size, seg.hostStagingOffset,
                                                 sizeof(ComputeCompletionPayload))) {
                out.code = ErrorCode::OutOfCapacity;
                out.failedSegmentIndex = static_cast<u32>(i);
                out.message = "completion summary buffer offset + payload size exceeds buffer bounds";
                return out;
            }
        }
        const rhi::compute::ComputePreflightResult pre =
                preflightCtx.PreflightSegment(*seg.commandBuffer, m_caps, request.kernels, seg.hasCompletionSummary);
        if (!pre.ok) {
            out.code = pre.code;
            out.failedSegmentIndex = static_cast<u32>(i);
            out.segmentDetail = pre;
            out.message = pre.message;
            return out;
        }
    }

    out.ok = true;
    return out;
}

ComputeSegmentedSubmitResult ComputeDispatchSession::SubmitSegmentedFrame(
        const ComputeTurnRequest& request, ComputeSegmentSubmitFn submitFn, void* submitUserData) noexcept {
    ComputeSegmentedSubmitResult result{};
    result.totalSegments = static_cast<u32>(request.segments.Size());
    result.previousFrameRedrawable = m_hasCommittedBaseline;

    if (!m_initialized || submitFn == nullptr) {
        ++m_failedSubmitCount;
        result.error = Error{ErrorCode::InvalidArgument, StringView("Render.ComputeDispatch"),
                             StringView("session not initialized or null submit callback"), 1};
        return result;
    }

    // Phase 1: Whole-frame zero-write preflight BEFORE any segment submits.
    const ComputeSegmentedPreflightResult pre = PreflightSegmentedFrame(request);
    if (!pre.ok) {
        ++m_failedSubmitCount;
        result.failedSegmentIndex = pre.failedSegmentIndex;
        result.error = Error{pre.code, StringView("Render.ComputeDispatch"), StringView(pre.message),
                             pre.failedSegmentIndex != rhi::kInvalidIndex32 ? pre.failedSegmentIndex : 0u};
        return result;
    }

    // Reserve capacity for retirement + completion summary BEFORE submitting so post-submit
    // publication cannot fail on OOM.
    if (m_hasCommittedBaseline && request.candidateStateBuffer.IsValid()) {
        if (!m_retiredPages.Reserve(m_retiredPages.Size() + 1u)) {
            ++m_failedSubmitCount;
            result.error = Error{ErrorCode::OutOfMemory, StringView("Render.ComputeDispatch"),
                                 StringView("failed to reserve retired page entry"), 2};
            return result;
        }
    }
    bool hasSummarySegment = false;
    u64 summaryStagingOffset = 0;
    for (size_t i = 0; i < request.segments.Size(); ++i) {
        if (request.segments[i].hasCompletionSummary) {
            hasSummarySegment = true;
            summaryStagingOffset = request.segments[i].hostStagingOffset;
        }
    }
    if (hasSummarySegment) {
        if (!m_pendingSummaries.Reserve(m_pendingSummaries.Size() + 1u)) {
            ++m_failedSubmitCount;
            result.error = Error{ErrorCode::OutOfMemory, StringView("Render.ComputeDispatch"),
                                 StringView("failed to reserve completion summary entry"), 3};
            return result;
        }
    }

    // Phase 2: Sequential segment submission. If ANY segment (including the last segment)
    // fails, do NOT publish candidate page, input cursor, or async completion summary.
    rhi::SubmissionToken lastToken{};
    for (size_t i = 0; i < request.segments.Size(); ++i) {
        const Result<rhi::SubmissionToken> segRes = submitFn(static_cast<u32>(i), request.segments[i], submitUserData);
        if (segRes.IsErr()) {
            ++m_failedSubmitCount;
            result.ok = false;
            result.published = false;
            result.succeededSegments = static_cast<u32>(i);
            result.failedSegmentIndex = static_cast<u32>(i);
            result.lastValidPrefixToken = lastToken;
            result.partialExecutionSuspected = (i > 0u);
            result.previousFrameRedrawable = m_hasCommittedBaseline;
            result.error = segRes.GetError();
            return result;
        }
        const rhi::SubmissionToken tok = segRes.Value();
        if (!tok.IsValid() || tok.epoch != m_caps.deviceEpoch) {
            ++m_failedSubmitCount;
            result.ok = false;
            result.published = false;
            result.succeededSegments = static_cast<u32>(i);
            result.failedSegmentIndex = static_cast<u32>(i);
            result.lastValidPrefixToken = lastToken;
            result.partialExecutionSuspected = (i > 0u);
            result.previousFrameRedrawable = m_hasCommittedBaseline;
            result.error = Error{ErrorCode::CrossContext, StringView("Render.ComputeDispatch"),
                                 StringView("segment submit returned invalid or stale-epoch token"),
                                 static_cast<u32>(i)};
            return result;
        }
        lastToken = tok;
    }

    // Phase 3: Entire turn accepted -> atomically publish candidate state page & summary.
    ++m_committedSubmitSequence;
    if (request.candidateStateBuffer.IsValid()) {
        if (m_hasCommittedBaseline) {
            RetiredComputePage retired{};
            retired.buffer = m_committedStateBuffer;
            retired.contentVersion = m_committedContentVersion;
            retired.retireAfterFenceValue = lastToken.value;
            (void)m_retiredPages.TryPushBack(retired);
        }
        m_committedStateBuffer = request.candidateStateBuffer;
        ++m_committedContentVersion;
        m_hasCommittedBaseline = true;
    }
    m_committedInputCursor = request.nextInputCursor;

    if (hasSummarySegment) {
        PendingSummaryEntry entry{};
        entry.summary.worldKey = m_worldKey;
        entry.summary.playGeneration = m_playGeneration;
        entry.summary.deviceEpoch = m_caps.deviceEpoch;
        entry.summary.submitSequence = m_committedSubmitSequence;
        entry.summary.completionFenceValue = lastToken.value;
        entry.summary.substepStart = request.substepStart;
        entry.summary.substepEnd = request.substepEnd;
        entry.summary.completed = false;
        entry.hostStagingOffset = summaryStagingOffset;
        (void)m_pendingSummaries.TryPushBack(entry);
    }

    result.ok = true;
    result.published = true;
    result.previousFrameRedrawable = m_hasCommittedBaseline;
    result.partialExecutionSuspected = false;
    result.succeededSegments = result.totalSegments;
    result.lastValidPrefixToken = lastToken;
    result.publishedSubmitSequence = m_committedSubmitSequence;
    return result;
}

void ComputeDispatchSession::ReleaseCommittedPageReader() noexcept {
    if (m_committedPageReaderCount > 0u) {
        --m_committedPageReaderCount;
    }
    TryReclaimRetiredPages();
}

void ComputeDispatchSession::TryReclaimRetiredPages() noexcept {
    if (m_committedPageReaderCount != 0u) {
        return;
    }
    size_t writeIdx = 0;
    for (size_t i = 0; i < m_retiredPages.Size(); ++i) {
        const RetiredComputePage& page = *m_retiredPages.TryGet(i);
        if (m_completedFenceValue >= page.retireAfterFenceValue) {
            ++m_reclaimedPageCount;
        } else {
            if (writeIdx != i) {
                *m_retiredPages.TryGet(writeIdx) = page;
            }
            ++writeIdx;
        }
    }
    while (m_retiredPages.Size() > writeIdx) {
        m_retiredPages.PopBack();
    }
}

Result<u32> ComputeDispatchSession::OnFenceCompleted(u64 completedFenceValue, u32 callbackEpoch,
                                                     Span<const rhi::u8> hostStagingBytes,
                                                     ComputeDrainCallbackFn drainCallback,
                                                     void* drainUserData) noexcept {
    if (!m_initialized) {
        return Result<u32>::Failure(Error{ErrorCode::InvalidState, StringView("Render.ComputeDispatch"),
                                          StringView("session not initialized"), 1});
    }
    // Reject stale callbacks from old device epochs (particle-compute.md §6).
    if (callbackEpoch == 0u || m_caps.deviceEpoch == 0u || callbackEpoch != m_caps.deviceEpoch) {
        return Result<u32>::Failure(Error{ErrorCode::CrossContext, StringView("Render.ComputeDispatch"),
                                          StringView("stale device epoch in fence completion callback"), 2});
    }
    const u64 targetFenceValue =
            completedFenceValue > m_completedFenceValue ? completedFenceValue : m_completedFenceValue;

    // Phase 1: Preflight-validate EVERY ready pending summary BEFORE mutating state,
    // firing callbacks, or compacting m_pendingSummaries.
    for (size_t i = 0; i < m_pendingSummaries.Size(); ++i) {
        const PendingSummaryEntry& entry = *m_pendingSummaries.TryGet(i);
        if (entry.summary.completionFenceValue > targetFenceValue) {
            continue;
        }
        if (!rhi::compute::CheckByteRangeU64(hostStagingBytes.Size(), entry.hostStagingOffset,
                                             sizeof(ComputeCompletionPayload))) {
            return Result<u32>::Failure(Error{ErrorCode::OutOfCapacity, StringView("Render.ComputeDispatch"),
                                              StringView("host staging buffer too small for completion summary"),
                                              static_cast<u32>(i)});
        }
        ComputeCompletionPayload payload{};
        memcpy(&payload, hostStagingBytes.Data() + entry.hostStagingOffset, sizeof(payload));
        if (payload.magic != kComputeCompletionMagic) {
            return Result<u32>::Failure(Error{ErrorCode::IncompatibleContent, StringView("Render.ComputeDispatch"),
                                              StringView("async completion summary payload magic mismatch"),
                                              static_cast<u32>(i)});
        }
        if (payload.drainLatched > 1u || payload.substepEnd < payload.substepStart ||
            payload.reserved[0] != 0u || payload.reserved[1] != 0u || payload.reserved[2] != 0u ||
            payload.reserved[3] != 0u) {
            return Result<u32>::Failure(Error{ErrorCode::IncompatibleContent, StringView("Render.ComputeDispatch"),
                                              StringView("async completion summary payload malformed fields"),
                                              static_cast<u32>(i)});
        }
    }

    // Phase 2: Infallible commit + compaction + single-fire drain delivery.
    m_completedFenceValue = targetFenceValue;

    u32 completedCount = 0;
    size_t writeIdx = 0;
    for (size_t i = 0; i < m_pendingSummaries.Size(); ++i) {
        PendingSummaryEntry entry = *m_pendingSummaries.TryGet(i);
        if (entry.summary.completionFenceValue <= m_completedFenceValue) {
            ComputeCompletionPayload payload{};
            memcpy(&payload, hostStagingBytes.Data() + entry.hostStagingOffset, sizeof(payload));
            entry.summary.aliveCount = payload.aliveCount;
            entry.summary.emittedCount = payload.emittedCount;
            entry.summary.droppedCount = payload.droppedCount;
            entry.summary.overflowCount = payload.overflowCount;
            entry.summary.drainLatched = (payload.drainLatched != 0u);
            entry.summary.firstDrainSubstep = payload.firstDrainSubstep;
            entry.summary.completed = true;
            m_lastCompletedSummary = entry.summary;
            ++completedCount;
            if (entry.summary.drainLatched && !m_drainDelivered) {
                m_drainDelivered = true;
                ++m_drainNotificationCount;
                if (drainCallback != nullptr) {
                    drainCallback(entry.summary, drainUserData);
                }
            }
        } else {
            if (writeIdx != i) {
                *m_pendingSummaries.TryGet(writeIdx) = entry;
            }
            ++writeIdx;
        }
    }
    while (m_pendingSummaries.Size() > writeIdx) {
        m_pendingSummaries.PopBack();
    }

    TryReclaimRetiredPages();
    return Result<u32>::Success(completedCount);
}

void ComputeDispatchSession::HandleDeviceLost(u32 newDeviceEpoch,
                                              const rhi::compute::ComputeCapabilities& newCaps) noexcept {
    m_caps = newCaps;
    m_caps.deviceEpoch = newDeviceEpoch;
    m_hasCommittedBaseline = false;
    m_committedStateBuffer = rhi::BufferHandle{};
    m_committedPageReaderCount = 0;
    m_retiredPages.Clear();
    m_pendingSummaries.Clear();
    m_completedFenceValue = 0;
}

} // namespace nova::render

#pragma once

#include <stddef.h>
#include <stdint.h>
#include <type_traits>

#include "compute/compute_protocol.hpp"
#include "compute/compute_reflection.hpp"
#include "compute/compute_types.hpp"
#include "device/handles.hpp"
#include "memory/allocator.hpp"
#include "sequence/array.hpp"
#include "sequence/error.hpp"
#include "sequence/span.hpp"

namespace nova::render {

inline constexpr rhi::u32 kComputeCompletionMagic = 0x4E434D50u; // "NCMP"

// Wire-fixed 64-byte GPU-to-host async completion summary written at the end of
// a compute substep turn (particle-compute.md §5.1 item 4).
struct ComputeCompletionPayload {
    rhi::u32 magic = kComputeCompletionMagic;
    rhi::u32 aliveCount = 0;
    rhi::u32 emittedCount = 0;
    rhi::u32 droppedCount = 0;
    rhi::u32 overflowCount = 0;
    rhi::u32 drainLatched = 0;
    rhi::u64 substepStart = 0;
    rhi::u64 substepEnd = 0;
    rhi::u64 firstDrainSubstep = 0;
    rhi::u32 reserved[4] = {0, 0, 0, 0};
};
static_assert(sizeof(ComputeCompletionPayload) == 64u, "ComputeCompletionPayload must be fixed 64 bytes");
static_assert(std::is_trivially_copyable_v<ComputeCompletionPayload>,
              "ComputeCompletionPayload must be trivially copyable");

struct ComputeCompletionSummary {
    rhi::u64 worldKey = 0;
    rhi::u64 playGeneration = 0;
    rhi::u32 deviceEpoch = 0;
    rhi::u64 submitSequence = 0;
    rhi::u64 completionFenceValue = 0;
    rhi::u64 substepStart = 0;
    rhi::u64 substepEnd = 0;
    rhi::u32 aliveCount = 0;
    rhi::u32 emittedCount = 0;
    rhi::u32 droppedCount = 0;
    rhi::u32 overflowCount = 0;
    bool drainLatched = false;
    rhi::u64 firstDrainSubstep = 0;
    bool completed = false;
};

struct ComputeSubmissionSegment {
    const rhi::compute::ComputeCommandBuffer* commandBuffer = nullptr;
    rhi::u32 logicalPassId = 0;
    bool isDrawSegment = false;
    bool writesCandidatePage = false;
    rhi::BufferHandle candidateStateBuffer{};
    bool hasCompletionSummary = false;
    rhi::BufferHandle deviceSummaryBuffer{};
    rhi::u64 deviceSummaryOffset = 0;
    rhi::BufferHandle hostStagingBuffer{};
    rhi::u64 hostStagingOffset = 0;
};

struct ComputeTurnRequest {
    rhi::u64 substepStart = 0;
    rhi::u64 substepEnd = 0;
    rhi::u64 nextInputCursor = 0;
    rhi::BufferHandle candidateStateBuffer{};
    Span<const ComputeSubmissionSegment> segments{};
    Span<const rhi::compute::ComputeKernelReflection> kernels{};
    Span<const rhi::compute::ComputeBufferResourceSpec> buffers{};
};

struct ComputeSegmentedPreflightResult {
    bool ok = false;
    ErrorCode code = ErrorCode::Ok;
    rhi::u32 failedSegmentIndex = rhi::kInvalidIndex32;
    rhi::compute::ComputePreflightResult segmentDetail{};
    const char* message = "";
};

struct ComputeSegmentedSubmitResult {
    bool ok = false;
    bool published = false;
    bool previousFrameRedrawable = false;
    bool partialExecutionSuspected = false;
    rhi::u32 totalSegments = 0;
    rhi::u32 succeededSegments = 0;
    rhi::u32 failedSegmentIndex = rhi::kInvalidIndex32;
    rhi::SubmissionToken lastValidPrefixToken{};
    rhi::u64 publishedSubmitSequence = 0;
    Error error{};
};

struct RetiredComputePage {
    rhi::BufferHandle buffer{};
    rhi::u64 contentVersion = 0;
    rhi::u64 retireAfterFenceValue = 0;
};

using ComputeSegmentSubmitFn = Result<rhi::SubmissionToken> (*)(rhi::u32 segmentIndex,
                                                                const ComputeSubmissionSegment& segment,
                                                                void* userData) noexcept;
using ComputeDrainCallbackFn = void (*)(const ComputeCompletionSummary& summary, void* userData) noexcept;

// Coordinates RenderCore multi-segment compute+render submission, whole-frame
// preflight, candidate vs committed state-page publishing, reader/fence-gated
// page retirement, and async completion summary delivery (particle-compute.md §5.1, §6).
class ComputeDispatchSession {
public:
    ComputeDispatchSession() noexcept = default;
    ComputeDispatchSession(const ComputeDispatchSession&) = delete;
    ComputeDispatchSession& operator=(const ComputeDispatchSession&) = delete;

    [[nodiscard]] Result<void> Initialize(AllocatorContext allocator, const rhi::compute::ComputeCapabilities& caps,
                                          rhi::u64 worldKey, rhi::u64 playGeneration) noexcept;

    [[nodiscard]] Result<void> SetCommittedBaseline(rhi::BufferHandle stateBuffer, rhi::u64 contentVersion,
                                                    rhi::u64 inputCursor) noexcept;

    // Zero-write whole-frame preflight over all segments before any submission.
    [[nodiscard]] ComputeSegmentedPreflightResult PreflightSegmentedFrame(
            const ComputeTurnRequest& request) const noexcept;

    // Preflights all segments, submits sequentially via submitFn, and publishes
    // the candidate state page + async completion summary ONLY if every segment succeeds.
    // On failure (including last-segment submit failure), the previous committed page
    // and input cursor remain intact and redrawable.
    [[nodiscard]] ComputeSegmentedSubmitResult SubmitSegmentedFrame(
            const ComputeTurnRequest& request, ComputeSegmentSubmitFn submitFn, void* submitUserData) noexcept;

    // Reader lease tracking: old committed pages cannot be reclaimed until BOTH
    // GPU fence completion AND reader count == 0.
    void AcquireCommittedPageReader() noexcept {
        if (m_committedPageReaderCount < UINT32_MAX) {
            ++m_committedPageReaderCount;
        }
    }
    void ReleaseCommittedPageReader() noexcept;

    // Processes an asynchronous GPU fence completion notification.
    // Rejects callbacks carrying a stale deviceEpoch; decodes completed summaries;
    // fires drainCallback at most once per playGeneration; retires eligible old pages.
    [[nodiscard]] Result<rhi::u32> OnFenceCompleted(rhi::u64 completedFenceValue, rhi::u32 callbackEpoch,
                                                    Span<const rhi::u8> hostStagingBytes,
                                                    ComputeDrainCallbackFn drainCallback = nullptr,
                                                    void* drainUserData = nullptr) noexcept;

    // Invalidates old device resources/callbacks on device loss and switches to new epoch.
    void HandleDeviceLost(rhi::u32 newDeviceEpoch, const rhi::compute::ComputeCapabilities& newCaps) noexcept;

    [[nodiscard]] bool IsInitialized() const noexcept { return m_initialized; }
    [[nodiscard]] bool HasCommittedBaseline() const noexcept { return m_hasCommittedBaseline; }
    [[nodiscard]] rhi::BufferHandle CommittedStateBuffer() const noexcept { return m_committedStateBuffer; }
    [[nodiscard]] rhi::u64 CommittedContentVersion() const noexcept { return m_committedContentVersion; }
    [[nodiscard]] rhi::u64 CommittedInputCursor() const noexcept { return m_committedInputCursor; }
    [[nodiscard]] rhi::u64 CommittedSubmitSequence() const noexcept { return m_committedSubmitSequence; }
    [[nodiscard]] rhi::u32 DeviceEpoch() const noexcept { return m_caps.deviceEpoch; }
    [[nodiscard]] rhi::u32 ActiveReaderCount() const noexcept { return m_committedPageReaderCount; }
    [[nodiscard]] size_t PendingRetiredPageCount() const noexcept { return m_retiredPages.Size(); }
    [[nodiscard]] rhi::u64 ReclaimedPageCount() const noexcept { return m_reclaimedPageCount; }
    [[nodiscard]] size_t PendingSummaryCount() const noexcept { return m_pendingSummaries.Size(); }
    [[nodiscard]] bool DrainNotificationDelivered() const noexcept { return m_drainDelivered; }
    [[nodiscard]] rhi::u32 DrainNotificationCount() const noexcept { return m_drainNotificationCount; }
    [[nodiscard]] rhi::u64 CompletedFenceValue() const noexcept { return m_completedFenceValue; }
    [[nodiscard]] rhi::u64 FailedSubmitCount() const noexcept { return m_failedSubmitCount; }
    [[nodiscard]] const ComputeCompletionSummary& LastCompletedSummary() const noexcept {
        return m_lastCompletedSummary;
    }

private:
    struct PendingSummaryEntry {
        ComputeCompletionSummary summary{};
        rhi::u64 hostStagingOffset = 0;
    };

    void TryReclaimRetiredPages() noexcept;

    AllocatorContext m_allocator{};
    rhi::compute::ComputeCapabilities m_caps{};
    rhi::u64 m_worldKey = 0;
    rhi::u64 m_playGeneration = 0;
    bool m_initialized = false;

    bool m_hasCommittedBaseline = false;
    rhi::BufferHandle m_committedStateBuffer{};
    rhi::u64 m_committedContentVersion = 0;
    rhi::u64 m_committedInputCursor = 0;
    rhi::u64 m_committedSubmitSequence = 0;

    rhi::u32 m_committedPageReaderCount = 0;
    rhi::u64 m_completedFenceValue = 0;
    rhi::u64 m_reclaimedPageCount = 0;
    rhi::u64 m_failedSubmitCount = 0;
    bool m_drainDelivered = false;
    rhi::u32 m_drainNotificationCount = 0;

    Array<RetiredComputePage> m_retiredPages;
    Array<PendingSummaryEntry> m_pendingSummaries;
    ComputeCompletionSummary m_lastCompletedSummary{};
};

} // namespace nova::render

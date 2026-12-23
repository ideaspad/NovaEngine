#pragma once

#include "device/rhi_types.hpp"

#if NOVA_RHI_ENABLE_TEST_HOOKS

#include "device/device.hpp"
#include "device/device_base.hpp"
#include "device/surface.hpp"
#include "memory/allocator.hpp"
#include "memory/ownership.hpp"
#include "sequence/array.hpp"
#include "sequence/error.hpp"
#include "sequence/fixed_array.hpp"
#include "sequence/span.hpp"
#include "text/string.hpp"

namespace nova::rhi {

class NullSurface final : public ISurface {
public:
    explicit NullSurface(Extent2D extent = Extent2D{800, 600}, Format format = Format::BGRA8Unorm) noexcept;

    [[nodiscard]] Extent2D Extent() const noexcept override { return m_extent; }
    [[nodiscard]] SurfaceState State() const noexcept override { return m_state; }
    [[nodiscard]] Format PreferredFormat() const noexcept override { return m_format; }
    void Recover() noexcept override;

    void SetExtent(u32 width, u32 height) noexcept;
    void SetLost() noexcept { m_state = SurfaceState::Lost; }
    void SetMinimized() noexcept { m_state = SurfaceState::Minimized; }
    void SetOutOfDate() noexcept { m_state = SurfaceState::OutOfDate; }

private:
    Extent2D m_extent{800, 600};
    Format m_format = Format::BGRA8Unorm;
    SurfaceState m_state = SurfaceState::Active;
};

enum class NullAuditOp : u16 {
    DeviceCreated = 1,
    ResourceCreated,
    ResourceDestroyed,
    SubmissionSucceeded,
    SubmissionFailed,
    Command,
    BarrierRecorded,
    BufferWritten,
    SwapchainPresented,
    DeviceLost,
    OperationError,
};

struct NullAuditEvent {
    NullAuditOp op = NullAuditOp::DeviceCreated;
    ResourceKind kind = ResourceKind::Buffer;
    u64 handle = 0;
    u64 a = 0;
    u64 b = 0;
    u64 c = 0;
};

struct NullStats {
    u64 resourcesCreated = 0;
    u64 resourcesDestroyed = 0;
    u64 liveResources = 0;
    u64 buffersCreated = 0;
    u64 texturesCreated = 0;
    u64 textureViewsCreated = 0;
    u64 samplersCreated = 0;
    u64 shadersCreated = 0;
    u64 bindGroupLayoutsCreated = 0;
    u64 bindGroupsCreated = 0;
    u64 pipelineLayoutsCreated = 0;
    u64 renderPipelinesCreated = 0;
    u64 samplerBackendCreates = 0;
    u64 pipelineCompilations = 0;
    u64 submissionsSucceeded = 0;
    u64 submissionsFailed = 0;
    u64 commandsEncoded = 0;
    u64 drawCalls = 0;
    u64 drawIndexedCalls = 0;
    u64 copyCalls = 0;
    u64 renderPasses = 0;
    u64 barriersRecorded = 0;
    u64 uploadBytes = 0;
    u64 swapchainPresents = 0;
};

// Deterministic in-memory Null backend: no OS/GPU dependencies, full command
// validation through the shared front-end plus audit log, stats, injection and
// manual completion control.
class NullDevice final : public DeviceBase {
public:
    static constexpr size_t kAuditCapacity = 1024;

    NullDevice(AllocatorContext allocator, const DeviceDesc& desc) noexcept;
    ~NullDevice() override = default;

    // The test owns the backing string until replacement or device destruction.
    void SetShaderCacheIdentityForTest(ShaderCacheIdentity id) noexcept { m_testShaderIdentity = id; }
    [[nodiscard]] ShaderCacheIdentity GetShaderCacheIdentity() const noexcept override {
        return m_testShaderIdentity;
    }

    [[nodiscard]] static DeviceCaps NullCaps() noexcept;
    [[nodiscard]] static Result<Unique<NullDevice>> Create(AllocatorContext allocator, const DeviceDesc& desc,
                                                           String* outDiagnostic = nullptr) noexcept;

    [[nodiscard]] Result<SubmissionToken> Submit(const CommandBuffer& commandBuffer) override;

    void SimulateNextSubmitFailure(ErrorCode code = ErrorCode::InternalError) noexcept;
    void SimulateNextSubmitPartialFailure(u32 executedCommandCount,
                                          ErrorCode code = ErrorCode::InternalError) noexcept;
    void SimulateDeviceLost(ErrorCode reason = ErrorCode::DeviceLost) noexcept;
    void CompleteSubmissionsUpTo(u64 submissionValue) noexcept;
    void CompleteAllSubmissions() noexcept;

    [[nodiscard]] Span<const NullAuditEvent> AuditLog() const noexcept {
        return Span<const NullAuditEvent>(m_audit.Data(), m_auditCount);
    }
    [[nodiscard]] const NullStats& Stats() const noexcept { return m_stats; }
    [[nodiscard]] Result<void> FormatTrace(AllocatorContext allocator, String& outTrace) const noexcept;
    [[nodiscard]] ErrorCode FirstError() const noexcept { return m_firstError; }
    [[nodiscard]] const char* FirstErrorOperation() const noexcept {
        return m_firstErrorOperation != nullptr ? m_firstErrorOperation : "";
    }
    [[nodiscard]] u32 AuditCount() const noexcept { return m_auditCount; }

private:
    ShaderCacheIdentity m_testShaderIdentity{};
    void OnBackendCreate(ResourceKind kind, u64 handleRaw, u64 backendId) noexcept override;
    void OnBackendDestroy(ResourceKind kind, u64 handleRaw, u64 backendId) noexcept override;
    void OnSubmissionPublished(SubmissionToken token, const CommandBuffer& commandBuffer) noexcept override;
    void OnBufferWrite(u64 handleRaw, u64 offset, u64 sizeBytes) noexcept override;
    void OnSwapchainPresented(u64 swapchainHandleRaw, u32 imageIndex, SubmissionToken token) noexcept override;
    void OnDeviceLostMarked(ErrorCode reason) noexcept override;
    void OnDeviceError(ErrorCode code, const char* operation) noexcept override;

    void RecordAudit(NullAuditOp op, ResourceKind kind = ResourceKind::Buffer, u64 handle = 0, u64 a = 0,
                     u64 b = 0, u64 c = 0) noexcept;

    FixedArray<NullAuditEvent, kAuditCapacity> m_audit{};
    u32 m_auditCount = 0;
    NullStats m_stats{};
    bool m_failNextSubmit = false;
    bool m_partialFailNextSubmit = false;
    u32 m_partialFailAfterCommands = 0;
    ErrorCode m_injectedCode = ErrorCode::InternalError;
    ErrorCode m_firstError = ErrorCode::Ok;
    const char* m_firstErrorOperation = nullptr;
};

} // namespace nova::rhi

#endif // NOVA_RHI_ENABLE_TEST_HOOKS

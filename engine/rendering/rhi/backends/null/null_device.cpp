#include "backends/null/null_device.hpp"

#if NOVA_RHI_ENABLE_TEST_HOOKS

#include <new>
#include <utility>

namespace nova::rhi {

namespace {

[[nodiscard]] bool AppendText(String& out, StringView text) noexcept { return out.TryAppend(text); }

[[nodiscard]] bool AppendNumber(String& out, u64 value) noexcept {
    char buffer[24];
    size_t count = 0;
    if (value == 0) {
        buffer[count++] = '0';
    } else {
        char reversed[24];
        size_t digits = 0;
        while (value != 0) {
            reversed[digits++] = static_cast<char>('0' + (value % 10u));
            value /= 10u;
        }
        while (digits > 0) {
            buffer[count++] = reversed[--digits];
        }
    }
    return out.TryAppend(StringView(buffer, count));
}

[[nodiscard]] const char* AuditOpName(NullAuditOp op) noexcept {
    switch (op) {
        case NullAuditOp::DeviceCreated: return "DeviceCreated";
        case NullAuditOp::ResourceCreated: return "ResourceCreated";
        case NullAuditOp::ResourceDestroyed: return "ResourceDestroyed";
        case NullAuditOp::SubmissionSucceeded: return "SubmissionSucceeded";
        case NullAuditOp::SubmissionFailed: return "SubmissionFailed";
        case NullAuditOp::Command: return "Command";
        case NullAuditOp::BarrierRecorded: return "BarrierRecorded";
        case NullAuditOp::BufferWritten: return "BufferWritten";
        case NullAuditOp::SwapchainPresented: return "SwapchainPresented";
        case NullAuditOp::DeviceLost: return "DeviceLost";
        case NullAuditOp::OperationError: return "OperationError";
    }
    return "Unknown";
}

[[nodiscard]] u32 HandleSlot(u64 raw) noexcept { return static_cast<u32>(raw) & kHandleIndexMask; }
[[nodiscard]] u32 HandleGeneration(u64 raw) noexcept {
    return (static_cast<u32>(raw >> kHandleGenerationShift)) & kHandleGenerationMask;
}

[[nodiscard]] Feature NullSupportedFeatures() noexcept {
    return Feature::BaseVertexFirstInst | Feature::TimestampQuery | Feature::OcclusionQuery |
           Feature::TextureCompressionBC | Feature::TextureCompressionETC2 | Feature::TextureCompressionASTC;
}

void DestroyNullDeviceObject(NullDevice* object, void*) noexcept {
    if (object == nullptr) {
        return;
    }
    const AllocatorContext allocator = object->GetAllocatorContext();
    object->~NullDevice();
    (void)allocator.DeallocateRaw(object, sizeof(NullDevice), alignof(NullDevice));
}

} // namespace

NullSurface::NullSurface(Extent2D extent, Format format) noexcept : m_extent(extent), m_format(format) {
    if (m_extent.width == 0u || m_extent.height == 0u) {
        m_state = SurfaceState::Minimized;
    }
}

void NullSurface::Recover() noexcept {
    m_state = (m_extent.width == 0u || m_extent.height == 0u) ? SurfaceState::Minimized : SurfaceState::Active;
}

void NullSurface::SetExtent(u32 width, u32 height) noexcept {
    m_extent.width = width;
    m_extent.height = height;
    if (width == 0 || height == 0) {
        m_state = SurfaceState::Minimized;
    } else if (m_state == SurfaceState::Minimized || m_state == SurfaceState::OutOfDate) {
        m_state = SurfaceState::Active;
    }
}

DeviceCaps NullDevice::NullCaps() noexcept {
    DeviceCaps caps;
    caps.backend = BackendType::Null;
    caps.tier = DeviceTier::Tier1;
    caps.features = NullSupportedFeatures();
    caps.limits = Limits{};
    caps.limits.maxVertexTextureImageUnits = kDefaultMaxSampledTexturesPerStage;
    caps.limits.maxFragmentTextureImageUnits = kDefaultMaxSampledTexturesPerStage;
    caps.limits.maxCombinedTextureImageUnits = kDefaultMaxSampledTexturesPerStage * 2u;
    caps.limits.hasPerStageTextureUnitLimits = true;
    caps.limits.maxVertexBufferStride = 4096u;
    caps.limits.maxVertexBufferOffset = 0xFFFFFFFFull;
    caps.limits.readbackRowAlignment = 256u;
    caps.limits.readbackOffsetAlignment = 4u;
    caps.limits.supportsIntegerVertexAttributes = true;
    caps.limits.supportsInstancedStepRate = true;
    caps.limits.supportsVertexBufferOffset = true;
    caps.limits.supportsAsyncReadback = true;
    caps.limits.supportsDrawIndexedIndirect = false;
    caps.limits.isLiveHardwareReport = false;
    return caps;
}

NullDevice::NullDevice(AllocatorContext allocator, const DeviceDesc& desc) noexcept
    : DeviceBase(allocator, NullCaps(), desc) {
    if (IsInitialized()) {
        RecordAudit(NullAuditOp::DeviceCreated, ResourceKind::Buffer, 0, GetEpoch());
    }
}

Result<Unique<NullDevice>> NullDevice::Create(AllocatorContext allocator, const DeviceDesc& desc,
                                              String* outDiagnostic) noexcept {
    if (!allocator.IsValid()) {
        return Result<Unique<NullDevice>>::Failure(
                Error{ErrorCode::InvalidArgument, StringView("RHI.NullDevice"), StringView("invalid allocator"), 0});
    }
    if (desc.maxFramesInFlight == 0u) {
        return Result<Unique<NullDevice>>::Failure(
                Error{ErrorCode::InvalidArgument, StringView("RHI.NullDevice"),
                      StringView("maxFramesInFlight must be nonzero"), 0});
    }
    if (outDiagnostic != nullptr && !outDiagnostic->GetAllocator().IsValid()) {
        *outDiagnostic = String(allocator);
    }
    const DeviceCaps caps = NullCaps();
    DeviceRequirements requirements;
    requirements.backend = desc.backend;
    requirements.requiredFeatures = desc.requiredFeatures;
    requirements.optionalFeatures = desc.optionalFeatures;
    requirements.requiredLimits = desc.requestedLimits;
    requirements.checkLimits = true;
    const RequirementReport report = CheckDeviceRequirements(caps, requirements);
    if (!report.satisfied) {
        if (outDiagnostic != nullptr) {
            (void)FormatRequirementMismatch(report.mismatch, allocator, *outDiagnostic);
        }
        return Result<Unique<NullDevice>>::Failure(
                Error{ErrorCode::UnsupportedPlatform, StringView("RHI.NullDevice"),
                      StringView("Null backend does not satisfy requested device capabilities"), 0});
    }
    void* memory = allocator.AllocateRaw(sizeof(NullDevice), alignof(NullDevice));
    if (memory == nullptr) {
        return Result<Unique<NullDevice>>::Failure(
                Error{ErrorCode::OutOfMemory, StringView("RHI.NullDevice"),
                      StringView("NullDevice memory allocation failed"), 0});
    }
    NullDevice* object = ::new (memory) NullDevice(allocator, desc);
    if (!object->IsInitialized()) {
        object->~NullDevice();
        (void)allocator.DeallocateRaw(memory, sizeof(NullDevice), alignof(NullDevice));
        return Result<Unique<NullDevice>>::Failure(
                Error{ErrorCode::OutOfMemory, StringView("RHI.NullDevice"),
                      StringView("NullDevice partial initialization failed; objects reclaimed"), 0});
    }
    Unique<NullDevice> device(object, &DestroyNullDeviceObject, nullptr);
    return Result<Unique<NullDevice>>::Success(std::move(device));
}

void NullDevice::RecordAudit(NullAuditOp op, ResourceKind kind, u64 handle, u64 a, u64 b, u64 c) noexcept {
    if (m_auditCount >= kAuditCapacity) {
        return;
    }
    NullAuditEvent event;
    event.op = op;
    event.kind = kind;
    event.handle = handle;
    event.a = a;
    event.b = b;
    event.c = c;
    m_audit[m_auditCount++] = event;
}

void NullDevice::OnBackendCreate(ResourceKind kind, u64 handleRaw, u64 backendId) noexcept {
    ++m_stats.resourcesCreated;
    ++m_stats.liveResources;
    switch (kind) {
        case ResourceKind::Buffer: ++m_stats.buffersCreated; break;
        case ResourceKind::Texture: ++m_stats.texturesCreated; break;
        case ResourceKind::TextureView: ++m_stats.textureViewsCreated; break;
        case ResourceKind::Sampler:
            ++m_stats.samplersCreated;
            ++m_stats.samplerBackendCreates;
            break;
        case ResourceKind::ShaderModule: ++m_stats.shadersCreated; break;
        case ResourceKind::BindGroupLayout: ++m_stats.bindGroupLayoutsCreated; break;
        case ResourceKind::BindGroup: ++m_stats.bindGroupsCreated; break;
        case ResourceKind::PipelineLayout: ++m_stats.pipelineLayoutsCreated; break;
        case ResourceKind::RenderPipeline:
            ++m_stats.renderPipelinesCreated;
            ++m_stats.pipelineCompilations;
            break;
        case ResourceKind::Fence:
        case ResourceKind::Swapchain:
            break;
        default:
            break;
    }
    RecordAudit(NullAuditOp::ResourceCreated, kind, handleRaw, backendId);
}

void NullDevice::OnBackendDestroy(ResourceKind kind, u64 handleRaw, u64 backendId) noexcept {
    ++m_stats.resourcesDestroyed;
    if (m_stats.liveResources > 0) {
        --m_stats.liveResources;
    }
    RecordAudit(NullAuditOp::ResourceDestroyed, kind, handleRaw, backendId);
}

void NullDevice::OnSubmissionPublished(SubmissionToken token, const CommandBuffer& commandBuffer) noexcept {
    ++m_stats.submissionsSucceeded;
    RecordAudit(NullAuditOp::SubmissionSucceeded, ResourceKind::Buffer, 0, token.value);
    const Span<const Barrier> barriers = commandBuffer.Barriers();
    CommandStreamReader reader(commandBuffer.Bytes());
    CommandRecordView view;
    while (reader.Next(view)) {
        ++m_stats.commandsEncoded;
        switch (view.op) {
            case CommandOp::Draw: ++m_stats.drawCalls; break;
            case CommandOp::DrawIndexed: ++m_stats.drawIndexedCalls; break;
            case CommandOp::CopyBufferToBuffer:
            case CommandOp::CopyBufferToTexture:
                ++m_stats.copyCalls;
                break;
            case CommandOp::BeginRenderPass: ++m_stats.renderPasses; break;
            default: break;
        }
        RecordAudit(NullAuditOp::Command, ResourceKind::Buffer, 0, static_cast<u64>(view.op), view.commandIndex);
        if (view.op == CommandOp::Barriers) {
            CommandBarriersPayload payload{};
            if (view.ReadPayload(payload) && static_cast<size_t>(payload.first) <= barriers.Size() &&
                static_cast<size_t>(payload.count) <= barriers.Size() - static_cast<size_t>(payload.first)) {
                for (u32 i = 0; i < payload.count; ++i) {
                    const Barrier& barrier = barriers[payload.first + i];
                    ++m_stats.barriersRecorded;
                    RecordAudit(NullAuditOp::BarrierRecorded, barrier.kind, barrier.handle,
                                static_cast<u64>(barrier.oldLayout), static_cast<u64>(barrier.newLayout),
                                static_cast<u64>(barrier.dstStageMask) | static_cast<u64>(barrier.dstAccessMask));
                }
            }
        }
    }
}

void NullDevice::OnBufferWrite(u64 handleRaw, u64 offset, u64 sizeBytes) noexcept {
    m_stats.uploadBytes =
            sizeBytes > UINT64_MAX - m_stats.uploadBytes ? UINT64_MAX : (m_stats.uploadBytes + sizeBytes);
    RecordAudit(NullAuditOp::BufferWritten, ResourceKind::Buffer, handleRaw, offset, sizeBytes);
}

void NullDevice::OnSwapchainPresented(u64 swapchainHandleRaw, u32 imageIndex, SubmissionToken token) noexcept {
    ++m_stats.swapchainPresents;
    RecordAudit(NullAuditOp::SwapchainPresented, ResourceKind::Swapchain, swapchainHandleRaw, imageIndex, token.value);
}

void NullDevice::OnDeviceLostMarked(ErrorCode reason) noexcept {
    RecordAudit(NullAuditOp::DeviceLost, ResourceKind::Buffer, 0, static_cast<u64>(reason));
}

void NullDevice::OnDeviceError(ErrorCode code, const char* operation) noexcept {
    if (m_firstError == ErrorCode::Ok) {
        m_firstError = code;
        m_firstErrorOperation = operation;
    }
    RecordAudit(NullAuditOp::OperationError, ResourceKind::Buffer, 0, static_cast<u64>(code));
}

Result<SubmissionToken> NullDevice::Submit(const CommandBuffer& commandBuffer) {
    if (!IsInitialized()) {
        return Result<SubmissionToken>::Failure(
                Error{ErrorCode::InvalidState, StringView("RHI.NullDevice"), StringView("device not initialized"), 0});
    }
    if (IsLost()) {
        ++m_stats.submissionsFailed;
        RecordAudit(NullAuditOp::SubmissionFailed, ResourceKind::Buffer, 0, static_cast<u64>(LostReason()));
        return Result<SubmissionToken>::Failure(
                Error{LostReason() == ErrorCode::Ok ? ErrorCode::DeviceLost : LostReason(),
                      StringView("RHI.NullDevice"), StringView("device is lost"), 0});
    }
    if (m_failNextSubmit) {
        m_failNextSubmit = false;
        const ErrorCode code = m_injectedCode;
        m_injectedCode = ErrorCode::InternalError;
        ++m_stats.submissionsFailed;
        RecordAudit(NullAuditOp::SubmissionFailed, ResourceKind::Buffer, 0, static_cast<u64>(code));
        return Result<SubmissionToken>::Failure(
                Error{code, StringView("RHI.NullDevice"), StringView("injected submit failure"), 0});
    }
    if (!commandBuffer.IsSealed()) {
        ++m_stats.submissionsFailed;
        RecordAudit(NullAuditOp::SubmissionFailed, ResourceKind::Buffer, 0, static_cast<u64>(ErrorCode::InvalidState));
        return Result<SubmissionToken>::Failure(
                Error{ErrorCode::InvalidState, StringView("RHI.NullDevice"),
                      StringView("command buffer is not sealed"), 0});
    }
    if (commandBuffer.FormatVersion() != kCommandStreamFormatVersion) {
        ++m_stats.submissionsFailed;
        RecordAudit(NullAuditOp::SubmissionFailed, ResourceKind::Buffer, 0,
                    static_cast<u64>(ErrorCode::UnsupportedPlatform));
        return Result<SubmissionToken>::Failure(
                Error{ErrorCode::UnsupportedPlatform, StringView("RHI.NullDevice"),
                      StringView("command stream format version mismatch"), 0});
    }
    if (commandBuffer.DeviceEpoch() != GetEpoch()) {
        ++m_stats.submissionsFailed;
        RecordAudit(NullAuditOp::SubmissionFailed, ResourceKind::Buffer, 0,
                    static_cast<u64>(ErrorCode::CrossContext));
        return Result<SubmissionToken>::Failure(
                Error{ErrorCode::CrossContext, StringView("RHI.NullDevice"),
                      StringView("command buffer belongs to a different device epoch"), 0});
    }
    const CommandStreamValidationResult streamCheck = ValidateCommandStream(
            commandBuffer.Bytes(), commandBuffer.CommandCount(), commandBuffer.Barriers().Size());
    if (!streamCheck.ok) {
        ++m_stats.submissionsFailed;
        RecordAudit(NullAuditOp::SubmissionFailed, ResourceKind::Buffer, commandBuffer.Id(),
                    static_cast<u64>(streamCheck.code), static_cast<u64>(streamCheck.byteOffset));
        return Result<SubmissionToken>::Failure(
                Error{streamCheck.code, StringView("RHI.NullDevice"), streamCheck.messageView,
                      static_cast<u32>(streamCheck.byteOffset)});
    }
    SubmissionToken candidate{};
    const Result<void> prepared = PrepareSubmission(commandBuffer, candidate);
    if (prepared.IsErr()) {
        ++m_stats.submissionsFailed;
        RecordAudit(NullAuditOp::SubmissionFailed, ResourceKind::Buffer, 0, static_cast<u64>(prepared.Code()));
        return Result<SubmissionToken>::Failure(prepared.GetError());
    }
    if (m_partialFailNextSubmit) {
        m_partialFailNextSubmit = false;
        const u32 requestedExecuted = m_partialFailAfterCommands;
        m_partialFailAfterCommands = 0u;
        const ErrorCode code = m_injectedCode;
        m_injectedCode = ErrorCode::InternalError;
        const u32 executed =
                requestedExecuted > commandBuffer.CommandCount() ? commandBuffer.CommandCount() : requestedExecuted;
        MarkPartialExecutionFailure(commandBuffer, executed);
        ++m_stats.submissionsFailed;
        RecordAudit(NullAuditOp::SubmissionFailed, ResourceKind::Buffer, commandBuffer.Id(),
                    static_cast<u64>(code), executed);
        return Result<SubmissionToken>::Failure(
                Error{code, StringView("RHI.NullDevice"),
                      StringView("injected partial execution failure; affected targets invalidated"), executed});
    }
    return Result<SubmissionToken>::Success(PublishSubmission(commandBuffer, candidate));
}

void NullDevice::SimulateNextSubmitFailure(ErrorCode code) noexcept {
    m_failNextSubmit = true;
    m_partialFailNextSubmit = false;
    m_partialFailAfterCommands = 0u;
    m_injectedCode = code == ErrorCode::Ok ? ErrorCode::InternalError : code;
}

void NullDevice::SimulateNextSubmitPartialFailure(u32 executedCommandCount, ErrorCode code) noexcept {
    m_failNextSubmit = false;
    m_partialFailNextSubmit = true;
    m_partialFailAfterCommands = executedCommandCount;
    m_injectedCode = code == ErrorCode::Ok ? ErrorCode::InternalError : code;
}

void NullDevice::SimulateDeviceLost(ErrorCode reason) noexcept { MarkDeviceLost(reason); }

void NullDevice::CompleteSubmissionsUpTo(u64 submissionValue) noexcept {
    if (!IsInitialized()) {
        return;
    }
    const u64 last = LastSubmittedToken().value;
    const u64 clamped = submissionValue > last ? last : submissionValue;
    if (clamped > CompletedSubmissionValue()) {
        SetCompletedSubmissionValue(clamped);
    }
    CollectGarbage();
}

void NullDevice::CompleteAllSubmissions() noexcept {
    if (!IsInitialized()) {
        return;
    }
    const u64 last = LastSubmittedToken().value;
    if (last > CompletedSubmissionValue()) {
        SetCompletedSubmissionValue(last);
    }
    CollectGarbage();
}

Result<void> NullDevice::FormatTrace(AllocatorContext allocator, String& outTrace) const noexcept {
    if (!allocator.IsValid()) {
        return Result<void>::Failure(
                Error{ErrorCode::InvalidArgument, StringView("RHI.NullDevice"), StringView("invalid trace allocator"), 0});
    }
    const AllocatorContext targetAllocator = outTrace.GetAllocator().IsValid() ? outTrace.GetAllocator() : allocator;
    String formatted(targetAllocator);
    if (!formatted.TryAssign(StringView())) {
        return Result<void>::Failure(
                Error{ErrorCode::OutOfMemory, StringView("RHI.NullDevice"), StringView("trace reset failed"), 0});
    }
    for (u32 i = 0; i < m_auditCount; ++i) {
        const NullAuditEvent& event = m_audit[i];
        const char* opName = AuditOpName(event.op);
        if (!AppendText(formatted, StringView(opName))) {
            return Result<void>::Failure(
                    Error{ErrorCode::OutOfMemory, StringView("RHI.NullDevice"), StringView("trace append failed"), 1});
        }
        auto appendKeyValue = [&](const char* key, u64 value) -> bool {
            return AppendText(formatted, StringView(" ")) && AppendText(formatted, StringView(key)) &&
                   AppendText(formatted, StringView("=")) && AppendNumber(formatted, value);
        };
        switch (event.op) {
            case NullAuditOp::DeviceCreated:
                break;
            case NullAuditOp::ResourceCreated:
            case NullAuditOp::ResourceDestroyed:
                if (!AppendText(formatted, StringView(" kind=")) ||
                    !AppendText(formatted, StringView(ResourceKindName(event.kind)))) {
                    return Result<void>::Failure(Error{ErrorCode::OutOfMemory, StringView("RHI.NullDevice"),
                                                       StringView("trace append failed"), 2});
                }
                if (!appendKeyValue("slot", HandleSlot(event.handle)) ||
                    !appendKeyValue("gen", HandleGeneration(event.handle)) || !appendKeyValue("id", event.a)) {
                    return Result<void>::Failure(Error{ErrorCode::OutOfMemory, StringView("RHI.NullDevice"),
                                                       StringView("trace append failed"), 3});
                }
                break;
            case NullAuditOp::Command:
                if (!AppendText(formatted, StringView(" op=")) ||
                    !AppendText(formatted, StringView(CommandOpName(static_cast<CommandOp>(event.a)))) ||
                    !appendKeyValue("index", event.b)) {
                    return Result<void>::Failure(Error{ErrorCode::OutOfMemory, StringView("RHI.NullDevice"),
                                                       StringView("trace append failed"), 4});
                }
                break;
            case NullAuditOp::BarrierRecorded:
                if (!AppendText(formatted, StringView(" kind=")) ||
                    !AppendText(formatted, StringView(ResourceKindName(event.kind))) ||
                    !appendKeyValue("slot", HandleSlot(event.handle)) ||
                    !appendKeyValue("gen", HandleGeneration(event.handle)) ||
                    !appendKeyValue("old", event.a) || !appendKeyValue("new", event.b)) {
                    return Result<void>::Failure(Error{ErrorCode::OutOfMemory, StringView("RHI.NullDevice"),
                                                       StringView("trace append failed"), 5});
                }
                break;
            default:
                if (!appendKeyValue("a", event.a) || !appendKeyValue("b", event.b) || !appendKeyValue("c", event.c)) {
                    return Result<void>::Failure(Error{ErrorCode::OutOfMemory, StringView("RHI.NullDevice"),
                                                       StringView("trace append failed"), 6});
                }
                break;
        }
        if (!AppendText(formatted, StringView("\n"))) {
            return Result<void>::Failure(
                    Error{ErrorCode::OutOfMemory, StringView("RHI.NullDevice"), StringView("trace append failed"), 7});
        }
    }
    outTrace = std::move(formatted);
    return Result<void>::Success();
}

} // namespace nova::rhi

#endif // NOVA_RHI_ENABLE_TEST_HOOKS

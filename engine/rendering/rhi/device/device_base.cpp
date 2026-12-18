#include "device/device_base.hpp"

#include <atomic>
#include <string.h>
#include <utility>

#include "binding/binding.hpp"
#include "binding/pipeline.hpp"
#include "commands/command_encoder.hpp"
#include "hash/hash.hpp"
#include "resources/format.hpp"

namespace nova::rhi {

namespace {

std::atomic<u32> g_deviceEpochCounter{0};
constexpr size_t kDirectWriteAlignment = 4;

[[nodiscard]] u32 NextDeviceEpoch() noexcept {
    u32 current = g_deviceEpochCounter.load(std::memory_order_relaxed);
    for (;;) {
        if (current >= kHandleEpochMask) {
            // Device epoch space exhausted: refuse wrap-around so stale handles
            // from retired device epochs can never alias a newly created device.
            return 0u;
        }
        const u32 next = current + 1u;
        if (g_deviceEpochCounter.compare_exchange_weak(current, next, std::memory_order_relaxed)) {
            return next;
        }
    }
}

[[nodiscard]] bool AppendText(String& out, StringView text) noexcept {
    return out.TryAppend(text);
}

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

[[nodiscard]] Feature CompressionFeatureForFormat(Format format) noexcept {
    switch (format) {
        case Format::BC1RGBAUnorm:
        case Format::BC2RGBAUnorm:
        case Format::BC3RGBAUnorm:
        case Format::BC4RUnorm:
        case Format::BC5RGUnorm:
        case Format::BC6HRGBUfloat:
        case Format::BC7RGBAUnorm:
            return Feature::TextureCompressionBC;
        case Format::ETC2RGB8Unorm:
        case Format::ETC2RGBA8Unorm:
            return Feature::TextureCompressionETC2;
        case Format::ASTC4x4Unorm:
            return Feature::TextureCompressionASTC;
        default:
            return Feature::None;
    }
}

} // namespace

RequirementReport CheckDeviceRequirements(const DeviceCaps& caps, const DeviceRequirements& requirements) noexcept {
    RequirementReport report;
    RequirementMismatch& mismatch = report.mismatch;
    mismatch.requestedBackend = requirements.backend;
    mismatch.actualBackend = caps.backend;
    mismatch.backendMismatch =
            requirements.backend != BackendType::Auto && requirements.backend != caps.backend;
    const u64 actualFeatures = static_cast<u64>(caps.features);
    mismatch.missingFeatures =
            static_cast<Feature>(static_cast<u64>(requirements.requiredFeatures) & ~actualFeatures);
    mismatch.missingOptionalFeatures =
            static_cast<Feature>(static_cast<u64>(requirements.optionalFeatures) & ~actualFeatures);
    if (requirements.checkLimits) {
        const Limits& requested = requirements.requiredLimits;
        const Limits& actual = caps.limits;
        auto checkLimit = [&](const char* field, u64 requestedValue, u64 actualValue) {
            if (requestedValue > actualValue && mismatch.failedLimitCount < mismatch.failedLimitFields.Size()) {
                const u32 index = mismatch.failedLimitCount++;
                mismatch.failedLimitFields[index] = field;
                mismatch.failedLimitRequested[index] = requestedValue;
                mismatch.failedLimitActual[index] = actualValue;
            }
        };
        checkLimit("maxTextureDimension2D", requested.maxTextureDimension2D, actual.maxTextureDimension2D);
        checkLimit("maxTextureDimension3D", requested.maxTextureDimension3D, actual.maxTextureDimension3D);
        checkLimit("maxTextureArrayLayers", requested.maxTextureArrayLayers, actual.maxTextureArrayLayers);
        checkLimit("maxBindGroups", requested.maxBindGroups, actual.maxBindGroups);
        checkLimit("maxBindingsPerBindGroup", requested.maxBindingsPerBindGroup, actual.maxBindingsPerBindGroup);
        checkLimit("maxSampledTexturesPerShaderStage", requested.maxSampledTexturesPerShaderStage,
                   actual.maxSampledTexturesPerShaderStage);
        checkLimit("maxColorAttachments", requested.maxColorAttachments, actual.maxColorAttachments);
        checkLimit("maxVertexBuffers", requested.maxVertexBuffers, actual.maxVertexBuffers);
        checkLimit("maxVertexAttributes", requested.maxVertexAttributes, actual.maxVertexAttributes);
        checkLimit("maxBufferSize", requested.maxBufferSize, actual.maxBufferSize);
        checkLimit("maxUniformBufferBindingSize", requested.maxUniformBufferBindingSize,
                   actual.maxUniformBufferBindingSize);
        checkLimit("maxStorageBufferBindingSize", requested.maxStorageBufferBindingSize,
                   actual.maxStorageBufferBindingSize);
    }
    report.satisfied = !mismatch.backendMismatch && mismatch.missingFeatures == Feature::None &&
                       mismatch.failedLimitCount == 0;
    return report;
}

Result<void> FormatRequirementMismatch(const RequirementMismatch& mismatch, AllocatorContext allocator,
                                       String& outDiagnostic) noexcept {
    if (!outDiagnostic.GetAllocator().IsValid()) {
        outDiagnostic = String(allocator);
    }
    if (!outDiagnostic.GetAllocator().IsValid()) {
        return Result<void>::Failure(Error{ErrorCode::InvalidArgument, StringView("RHI.Device"),
                                           StringView("diagnostic allocator is invalid"), 0});
    }
    if (!outDiagnostic.TryAssign(StringView())) {
        return Result<void>::Failure(
                Error{ErrorCode::OutOfMemory, StringView("RHI.Device"), StringView("diagnostic reset failed"), 0});
    }
    if (mismatch.backendMismatch) {
        if (!AppendText(outDiagnostic, StringView("backend requested ")) ||
            !AppendText(outDiagnostic, StringView(BackendTypeName(mismatch.requestedBackend))) ||
            !AppendText(outDiagnostic, StringView(" actual ")) ||
            !AppendText(outDiagnostic, StringView(BackendTypeName(mismatch.actualBackend))) ||
            !AppendText(outDiagnostic, StringView("; "))) {
            return Result<void>::Failure(Error{ErrorCode::OutOfMemory, StringView("RHI.Device"),
                                               StringView("diagnostic append failed"), 0});
        }
    }
    const char* featureNames[24] = {};
    const u32 requiredCount = AppendFeatureNames(mismatch.missingFeatures, featureNames, 24);
    for (u32 i = 0; i < requiredCount; ++i) {
        if (!AppendText(outDiagnostic, StringView("missing required feature: ")) ||
            !AppendText(outDiagnostic, StringView(featureNames[i])) ||
            !AppendText(outDiagnostic, StringView("; "))) {
            return Result<void>::Failure(Error{ErrorCode::OutOfMemory, StringView("RHI.Device"),
                                               StringView("diagnostic append failed"), 1});
        }
    }
    const u32 optionalCount = AppendFeatureNames(mismatch.missingOptionalFeatures, featureNames, 24);
    for (u32 i = 0; i < optionalCount; ++i) {
        if (!AppendText(outDiagnostic, StringView("missing optional feature: ")) ||
            !AppendText(outDiagnostic, StringView(featureNames[i])) ||
            !AppendText(outDiagnostic, StringView("; "))) {
            return Result<void>::Failure(Error{ErrorCode::OutOfMemory, StringView("RHI.Device"),
                                               StringView("diagnostic append failed"), 2});
        }
    }
    for (u32 i = 0; i < mismatch.failedLimitCount; ++i) {
        if (!AppendText(outDiagnostic, StringView("limit ")) ||
            !AppendText(outDiagnostic, StringView(mismatch.failedLimitFields[i])) ||
            !AppendText(outDiagnostic, StringView(" requested ")) ||
            !AppendNumber(outDiagnostic, mismatch.failedLimitRequested[i]) ||
            !AppendText(outDiagnostic, StringView(" actual ")) ||
            !AppendNumber(outDiagnostic, mismatch.failedLimitActual[i]) ||
            !AppendText(outDiagnostic, StringView("; "))) {
            return Result<void>::Failure(Error{ErrorCode::OutOfMemory, StringView("RHI.Device"),
                                               StringView("diagnostic append failed"), 3});
        }
    }
    return Result<void>::Success();
}

DeviceBase::DeviceBase(AllocatorContext allocator, const DeviceCaps& caps, const DeviceDesc& desc) noexcept
    : m_allocator(allocator), m_caps(caps), m_epoch(NextDeviceEpoch()) {
    bool ok = allocator.IsValid() && m_epoch != 0u;
    const size_t ringBytes = desc.uploadRingBytes == 0 ? kDefaultUploadRingBytes : desc.uploadRingBytes;
    if (ok) {
        ok = m_uploadRing.Initialize(allocator, ringBytes, m_epoch).IsOk();
    }
    if (ok) {
        ok = m_deferred.Initialize(allocator, 256).IsOk();
    }
    if (ok) {
        ok = m_buffers.Initialize(allocator, kInitialBufferCapacity, m_epoch, kDefaultResourceTableBudget).IsOk();
    }
    if (ok) {
        ok = m_textures.Initialize(allocator, kInitialTextureCapacity, m_epoch, kDefaultResourceTableBudget).IsOk();
    }
    if (ok) {
        ok = m_textureViews.Initialize(allocator, kInitialTextureViewCapacity, m_epoch, kDefaultResourceTableBudget)
                     .IsOk();
    }
    if (ok) {
        ok = m_samplers.Initialize(allocator, kInitialSamplerCapacity, m_epoch, 1024u).IsOk();
    }
    if (ok) {
        ok = m_shaders.Initialize(allocator, kInitialShaderCapacity, m_epoch, 1024u).IsOk();
    }
    if (ok) {
        ok = m_bindGroupLayouts.Initialize(allocator, kInitialBindGroupLayoutCapacity, m_epoch, 512u).IsOk();
    }
    if (ok) {
        ok = m_bindGroups.Initialize(allocator, kInitialBindGroupCapacity, m_epoch, kDefaultResourceTableBudget).IsOk();
    }
    if (ok) {
        ok = m_pipelineLayouts.Initialize(allocator, kInitialPipelineLayoutCapacity, m_epoch, 512u).IsOk();
    }
    if (ok) {
        ok = m_pipelines.Initialize(allocator, kInitialPipelineCapacity, m_epoch, 1024u).IsOk();
    }
    if (ok) {
        ok = m_fences.Initialize(allocator, kInitialFenceCapacity, m_epoch, 1024u).IsOk();
    }
#if NOVA_RHI_ENABLE_SWAPCHAIN
    if (ok) {
        ok = m_swapchains.Initialize(allocator, kInitialSwapchainCapacity, m_epoch, 128u).IsOk();
    }
#endif
    m_initialized = ok;
    m_lost = false;
    m_lostReason = ErrorCode::Ok;
    m_lastSubmittedValue = 0;
    m_completedValue = 0;
    m_lastSubmittedToken = SubmissionToken{};
    m_nextBackendId = 0;
    m_nextPreflightReservationId = 0;
    m_activePreflightReservationId = 0;
}

DeviceBase::~DeviceBase() = default;

#if defined(__GNUC__) || defined(__clang__)
#define NOVA_RHI_NOINLINE __attribute__((noinline))
#elif defined(_MSC_VER)
#define NOVA_RHI_NOINLINE __declspec(noinline)
#else
#define NOVA_RHI_NOINLINE
#endif

NOVA_RHI_NOINLINE Error DeviceBase::MakeShippingError(ErrorCode code, u32 position) noexcept {
    return Error{code, StringView(), StringView(), position};
}

#if !defined(NOVA_SHIPPING) || !NOVA_SHIPPING
Error DeviceBase::MakeError(ErrorCode code, const char* message, u32 position) noexcept {
    return Error{code, StringView("RHI.Device"), StringView(message), position};
}
#endif

Result<void> DeviceBase::EnsureOperational() const noexcept {
    if (!m_initialized) {
        return Result<void>::Failure(MakeError(ErrorCode::InvalidState, "device is not initialized"));
    }
    if (m_lost) {
        return Result<void>::Failure(
                MakeError(m_lostReason == ErrorCode::Ok ? ErrorCode::DeviceLost : m_lostReason, "device is lost"));
    }
    return Result<void>::Success();
}

Result<void> DeviceBase::EnsureInitialized() const noexcept {
    if (!m_initialized) {
        return Result<void>::Failure(MakeError(ErrorCode::InvalidState, "device is not initialized"));
    }
    return Result<void>::Success();
}

void DeviceBase::MarkDeviceLost(ErrorCode reason) noexcept {
    m_lost = true;
    m_lostReason = reason == ErrorCode::Ok ? ErrorCode::DeviceLost : reason;
    OnDeviceLostMarked(m_lostReason);
}

void DeviceBase::EnqueueAllDeferredForTeardown() noexcept {
    if (m_initialized) {
        (void)m_deferred.DestroyAll(&DeviceBase::DeferredDestroyThunk, this);
    }
}

u32 DeviceBase::AllocateNextDeviceEpoch() noexcept { return NextDeviceEpoch(); }

bool DeviceBase::IsResourceContentsInvalidated(ResourceKind kind, u64 handleRaw) const noexcept {
    if (!m_initialized) {
        return false;
    }
    ErrorCode code = ErrorCode::Ok;
    if (kind == ResourceKind::Buffer) {
        const BufferRecord* record = m_buffers.Find(BufferHandle(handleRaw), code);
        return record != nullptr && record->contentsInvalidated;
    }
    if (kind == ResourceKind::Texture) {
        const TextureRecord* record = m_textures.Find(TextureHandle(handleRaw), code);
        return record != nullptr && record->contentsInvalidated;
    }
    return false;
}

bool DeviceBase::IsCommandBufferPartiallyExecuted(u64 commandBufferId) const noexcept {
    if (commandBufferId == 0) {
        return false;
    }
    for (size_t i = 0; i < m_partiallyExecutedCommandIds.Size(); ++i) {
        if (m_partiallyExecutedCommandIds[i] == commandBufferId) {
            return true;
        }
    }
    return false;
}

void DeviceBase::ClearResourceContentsInvalidated(ResourceKind kind, u64 handleRaw) noexcept {
    ErrorCode code = ErrorCode::Ok;
    if (kind == ResourceKind::Buffer) {
        BufferRecord* record = m_buffers.Find(BufferHandle(handleRaw), code);
        if (record != nullptr) {
            record->contentsInvalidated = false;
        }
    } else if (kind == ResourceKind::Texture) {
        TextureRecord* record = m_textures.Find(TextureHandle(handleRaw), code);
        if (record != nullptr) {
            record->contentsInvalidated = false;
        }
    }
}

void DeviceBase::ResetPartialExecutionTracking() noexcept {
    for (size_t i = 0; i < m_partiallyExecutedCommandIds.Size(); ++i) {
        m_partiallyExecutedCommandIds[i] = 0u;
    }
    m_partiallyExecutedCursor = 0u;
}

Result<u32> DeviceBase::GetSamplerRefCount(SamplerHandle handle) const noexcept {
    const Result<void> initialized = EnsureInitialized();
    if (initialized.IsErr()) {
        return Result<u32>::Failure(initialized.GetError());
    }
    ErrorCode code = ErrorCode::Ok;
    const SamplerRecord* record = m_samplers.Find(handle, code);
    if (record == nullptr) {
        return Result<u32>::Failure(MakeError(code, "sampler handle is stale or invalid"));
    }
    return Result<u32>::Success(record->refCount);
}

bool DeviceBase::GetResourceBackendId(ResourceKind kind, u64 handleRaw, u64& outBackendId,
                                      ErrorCode& outError) const noexcept {
    outBackendId = 0;
    if (!m_initialized) {
        outError = ErrorCode::InvalidState;
        return false;
    }
    switch (kind) {
        case ResourceKind::Buffer: return m_buffers.GetBackendId(BufferHandle(handleRaw), outBackendId, outError);
        case ResourceKind::Texture: return m_textures.GetBackendId(TextureHandle(handleRaw), outBackendId, outError);
        case ResourceKind::TextureView:
            return m_textureViews.GetBackendId(TextureViewHandle(handleRaw), outBackendId, outError);
        case ResourceKind::Sampler: return m_samplers.GetBackendId(SamplerHandle(handleRaw), outBackendId, outError);
        case ResourceKind::ShaderModule:
            return m_shaders.GetBackendId(ShaderModuleHandle(handleRaw), outBackendId, outError);
        case ResourceKind::BindGroupLayout:
            return m_bindGroupLayouts.GetBackendId(BindGroupLayoutHandle(handleRaw), outBackendId, outError);
        case ResourceKind::BindGroup:
            return m_bindGroups.GetBackendId(BindGroupHandle(handleRaw), outBackendId, outError);
        case ResourceKind::PipelineLayout:
            return m_pipelineLayouts.GetBackendId(PipelineLayoutHandle(handleRaw), outBackendId, outError);
        case ResourceKind::RenderPipeline:
            return m_pipelines.GetBackendId(RenderPipelineHandle(handleRaw), outBackendId, outError);
        case ResourceKind::Fence: return m_fences.GetBackendId(FenceHandle(handleRaw), outBackendId, outError);
        case ResourceKind::Swapchain:
#if NOVA_RHI_ENABLE_SWAPCHAIN
            return m_swapchains.GetBackendId(SwapchainHandle(handleRaw), outBackendId, outError);
#else
            outError = ErrorCode::UnsupportedPlatform;
            return false;
#endif
    }
    outError = ErrorCode::InvalidArgument;
    return false;
}

bool DeviceBase::ResetResourceTablesForNewEpoch(u32 newEpoch) noexcept {
    if (!m_allocator.IsValid() || newEpoch == 0u || newEpoch > kHandleEpochMask) {
        return false;
    }
    m_epoch = newEpoch;
    m_uploadRing.ResetForNewEpoch(newEpoch);
    ResetPartialExecutionTracking();
    m_deferred.Reset();
    m_lastSubmittedValue = 0;
    m_completedValue = 0;
    m_lastSubmittedToken = SubmissionToken{};
    m_activePreflightReservationId = 0;
    m_buffers = ResourceTable<BufferTag, BufferRecord>();
    m_textures = ResourceTable<TextureTag, TextureRecord>();
    m_textureViews = ResourceTable<TextureViewTag, TextureViewRecord>();
    m_samplers = ResourceTable<SamplerTag, SamplerRecord>();
    m_shaders = ResourceTable<ShaderModuleTag, ShaderRecord>();
    m_bindGroupLayouts = ResourceTable<BindGroupLayoutTag, BindGroupLayoutRecord>();
    m_bindGroups = ResourceTable<BindGroupTag, BindGroupRecord>();
    m_pipelineLayouts = ResourceTable<PipelineLayoutTag, PipelineLayoutRecord>();
    m_pipelines = ResourceTable<RenderPipelineTag, RenderPipelineRecord>();
    m_fences = ResourceTable<FenceTag, FenceRecord>();
#if NOVA_RHI_ENABLE_SWAPCHAIN
    m_swapchains = ResourceTable<SwapchainTag, SwapchainRecord>();
#endif
    return m_buffers.Initialize(m_allocator, kInitialBufferCapacity, m_epoch, kDefaultResourceTableBudget).IsOk() &&
           m_textures.Initialize(m_allocator, kInitialTextureCapacity, m_epoch, kDefaultResourceTableBudget).IsOk() &&
           m_textureViews.Initialize(m_allocator, kInitialTextureViewCapacity, m_epoch, kDefaultResourceTableBudget)
                   .IsOk() &&
           m_samplers.Initialize(m_allocator, kInitialSamplerCapacity, m_epoch, 1024u).IsOk() &&
           m_shaders.Initialize(m_allocator, kInitialShaderCapacity, m_epoch, 1024u).IsOk() &&
           m_bindGroupLayouts.Initialize(m_allocator, kInitialBindGroupLayoutCapacity, m_epoch, 512u).IsOk() &&
           m_bindGroups.Initialize(m_allocator, kInitialBindGroupCapacity, m_epoch, kDefaultResourceTableBudget)
                   .IsOk() &&
           m_pipelineLayouts.Initialize(m_allocator, kInitialPipelineLayoutCapacity, m_epoch, 512u).IsOk() &&
           m_pipelines.Initialize(m_allocator, kInitialPipelineCapacity, m_epoch, 1024u).IsOk() &&
           m_fences.Initialize(m_allocator, kInitialFenceCapacity, m_epoch, 1024u).IsOk() &&
#if NOVA_RHI_ENABLE_SWAPCHAIN
           m_swapchains.Initialize(m_allocator, kInitialSwapchainCapacity, m_epoch, 128u).IsOk() &&
#endif
           m_deferred.Initialize(m_allocator, 256).IsOk();
}

Result<void> DeviceBase::ValidateAndTrackDirectBufferWrite(BufferHandle buffer, u64 offset, u64 sizeBytes) noexcept {
    const Result<void> operational = EnsureOperational();
    if (operational.IsErr()) {
        return operational;
    }
    ErrorCode code = ErrorCode::Ok;
    BufferRecord* record = m_buffers.Find(buffer, code);
    if (record == nullptr) {
        return Result<void>::Failure(MakeError(code, "buffer handle is stale or invalid"));
    }
    if (!HasUsage(record->desc.usage, BufferUsage::CopyDst) &&
        !HasUsage(record->desc.usage, BufferUsage::MapWrite)) {
        return Result<void>::Failure(
                MakeError(ErrorCode::InvalidArgument, "buffer usage does not allow host writes"));
    }
    if (sizeBytes == 0) {
        return Result<void>::Success();
    }
    if (offset > record->desc.size || sizeBytes > record->desc.size - offset) {
        return Result<void>::Failure(
                MakeError(ErrorCode::InvalidArgument, "write range exceeds buffer size"));
    }
    if (offset == 0 && sizeBytes == record->desc.size) {
        record->contentsInvalidated = false;
    }
    OnBufferWrite(buffer.value, offset, sizeBytes);
    return Result<void>::Success();
}

bool DeviceBase::ValidateTextureViewLive(TextureViewHandle view, ErrorCode& outCode) const noexcept {
    const TextureViewRecord* record = m_textureViews.Find(view, outCode);
    if (record == nullptr) {
        return false;
    }
    return m_textures.IsAlive(record->texture, outCode);
}

bool DeviceBase::ValidateBindGroupLive(BindGroupHandle group, ErrorCode& outCode) const noexcept {
    const BindGroupRecord* record = m_bindGroups.Find(group, outCode);
    if (record == nullptr) {
        return false;
    }
    if (!m_bindGroupLayouts.IsAlive(record->layout, outCode)) {
        return false;
    }
    for (size_t i = 0; i < record->entries.Size(); ++i) {
        const NormalizedBindGroupEntry* entry = record->entries.TryGet(i);
        if (entry == nullptr) {
            outCode = ErrorCode::InvalidState;
            return false;
        }
        if (entry->resource.kind == BindGroupResource::Kind::Buffer) {
            if (!m_buffers.IsAlive(BufferHandle(entry->resource.handle), outCode)) {
                return false;
            }
        } else if (entry->resource.kind == BindGroupResource::Kind::TextureView) {
            if (!ValidateTextureViewLive(TextureViewHandle(entry->resource.handle), outCode)) {
                return false;
            }
        } else if (entry->resource.kind == BindGroupResource::Kind::Sampler) {
            if (!m_samplers.IsAlive(SamplerHandle(entry->resource.handle), outCode)) {
                return false;
            }
        } else {
            outCode = ErrorCode::InvalidArgument;
            return false;
        }
    }
    outCode = ErrorCode::Ok;
    return true;
}

bool DeviceBase::ValidatePipelineLayoutLive(PipelineLayoutHandle layout, ErrorCode& outCode) const noexcept {
    const PipelineLayoutRecord* record = m_pipelineLayouts.Find(layout, outCode);
    if (record == nullptr) {
        return false;
    }
    for (size_t i = 0; i < record->layouts.Size(); ++i) {
        if (!m_bindGroupLayouts.IsAlive(*record->layouts.TryGet(i), outCode)) {
            return false;
        }
    }
    outCode = ErrorCode::Ok;
    return true;
}

bool DeviceBase::ValidateRenderPipelineLive(RenderPipelineHandle pipeline, ErrorCode& outCode) const noexcept {
    const RenderPipelineRecord* record = m_pipelines.Find(pipeline, outCode);
    if (record == nullptr) {
        return false;
    }
    if (!ValidatePipelineLayoutLive(record->info.layout, outCode)) {
        return false;
    }
    if (!m_shaders.IsAlive(record->info.vertexShader, outCode)) {
        return false;
    }
    if (!m_shaders.IsAlive(record->info.fragmentShader, outCode)) {
        return false;
    }
    outCode = ErrorCode::Ok;
    return true;
}

void DeviceBase::DeferredDestroyThunk(void* context, const DeletionRecord& record) noexcept {
    if (context != nullptr) {
        static_cast<DeviceBase*>(context)->OnBackendDestroy(record.kind, record.handleRaw, record.backendObjectId);
    }
}

void DeviceBase::OnBackendCreate(ResourceKind, u64, u64) noexcept {}
void DeviceBase::OnBackendRetire(ResourceKind, u64, u64, SubmissionToken) noexcept {}
void DeviceBase::OnBackendDestroy(ResourceKind, u64, u64) noexcept {}
Result<void> DeviceBase::OnBackendPreflightFrame(const FramePreflightRequest&) const noexcept {
    return Result<void>::Success();
}
void DeviceBase::OnSubmissionPublished(SubmissionToken, const CommandBuffer&) noexcept {}
void DeviceBase::OnBufferWrite(u64, u64, u64) noexcept {}
void DeviceBase::OnSwapchainPresented(u64, u32, SubmissionToken) noexcept {}
void DeviceBase::OnDeviceLostMarked(ErrorCode) noexcept {}
void DeviceBase::OnDeviceError(ErrorCode, const char*) noexcept {}

BackendType DeviceBase::GetBackendType() const noexcept { return m_caps.backend; }
DeviceTier DeviceBase::GetTier() const noexcept { return m_caps.tier; }
Feature DeviceBase::GetFeatures() const noexcept { return m_caps.features; }
const Limits& DeviceBase::GetLimits() const noexcept { return m_caps.limits; }
DeviceCaps DeviceBase::GetCaps() const noexcept { return m_caps; }
FormatCapabilities DeviceBase::GetFormatCapabilities(Format format) const noexcept {
    return nova::rhi::GetFormatCapabilities(format, m_caps.tier);
}
u32 DeviceBase::GetEpoch() const noexcept { return m_epoch; }
bool DeviceBase::IsLost() const noexcept { return m_lost; }
ErrorCode DeviceBase::LostReason() const noexcept { return m_lostReason; }

Result<BufferHandle> DeviceBase::CreateBuffer(const BufferDesc& desc) {
    const Result<void> operational = EnsureOperational();
    if (operational.IsErr()) {
        return Result<BufferHandle>::Failure(operational.GetError());
    }
    NormalizedBufferDesc normalized;
    const Result<void> normalize = NormalizeBufferDesc(desc, m_caps.limits, normalized);
    if (normalize.IsErr()) {
        return Result<BufferHandle>::Failure(
                MakeError(normalize.Code(), "buffer descriptor is invalid or exceeds limits", normalize.GetError().position));
    }
    if (HasUsage(normalized.usage, BufferUsage::Storage) &&
        !HasFeature(m_caps.features, Feature::StorageBuffer)) {
        return Result<BufferHandle>::Failure(
                MakeError(ErrorCode::UnsupportedPlatform, "StorageBuffer feature is unavailable"));
    }
    if (HasUsage(normalized.usage, BufferUsage::AccelerationStructure)) {
        return Result<BufferHandle>::Failure(
                MakeError(ErrorCode::UnsupportedPlatform, "acceleration structure buffers are unavailable"));
    }
    BufferRecord record;
    record.desc = normalized;
    const u64 backendId = ++m_nextBackendId;
    Result<BufferHandle> added = m_buffers.Add(std::move(record), backendId);
    if (added.IsErr()) {
        return added;
    }
    OnBackendCreate(ResourceKind::Buffer, added.Value().value, backendId);
    return added;
}

Result<TextureHandle> DeviceBase::CreateTexture(const TextureDesc& desc) {
    const Result<void> operational = EnsureOperational();
    if (operational.IsErr()) {
        return Result<TextureHandle>::Failure(operational.GetError());
    }
    NormalizedTextureDesc normalized;
    const Result<void> normalize = NormalizeTextureDesc(desc, m_caps.limits, normalized);
    if (normalize.IsErr()) {
        return Result<TextureHandle>::Failure(
                MakeError(normalize.Code(), "texture descriptor is invalid or unsupported", normalize.GetError().position));
    }
    const Feature compressionFeature = CompressionFeatureForFormat(normalized.format);
    if (compressionFeature != Feature::None && !HasFeature(m_caps.features, compressionFeature)) {
        return Result<TextureHandle>::Failure(
                MakeError(ErrorCode::UnsupportedPlatform, "compressed texture format feature is unavailable"));
    }
    if (HasUsage(normalized.usage, TextureUsage::Storage) &&
        !HasFeature(m_caps.features, Feature::StorageTexture)) {
        return Result<TextureHandle>::Failure(
                MakeError(ErrorCode::UnsupportedPlatform, "StorageTexture feature is unavailable"));
    }
    u64 byteSize = 0;
    const Result<void> sizeResult = ComputeTextureByteSize(normalized, byteSize);
    if (sizeResult.IsErr()) {
        return Result<TextureHandle>::Failure(
                MakeError(sizeResult.Code(), "texture byte size overflow", sizeResult.GetError().position));
    }
    TextureRecord record;
    record.desc = normalized;
    record.byteSize = byteSize;
    const u64 backendId = ++m_nextBackendId;
    Result<TextureHandle> added = m_textures.Add(std::move(record), backendId);
    if (added.IsErr()) {
        return added;
    }
    OnBackendCreate(ResourceKind::Texture, added.Value().value, backendId);
    return added;
}

Result<TextureViewHandle> DeviceBase::CreateTextureView(TextureHandle texture, const TextureViewDesc& desc) {
    const Result<void> operational = EnsureOperational();
    if (operational.IsErr()) {
        return Result<TextureViewHandle>::Failure(operational.GetError());
    }
    ErrorCode code = ErrorCode::Ok;
    TextureRecord* textureRecord = m_textures.Find(texture, code);
    if (textureRecord == nullptr) {
        return Result<TextureViewHandle>::Failure(
                MakeError(code, "texture handle is stale, cross-device, or invalid"));
    }
    NormalizedTextureViewDesc normalized;
    const Result<void> normalize = NormalizeTextureViewDesc(textureRecord->desc, desc, normalized);
    if (normalize.IsErr()) {
        return Result<TextureViewHandle>::Failure(
                MakeError(normalize.Code(), "texture view range or aspect is invalid", normalize.GetError().position));
    }
    TextureViewRecord record;
    record.texture = texture;
    record.desc = normalized;
    const u64 backendId = ++m_nextBackendId;
    Result<TextureViewHandle> added = m_textureViews.Add(std::move(record), backendId);
    if (added.IsErr()) {
        return added;
    }
    OnBackendCreate(ResourceKind::TextureView, added.Value().value, backendId);
    return added;
}

Result<SamplerHandle> DeviceBase::CreateSampler(const SamplerDesc& desc) {
    const Result<void> operational = EnsureOperational();
    if (operational.IsErr()) {
        return Result<SamplerHandle>::Failure(operational.GetError());
    }
    NormalizedSamplerDesc normalized;
    const Result<void> normalize = NormalizeSamplerDesc(desc, normalized);
    if (normalize.IsErr()) {
        return Result<SamplerHandle>::Failure(
                MakeError(normalize.Code(), "sampler descriptor is invalid or unsupported", normalize.GetError().position));
    }
    const u64 hash = HashSamplerDesc(normalized);
    const Span<ResourceTable<SamplerTag, SamplerRecord>::Slot> slots = m_samplers.Slots();
    for (size_t i = 0; i < slots.Size(); ++i) {
        if (slots[i].alive && slots[i].record.hash == hash &&
            SamplerDescEqual(slots[i].record.desc, normalized)) {
            if (slots[i].record.refCount == UINT32_MAX) {
                return Result<SamplerHandle>::Failure(
                        MakeError(ErrorCode::OutOfCapacity, "sampler reference count exhausted"));
            }
            ++slots[i].record.refCount;
            return Result<SamplerHandle>::Success(
                    MakeHandle<SamplerTag>(m_epoch, static_cast<u32>(i), slots[i].generation));
        }
    }
    SamplerRecord record;
    record.desc = normalized;
    record.hash = hash;
    record.refCount = 1u;
    const u64 backendId = ++m_nextBackendId;
    Result<SamplerHandle> added = m_samplers.Add(std::move(record), backendId);
    if (added.IsErr()) {
        return added;
    }
    OnBackendCreate(ResourceKind::Sampler, added.Value().value, backendId);
    return added;
}

Result<ShaderModuleHandle> DeviceBase::CreateShaderModule(const ShaderModuleDesc& desc) {
    const Result<void> operational = EnsureOperational();
    if (operational.IsErr()) {
        return Result<ShaderModuleHandle>::Failure(operational.GetError());
    }
    if (desc.stage == ShaderStage::Compute && !HasFeature(m_caps.features, Feature::Compute)) {
        return Result<ShaderModuleHandle>::Failure(
                MakeError(ErrorCode::UnsupportedPlatform, "Compute feature is unavailable"));
    }
    NormalizedShaderModuleDesc normalized;
    const Result<void> normalize = NormalizeShaderModuleDesc(desc, m_allocator, normalized);
    if (normalize.IsErr()) {
        return Result<ShaderModuleHandle>::Failure(
                MakeError(normalize.Code(), "shader module descriptor is invalid", normalize.GetError().position));
    }
    ShaderRecord record;
    record.desc = std::move(normalized);
    const u64 backendId = ++m_nextBackendId;
    Result<ShaderModuleHandle> added = m_shaders.Add(std::move(record), backendId);
    if (added.IsErr()) {
        return added;
    }
    OnBackendCreate(ResourceKind::ShaderModule, added.Value().value, backendId);
    return added;
}

Result<BindGroupLayoutHandle> DeviceBase::CreateBindGroupLayout(const BindGroupLayoutDesc& desc) {
    const Result<void> operational = EnsureOperational();
    if (operational.IsErr()) {
        return Result<BindGroupLayoutHandle>::Failure(operational.GetError());
    }
    NormalizedBindGroupLayoutDesc normalized;
    normalized.entries = Array<BindingLayoutEntry>(m_allocator);
    BackendBindingRemap remap;
    remap.bindings = Array<RemapBinding>(m_allocator);
    const Result<void> layoutResult =
            ValidateAndNormalizeBindGroupLayout(desc, m_caps.limits, normalized, nullptr);
    if (layoutResult.IsErr()) {
        return Result<BindGroupLayoutHandle>::Failure(
                MakeError(layoutResult.Code(), "bind group layout validation failed", layoutResult.GetError().position));
    }
    const Result<void> remapResult = BuildBackendBindingRemap(normalized, m_caps.limits, remap, nullptr);
    if (remapResult.IsErr()) {
        return Result<BindGroupLayoutHandle>::Failure(
                MakeError(remapResult.Code(), "backend binding remap validation failed", remapResult.GetError().position));
    }
    BindGroupLayoutRecord record;
    record.desc = std::move(normalized);
    record.remap = std::move(remap);
    const u64 backendId = ++m_nextBackendId;
    Result<BindGroupLayoutHandle> added = m_bindGroupLayouts.Add(std::move(record), backendId);
    if (added.IsErr()) {
        return added;
    }
    OnBackendCreate(ResourceKind::BindGroupLayout, added.Value().value, backendId);
    return added;
}

Result<BindGroupHandle> DeviceBase::CreateBindGroup(const BindGroupDesc& desc) {
    const Result<void> operational = EnsureOperational();
    if (operational.IsErr()) {
        return Result<BindGroupHandle>::Failure(operational.GetError());
    }
    ErrorCode code = ErrorCode::Ok;
    BindGroupLayoutRecord* layoutRecord = m_bindGroupLayouts.Find(desc.layout, code);
    if (layoutRecord == nullptr) {
        return Result<BindGroupHandle>::Failure(
                MakeError(code, "bind group layout handle is stale, cross-device, or invalid"));
    }
    Array<NormalizedBindGroupEntry> entries(m_allocator);
    const Result<void> normalize =
            NormalizeBindGroupDesc(desc, layoutRecord->desc, m_caps.limits, entries, nullptr);
    if (normalize.IsErr()) {
        return Result<BindGroupHandle>::Failure(
                MakeError(normalize.Code(), "bind group entry validation failed", normalize.GetError().position));
    }
    for (size_t i = 0; i < entries.Size(); ++i) {
        NormalizedBindGroupEntry* entry = entries.TryGet(i);
        BindingType bindingType = BindingType::UniformBuffer;
        for (size_t j = 0; j < layoutRecord->desc.entries.Size(); ++j) {
            const BindingLayoutEntry* layoutEntry = layoutRecord->desc.entries.TryGet(j);
            if (layoutEntry->binding == entry->binding) {
                bindingType = layoutEntry->type;
                break;
            }
        }
        if (entry->resource.kind == BindGroupResource::Kind::Buffer) {
            BufferRecord* buffer = m_buffers.Find(BufferHandle(entry->resource.handle), code);
            if (buffer == nullptr) {
                return Result<BindGroupHandle>::Failure(
                        MakeError(code, "bind group references a stale or invalid buffer",
                                  static_cast<u32>(i + 1)));
            }
            if (entry->resource.offset > buffer->desc.size) {
                return Result<BindGroupHandle>::Failure(
                        MakeError(ErrorCode::InvalidArgument, "bind group buffer offset exceeds buffer size",
                                  static_cast<u32>(i + 1)));
            }
            const u64 size = entry->resource.size == UINT64_MAX
                                     ? buffer->desc.size - entry->resource.offset
                                     : entry->resource.size;
            if (size > buffer->desc.size - entry->resource.offset) {
                return Result<BindGroupHandle>::Failure(
                        MakeError(ErrorCode::InvalidArgument, "bind group buffer range exceeds buffer size",
                                  static_cast<u32>(i + 1)));
            }
            if (bindingType == BindingType::UniformBuffer) {
                if (!HasUsage(buffer->desc.usage, BufferUsage::Uniform)) {
                    return Result<BindGroupHandle>::Failure(
                            MakeError(ErrorCode::InvalidArgument, "buffer binding type mismatch: buffer lacks Uniform usage",
                                      static_cast<u32>(i + 1)));
                }
                if (m_caps.limits.minUniformBufferOffsetAlignment == 0 ||
                    (entry->resource.offset % m_caps.limits.minUniformBufferOffsetAlignment) != 0) {
                    return Result<BindGroupHandle>::Failure(
                            MakeError(ErrorCode::InvalidAlignment, "uniform buffer binding offset misaligned",
                                      static_cast<u32>(i + 1)));
                }
                if (size > m_caps.limits.maxUniformBufferBindingSize) {
                    return Result<BindGroupHandle>::Failure(
                            MakeError(ErrorCode::OutOfCapacity, "uniform binding size exceeds device limit",
                                      static_cast<u32>(i + 1)));
                }
            } else {
                if (!HasUsage(buffer->desc.usage, BufferUsage::Storage)) {
                    return Result<BindGroupHandle>::Failure(
                            MakeError(ErrorCode::InvalidArgument, "buffer binding type mismatch: buffer lacks Storage usage",
                                      static_cast<u32>(i + 1)));
                }
                if (size > m_caps.limits.maxStorageBufferBindingSize) {
                    return Result<BindGroupHandle>::Failure(
                            MakeError(ErrorCode::OutOfCapacity, "storage binding size exceeds device limit",
                                      static_cast<u32>(i + 1)));
                }
            }
            entry->resource.size = size;
        } else if (entry->resource.kind == BindGroupResource::Kind::TextureView) {
            TextureViewRecord* view = m_textureViews.Find(TextureViewHandle(entry->resource.handle), code);
            if (view == nullptr) {
                return Result<BindGroupHandle>::Failure(
                        MakeError(code, "bind group references a stale or invalid texture view",
                                  static_cast<u32>(i + 1)));
            }
            TextureRecord* texture = m_textures.Find(view->texture, code);
            if (texture == nullptr) {
                return Result<BindGroupHandle>::Failure(
                        MakeError(code, "bind group texture view references an invalid texture",
                                  static_cast<u32>(i + 1)));
            }
            const FormatCapabilities caps = GetFormatCapabilities(texture->desc.format);
            if (bindingType == BindingType::SampledTexture) {
                if (!caps.sampled || caps.status != CapabilityStatus::Supported ||
                    !HasUsage(texture->desc.usage, TextureUsage::Sampled)) {
                    return Result<BindGroupHandle>::Failure(
                            MakeError(ErrorCode::UnsupportedPlatform,
                                      "sampled texture binding type mismatch or unsupported format",
                                      static_cast<u32>(i + 1)));
                }
            } else {
                if (!caps.storage || caps.status != CapabilityStatus::Supported ||
                    !HasUsage(texture->desc.usage, TextureUsage::Storage)) {
                    return Result<BindGroupHandle>::Failure(
                            MakeError(ErrorCode::UnsupportedPlatform,
                                      "storage texture binding type mismatch or unsupported format",
                                      static_cast<u32>(i + 1)));
                }
            }
        } else {
            SamplerRecord* sampler = m_samplers.Find(SamplerHandle(entry->resource.handle), code);
            if (sampler == nullptr) {
                return Result<BindGroupHandle>::Failure(
                        MakeError(code, "bind group references a stale or invalid sampler",
                                  static_cast<u32>(i + 1)));
            }
        }
    }
    BindGroupRecord record;
    record.layout = desc.layout;
    record.entries = std::move(entries);
    record.group = layoutRecord->desc.group;
    const u64 backendId = ++m_nextBackendId;
    Result<BindGroupHandle> added = m_bindGroups.Add(std::move(record), backendId);
    if (added.IsErr()) {
        return added;
    }
    OnBackendCreate(ResourceKind::BindGroup, added.Value().value, backendId);
    return added;
}

Result<PipelineLayoutHandle> DeviceBase::CreatePipelineLayout(const PipelineLayoutDesc& desc) {
    const Result<void> operational = EnsureOperational();
    if (operational.IsErr()) {
        return Result<PipelineLayoutHandle>::Failure(operational.GetError());
    }
    if (desc.layouts.Size() > m_caps.limits.maxBindGroups) {
        return Result<PipelineLayoutHandle>::Failure(
                MakeError(ErrorCode::OutOfCapacity, "pipeline layout has more groups than maxBindGroups"));
    }
    Array<BindGroupLayoutHandle> layouts(m_allocator);
    if (!layouts.Reserve(desc.layouts.Size())) {
        return Result<PipelineLayoutHandle>::Failure(
                MakeError(ErrorCode::OutOfMemory, "pipeline layout allocation failed"));
    }
    const size_t layoutCount = desc.layouts.Size();
    u64 hash = Hash64(&layoutCount, sizeof(layoutCount), 0x504C4159u);
    for (size_t i = 0; i < desc.layouts.Size(); ++i) {
        ErrorCode code = ErrorCode::Ok;
        BindGroupLayoutRecord* layoutRecord = m_bindGroupLayouts.Find(desc.layouts[i], code);
        if (layoutRecord == nullptr) {
            return Result<PipelineLayoutHandle>::Failure(
                    MakeError(code, "pipeline layout references a stale or invalid bind group layout",
                              static_cast<u32>(i + 1)));
        }
        if (layoutRecord->desc.group != static_cast<u32>(i)) {
            return Result<PipelineLayoutHandle>::Failure(
                    MakeError(ErrorCode::InvalidArgument,
                              "bind group layout group index does not match pipeline layout slot",
                              static_cast<u32>(i + 1)));
        }
        if (!layouts.TryPushBack(desc.layouts[i])) {
            return Result<PipelineLayoutHandle>::Failure(
                    MakeError(ErrorCode::OutOfMemory, "pipeline layout push failed"));
        }
        const u64 handleValue = desc.layouts[i].value;
        hash = Hash64(&handleValue, sizeof(handleValue), hash);
    }
    PipelineLayoutRecord record;
    record.layouts = std::move(layouts);
    record.hash = hash;
    const u64 backendId = ++m_nextBackendId;
    Result<PipelineLayoutHandle> added = m_pipelineLayouts.Add(std::move(record), backendId);
    if (added.IsErr()) {
        return added;
    }
    OnBackendCreate(ResourceKind::PipelineLayout, added.Value().value, backendId);
    return added;
}

NOVA_RHI_NOINLINE Result<void> DeviceBase::ValidateAndCopyPipelineProgram(
        const RenderPipelineDesc& desc, const PipelineLayoutRecord& layoutRecord,
        OwnedPipelineProgramDesc& outOwned) const noexcept {
    const Result<void> programResult =
            ValidatePipelineProgramDesc(*desc.programDesc, desc, m_caps.limits, m_caps.backend, nullptr);
    if (programResult.IsErr()) {
        return Result<void>::Failure(MakeError(programResult.Code(),
                                               "render pipeline programDesc validation failed",
                                               programResult.GetError().position));
    }
    auto findLayoutBinding = [&](u32 group, u32 binding, BindingType& outType,
                                 ShaderStage& outVisibility) noexcept -> bool {
        if (group >= layoutRecord.layouts.Size()) {
            return false;
        }
        ErrorCode bglCode = ErrorCode::Ok;
        const BindGroupLayoutRecord* bglRec = m_bindGroupLayouts.Find(*layoutRecord.layouts.TryGet(group), bglCode);
        if (bglRec == nullptr) {
            return false;
        }
        for (size_t e = 0; e < bglRec->desc.entries.Size(); ++e) {
            const BindingLayoutEntry* entry = bglRec->desc.entries.TryGet(e);
            if (entry != nullptr && entry->binding == binding) {
                outType = entry->type;
                outVisibility = entry->visibility;
                return true;
            }
        }
        return false;
    };
    for (size_t i = 0; i < desc.programDesc->uniformBlocks.Size(); ++i) {
        const PipelineUniformBlockMapping& block = desc.programDesc->uniformBlocks[i];
        BindingType type = BindingType::UniformBuffer;
        ShaderStage entryVis = ShaderStage::None;
        if (!findLayoutBinding(block.group, block.binding, type, entryVis) || type != BindingType::UniformBuffer ||
            (static_cast<u32>(entryVis) & static_cast<u32>(block.visibility)) !=
                    static_cast<u32>(block.visibility)) {
            return Result<void>::Failure(
                    MakeError(ErrorCode::InvalidArgument,
                              "programDesc uniform block does not match PipelineLayout UniformBuffer entry or visibility",
                              static_cast<u32>(i + 1)));
        }
    }
    for (size_t i = 0; i < desc.programDesc->combinedSamplers.Size(); ++i) {
        const PipelineCombinedSamplerMapping& pair = desc.programDesc->combinedSamplers[i];
        BindingType imgType = BindingType::UniformBuffer;
        BindingType sampType = BindingType::UniformBuffer;
        ShaderStage imgVis = ShaderStage::None;
        ShaderStage sampVis = ShaderStage::None;
        if (!findLayoutBinding(pair.imageGroup, pair.imageBinding, imgType, imgVis) ||
            imgType != BindingType::SampledTexture ||
            !findLayoutBinding(pair.samplerGroup, pair.samplerBinding, sampType, sampVis) ||
            sampType != BindingType::Sampler ||
            (static_cast<u32>(imgVis) & static_cast<u32>(pair.visibility)) != static_cast<u32>(pair.visibility) ||
            (static_cast<u32>(sampVis) & static_cast<u32>(pair.visibility)) != static_cast<u32>(pair.visibility)) {
            return Result<void>::Failure(
                    MakeError(ErrorCode::InvalidArgument,
                              "programDesc combined sampler does not match PipelineLayout SampledTexture/Sampler entries or visibility",
                              static_cast<u32>(i + 1)));
        }
    }
    return CopyPipelineProgramDesc(*desc.programDesc, m_allocator, outOwned);
}

Result<RenderPipelineHandle> DeviceBase::CreateRenderPipeline(const RenderPipelineDesc& desc) {
    const Result<void> operational = EnsureOperational();
    if (operational.IsErr()) {
        return Result<RenderPipelineHandle>::Failure(operational.GetError());
    }
    ErrorCode code = ErrorCode::Ok;
    PipelineLayoutRecord* layoutRecord = m_pipelineLayouts.Find(desc.layout, code);
    if (layoutRecord == nullptr) {
        return Result<RenderPipelineHandle>::Failure(
                MakeError(code, "render pipeline layout handle is stale or invalid"));
    }
    ShaderRecord* vertexShader = m_shaders.Find(desc.vertexShader, code);
    if (vertexShader == nullptr) {
        return Result<RenderPipelineHandle>::Failure(MakeError(code, "vertex shader handle is stale or invalid"));
    }
    ShaderRecord* fragmentShader = m_shaders.Find(desc.fragmentShader, code);
    if (fragmentShader == nullptr) {
        return Result<RenderPipelineHandle>::Failure(MakeError(code, "fragment shader handle is stale or invalid"));
    }
    if (vertexShader->desc.stage != ShaderStage::Vertex) {
        return Result<RenderPipelineHandle>::Failure(
                MakeError(ErrorCode::InvalidArgument, "vertex shader module is not a Vertex stage module"));
    }
    if (fragmentShader->desc.stage != ShaderStage::Fragment) {
        return Result<RenderPipelineHandle>::Failure(
                MakeError(ErrorCode::InvalidArgument, "fragment shader module is not a Fragment stage module"));
    }
    CompiledVertexLayout compiled;
    const Result<void> vertexResult =
            CompileVertexLayout(desc.vertexLayout, m_caps.limits, m_allocator, compiled, nullptr);
    if (vertexResult.IsErr()) {
        return Result<RenderPipelineHandle>::Failure(
                MakeError(vertexResult.Code(), "vertex layout compilation failed", vertexResult.GetError().position));
    }
    const Result<void> stateResult = ValidateRenderPipelineState(desc, m_caps.limits, nullptr, m_caps.tier);
    if (stateResult.IsErr()) {
        return Result<RenderPipelineHandle>::Failure(
                MakeError(stateResult.Code(), "render pipeline state validation failed", stateResult.GetError().position));
    }
    OwnedPipelineProgramDesc ownedProgramDesc;
    if (desc.programDesc != nullptr) {
        const Result<void> progOk = ValidateAndCopyPipelineProgram(desc, *layoutRecord, ownedProgramDesc);
        if (progOk.IsErr()) {
            return Result<RenderPipelineHandle>::Failure(progOk.GetError());
        }
    }
    RenderPipelineInfo info;
    info.layout = desc.layout;
    info.vertexShader = desc.vertexShader;
    info.fragmentShader = desc.fragmentShader;
    info.vertexBuffers = std::move(compiled.buffers);
    info.vertexAttributes = std::move(compiled.attributes);
    info.vertexLayoutHash = compiled.hash;
    info.colorTargetCount = static_cast<u32>(desc.colorTargets.Size());
    for (u32 i = 0; i < info.colorTargetCount && i < info.colorFormats.Size(); ++i) {
        info.colorFormats[i] = desc.colorTargets[i].format;
        info.colorTargets[i] = desc.colorTargets[i];
    }
    info.depthFormat = desc.depthStencil.format;
    info.sampleCount = desc.sampleCount;
    info.primitive = desc.primitive;
    info.depthStencil = desc.depthStencil;
    if (desc.programDesc != nullptr) {
        info.hasProgramDesc = true;
        info.programDesc = std::move(ownedProgramDesc);
    }
    info.key = ComputePipelineKey(desc, compiled.hash);
    RenderPipelineRecord record;
    record.info = std::move(info);
    const u64 backendId = ++m_nextBackendId;
    Result<RenderPipelineHandle> added = m_pipelines.Add(std::move(record), backendId);
    if (added.IsErr()) {
        return added;
    }
    OnBackendCreate(ResourceKind::RenderPipeline, added.Value().value, backendId);
    return added;
}

Result<FenceHandle> DeviceBase::CreateFence(u64 initialValue) {
    const Result<void> operational = EnsureOperational();
    if (operational.IsErr()) {
        return Result<FenceHandle>::Failure(operational.GetError());
    }
    FenceRecord record;
    record.value = initialValue;
    const u64 backendId = ++m_nextBackendId;
    Result<FenceHandle> added = m_fences.Add(std::move(record), backendId);
    if (added.IsErr()) {
        return added;
    }
    OnBackendCreate(ResourceKind::Fence, added.Value().value, backendId);
    return added;
}

#if NOVA_RHI_ENABLE_SWAPCHAIN
Result<void> DeviceBase::CreateSwapchainImages(Extent2D extent, Format format, u32 imageCount,
                                              Array<TextureHandle>& outTextures,
                                              Array<TextureViewHandle>& outViews) noexcept {
    outTextures = Array<TextureHandle>(m_allocator);
    outViews = Array<TextureViewHandle>(m_allocator);
    if (!outTextures.Reserve(imageCount) || !outViews.Reserve(imageCount)) {
        return Result<void>::Failure(MakeError(ErrorCode::OutOfMemory, "swapchain image table allocation failed"));
    }
    for (u32 i = 0; i < imageCount; ++i) {
        TextureDesc textureDesc;
        textureDesc.label = StringView("SwapchainImage");
        textureDesc.dimension = TextureDimension::Dim2D;
        textureDesc.format = format;
        textureDesc.extent.width = extent.width;
        textureDesc.extent.height = extent.height;
        textureDesc.extent.depth = 1;
        textureDesc.mipLevels = 1;
        textureDesc.arrayLayers = 1;
        textureDesc.sampleCount = 1;
        textureDesc.usage = TextureUsage::ColorAttachment | TextureUsage::Sampled | TextureUsage::CopySrc |
                            TextureUsage::CopyDst | TextureUsage::Present;
        const Result<TextureHandle> texture = CreateTexture(textureDesc);
        if (texture.IsErr()) {
            for (size_t j = 0; j < outViews.Size(); ++j) {
                const TextureViewHandle view = outViews.Data()[j];
                (void)DestroyTextureView(view);
            }
            for (size_t j = 0; j < outTextures.Size(); ++j) {
                const TextureHandle created = outTextures.Data()[j];
                (void)DestroyTexture(created);
            }
            return Result<void>::Failure(texture.GetError());
        }
        if (!outTextures.TryPushBack(texture.Value())) {
            (void)DestroyTexture(texture.Value());
            for (size_t j = 0; j < outViews.Size(); ++j) {
                const TextureViewHandle createdView = outViews.Data()[j];
                (void)DestroyTextureView(createdView);
            }
            for (size_t j = 0; j < outTextures.Size(); ++j) {
                const TextureHandle created = outTextures.Data()[j];
                (void)DestroyTexture(created);
            }
            return Result<void>::Failure(MakeError(ErrorCode::OutOfMemory, "swapchain texture push failed"));
        }
        TextureViewDesc viewDesc;
        viewDesc.label = StringView("SwapchainImageView");
        const Result<TextureViewHandle> view = CreateTextureView(texture.Value(), viewDesc);
        if (view.IsErr()) {
            for (size_t j = 0; j < outViews.Size(); ++j) {
                const TextureViewHandle createdView = outViews.Data()[j];
                (void)DestroyTextureView(createdView);
            }
            for (size_t j = 0; j < outTextures.Size(); ++j) {
                const TextureHandle created = outTextures.Data()[j];
                (void)DestroyTexture(created);
            }
            return Result<void>::Failure(view.GetError());
        }
        if (!outViews.TryPushBack(view.Value())) {
            (void)DestroyTextureView(view.Value());
            for (size_t j = 0; j < outViews.Size(); ++j) {
                const TextureViewHandle createdView = outViews.Data()[j];
                (void)DestroyTextureView(createdView);
            }
            for (size_t j = 0; j < outTextures.Size(); ++j) {
                const TextureHandle created = outTextures.Data()[j];
                (void)DestroyTexture(created);
            }
            return Result<void>::Failure(MakeError(ErrorCode::OutOfMemory, "swapchain view push failed"));
        }
    }
    return Result<void>::Success();
}

Result<SwapchainHandle> DeviceBase::CreateSwapchain(const SwapchainDesc& desc) {
    const Result<void> operational = EnsureOperational();
    if (operational.IsErr()) {
        return Result<SwapchainHandle>::Failure(operational.GetError());
    }
    if (desc.surface == nullptr || desc.imageCount == 0 || desc.imageCount > 8) {
        return Result<SwapchainHandle>::Failure(
                MakeError(ErrorCode::InvalidArgument, "swapchain requires surface and imageCount 1..8"));
    }
    const SurfaceState surfaceState = desc.surface->State();
    if (surfaceState == SurfaceState::Lost) {
        return Result<SwapchainHandle>::Failure(MakeError(ErrorCode::SurfaceLost, "surface is lost"));
    }
    if (surfaceState == SurfaceState::Minimized || surfaceState == SurfaceState::OutOfDate) {
        return Result<SwapchainHandle>::Failure(
                MakeError(ErrorCode::InvalidState, "surface is minimized or out of date"));
    }
    Extent2D extent{desc.width, desc.height};
    if (extent.width == 0 || extent.height == 0) {
        extent = desc.surface->Extent();
    }
    if (extent.width == 0 || extent.height == 0) {
        return Result<SwapchainHandle>::Failure(MakeError(ErrorCode::InvalidState, "zero-size swapchain extent"));
    }
    if (!IsKnownFormat(desc.format) || !IsColorFormat(desc.format) ||
        !nova::rhi::GetFormatCapabilities(desc.format, m_caps.tier).renderAttachment) {
        return Result<SwapchainHandle>::Failure(
                MakeError(ErrorCode::InvalidArgument, "swapchain format cannot be presented"));
    }
    Array<TextureHandle> textures;
    Array<TextureViewHandle> views;
    const Result<void> images = CreateSwapchainImages(extent, desc.format, desc.imageCount, textures, views);
    if (images.IsErr()) {
        return Result<SwapchainHandle>::Failure(images.GetError());
    }
    SwapchainRecord record;
    record.surface = desc.surface;
    record.extent = extent;
    record.format = desc.format;
    record.textures = std::move(textures);
    record.views = std::move(views);
    record.nextImage = 0;
    record.acquired = false;
    record.acquiredIndex = 0;
    const u64 backendId = ++m_nextBackendId;
    Result<SwapchainHandle> added = m_swapchains.Add(std::move(record), backendId);
    if (added.IsErr()) {
        for (size_t i = 0; i < record.views.Size(); ++i) {
            (void)DestroyTextureView(*record.views.TryGet(i));
        }
        for (size_t i = 0; i < record.textures.Size(); ++i) {
            (void)DestroyTexture(*record.textures.TryGet(i));
        }
        return added;
    }
    OnBackendCreate(ResourceKind::Swapchain, added.Value().value, backendId);
    return added;
}
#else
Result<SwapchainHandle> DeviceBase::CreateSwapchain(const SwapchainDesc&) {
    return Result<SwapchainHandle>::Failure(MakeShippingError(ErrorCode::UnsupportedPlatform));
}
#endif

template <typename Tag, typename Record>
Result<void> DeviceBase::BeginDestroy(ResourceTable<Tag, Record>& table, Handle<Tag> handle,
                                      ResourceKind kind) noexcept {
    const Result<void> operational = EnsureOperational();
    if (operational.IsErr()) {
        return operational;
    }
    ErrorCode code = ErrorCode::Ok;
    u64 backendId = 0;
    if (!table.GetBackendId(handle, backendId, code)) {
        OnDeviceError(code, ResourceKindName(kind));
        return Result<void>::Failure(
                MakeError(code, "destroy target handle is stale, cross-device, or invalid"));
    }
    const bool inFlight = m_lastSubmittedToken.IsValid() && m_completedValue < m_lastSubmittedToken.value;
    if (inFlight) {
        const Result<void> enqueued =
                m_deferred.Enqueue(backendId, kind, handle.value, backendId, m_lastSubmittedToken);
        if (enqueued.IsErr()) {
            return Result<void>::Failure(
                    MakeError(enqueued.Code(), "deferred deletion queue full or invalid"));
        }
    }
    u64 removedBackendId = 0;
    if (!table.Remove(handle, code, removedBackendId)) {
        OnDeviceError(code, ResourceKindName(kind));
        return Result<void>::Failure(
                MakeError(code, "destroy target handle became invalid"));
    }
    if (inFlight) {
        OnBackendRetire(kind, handle.value, backendId, m_lastSubmittedToken);
    } else {
        OnBackendDestroy(kind, handle.value, backendId);
    }
    return Result<void>::Success();
}

bool DeviceBase::BufferReferencedByBindGroup(u64 handleRaw) const noexcept {
    const auto slots = m_bindGroups.Slots();
    for (size_t i = 0; i < slots.Size(); ++i) {
        if (!slots[i].alive) {
            continue;
        }
        const Array<NormalizedBindGroupEntry>& entries = slots[i].record.entries;
        for (size_t j = 0; j < entries.Size(); ++j) {
            const NormalizedBindGroupEntry* entry = entries.TryGet(j);
            if (entry->resource.kind == BindGroupResource::Kind::Buffer && entry->resource.handle == handleRaw) {
                return true;
            }
        }
    }
    return false;
}

bool DeviceBase::TextureViewReferencedByBindGroup(u64 handleRaw) const noexcept {
    const auto slots = m_bindGroups.Slots();
    for (size_t i = 0; i < slots.Size(); ++i) {
        if (!slots[i].alive) {
            continue;
        }
        const Array<NormalizedBindGroupEntry>& entries = slots[i].record.entries;
        for (size_t j = 0; j < entries.Size(); ++j) {
            const NormalizedBindGroupEntry* entry = entries.TryGet(j);
            if (entry->resource.kind == BindGroupResource::Kind::TextureView &&
                entry->resource.handle == handleRaw) {
                return true;
            }
        }
    }
    return false;
}

bool DeviceBase::SamplerReferencedByBindGroup(u64 handleRaw) const noexcept {
    const auto slots = m_bindGroups.Slots();
    for (size_t i = 0; i < slots.Size(); ++i) {
        if (!slots[i].alive) {
            continue;
        }
        const Array<NormalizedBindGroupEntry>& entries = slots[i].record.entries;
        for (size_t j = 0; j < entries.Size(); ++j) {
            const NormalizedBindGroupEntry* entry = entries.TryGet(j);
            if (entry->resource.kind == BindGroupResource::Kind::Sampler && entry->resource.handle == handleRaw) {
                return true;
            }
        }
    }
    return false;
}

bool DeviceBase::LayoutReferenced(u64 layoutHandleRaw) const noexcept {
    const auto groups = m_bindGroups.Slots();
    for (size_t i = 0; i < groups.Size(); ++i) {
        if (groups[i].alive && groups[i].record.layout.value == layoutHandleRaw) {
            return true;
        }
    }
    const auto layouts = m_pipelineLayouts.Slots();
    for (size_t i = 0; i < layouts.Size(); ++i) {
        if (!layouts[i].alive) {
            continue;
        }
        const Array<BindGroupLayoutHandle>& list = layouts[i].record.layouts;
        for (size_t j = 0; j < list.Size(); ++j) {
            if (list.Data()[j].value == layoutHandleRaw) {
                return true;
            }
        }
    }
    return false;
}

bool DeviceBase::TextureReferencedByView(TextureHandle texture) const noexcept {
    const auto slots = m_textureViews.Slots();
    for (size_t i = 0; i < slots.Size(); ++i) {
        if (slots[i].alive && slots[i].record.texture == texture) {
            return true;
        }
    }
    return false;
}

bool DeviceBase::ShaderReferencedByPipeline(ShaderModuleHandle shader) const noexcept {
    const auto slots = m_pipelines.Slots();
    for (size_t i = 0; i < slots.Size(); ++i) {
        if (!slots[i].alive) {
            continue;
        }
        const RenderPipelineInfo& info = slots[i].record.info;
        if (info.vertexShader == shader || info.fragmentShader == shader) {
            return true;
        }
    }
    return false;
}

bool DeviceBase::PipelineLayoutReferencedByPipeline(PipelineLayoutHandle layout) const noexcept {
    const auto slots = m_pipelines.Slots();
    for (size_t i = 0; i < slots.Size(); ++i) {
        if (slots[i].alive && slots[i].record.info.layout == layout) {
            return true;
        }
    }
    return false;
}

Result<void> DeviceBase::DestroyBuffer(BufferHandle handle) {
    const Result<void> operational = EnsureOperational();
    if (operational.IsErr()) {
        return operational;
    }
    if (BufferReferencedByBindGroup(handle.value)) {
        return Result<void>::Failure(
                MakeError(ErrorCode::InvalidState, "buffer is still referenced by a live bind group"));
    }
    return BeginDestroy(m_buffers, handle, ResourceKind::Buffer);
}

Result<void> DeviceBase::DestroyTexture(TextureHandle handle) {
    const Result<void> operational = EnsureOperational();
    if (operational.IsErr()) {
        return operational;
    }
    if (TextureReferencedByView(handle)) {
        return Result<void>::Failure(
                MakeError(ErrorCode::InvalidState, "texture is still referenced by a live texture view"));
    }
    return BeginDestroy(m_textures, handle, ResourceKind::Texture);
}

Result<void> DeviceBase::DestroyTextureView(TextureViewHandle handle) {
    const Result<void> operational = EnsureOperational();
    if (operational.IsErr()) {
        return operational;
    }
    if (TextureViewReferencedByBindGroup(handle.value)) {
        return Result<void>::Failure(
                MakeError(ErrorCode::InvalidState, "texture view is still referenced by a live bind group"));
    }
    return BeginDestroy(m_textureViews, handle, ResourceKind::TextureView);
}

Result<void> DeviceBase::DestroySampler(SamplerHandle handle) {
    const Result<void> operational = EnsureOperational();
    if (operational.IsErr()) {
        return operational;
    }
    ErrorCode code = ErrorCode::Ok;
    SamplerRecord* record = m_samplers.Find(handle, code);
    if (record == nullptr) {
        OnDeviceError(code, ResourceKindName(ResourceKind::Sampler));
        return Result<void>::Failure(
                MakeError(code, "destroy target handle is stale, cross-device, or invalid"));
    }
    if (record->refCount > 1u) {
        --record->refCount;
        return Result<void>::Success();
    }
    if (SamplerReferencedByBindGroup(handle.value)) {
        return Result<void>::Failure(
                MakeError(ErrorCode::InvalidState, "sampler is still referenced by a live bind group"));
    }
    return BeginDestroy(m_samplers, handle, ResourceKind::Sampler);
}

Result<void> DeviceBase::DestroyShaderModule(ShaderModuleHandle handle) {
    const Result<void> operational = EnsureOperational();
    if (operational.IsErr()) {
        return operational;
    }
    if (ShaderReferencedByPipeline(handle)) {
        return Result<void>::Failure(
                MakeError(ErrorCode::InvalidState, "shader module is still referenced by a live render pipeline"));
    }
    return BeginDestroy(m_shaders, handle, ResourceKind::ShaderModule);
}

Result<void> DeviceBase::DestroyBindGroupLayout(BindGroupLayoutHandle handle) {
    const Result<void> operational = EnsureOperational();
    if (operational.IsErr()) {
        return operational;
    }
    if (LayoutReferenced(handle.value)) {
        return Result<void>::Failure(
                MakeError(ErrorCode::InvalidState, "bind group layout is still referenced by a bind group or pipeline layout"));
    }
    return BeginDestroy(m_bindGroupLayouts, handle, ResourceKind::BindGroupLayout);
}

Result<void> DeviceBase::DestroyBindGroup(BindGroupHandle handle) {
    return BeginDestroy(m_bindGroups, handle, ResourceKind::BindGroup);
}

Result<void> DeviceBase::DestroyPipelineLayout(PipelineLayoutHandle handle) {
    const Result<void> operational = EnsureOperational();
    if (operational.IsErr()) {
        return operational;
    }
    if (PipelineLayoutReferencedByPipeline(handle)) {
        return Result<void>::Failure(
                MakeError(ErrorCode::InvalidState, "pipeline layout is still referenced by a live render pipeline"));
    }
    return BeginDestroy(m_pipelineLayouts, handle, ResourceKind::PipelineLayout);
}

Result<void> DeviceBase::DestroyRenderPipeline(RenderPipelineHandle handle) {
    return BeginDestroy(m_pipelines, handle, ResourceKind::RenderPipeline);
}

Result<void> DeviceBase::DestroyFence(FenceHandle handle) {
    return BeginDestroy(m_fences, handle, ResourceKind::Fence);
}

#if NOVA_RHI_ENABLE_SWAPCHAIN
Result<void> DeviceBase::DestroySwapchain(SwapchainHandle handle) {
    const Result<void> operational = EnsureOperational();
    if (operational.IsErr()) {
        return operational;
    }
    ErrorCode code = ErrorCode::Ok;
    SwapchainRecord* record = m_swapchains.Find(handle, code);
    if (record == nullptr) {
        return Result<void>::Failure(
                MakeError(code, "swapchain handle is stale, cross-device, or invalid"));
    }
    if (record->acquired) {
        return Result<void>::Failure(
                MakeError(ErrorCode::InvalidState, "swapchain still has an acquired image"));
    }
    for (size_t i = 0; i < record->views.Size(); ++i) {
        const Result<void> destroyed = DestroyTextureView(*record->views.TryGet(i));
        if (destroyed.IsErr()) {
            return destroyed;
        }
    }
    for (size_t i = 0; i < record->textures.Size(); ++i) {
        const Result<void> destroyed = DestroyTexture(*record->textures.TryGet(i));
        if (destroyed.IsErr()) {
            return destroyed;
        }
    }
    return BeginDestroy(m_swapchains, handle, ResourceKind::Swapchain);
}
#else
Result<void> DeviceBase::DestroySwapchain(SwapchainHandle) {
    return Result<void>::Failure(MakeShippingError(ErrorCode::UnsupportedPlatform));
}
#endif

Result<void> DeviceBase::DestroyResource(ResourceKind kind, u64 handleRaw) {
    switch (kind) {
        case ResourceKind::Buffer: return DestroyBuffer(BufferHandle(handleRaw));
        case ResourceKind::Texture: return DestroyTexture(TextureHandle(handleRaw));
        case ResourceKind::TextureView: return DestroyTextureView(TextureViewHandle(handleRaw));
        case ResourceKind::Sampler: return DestroySampler(SamplerHandle(handleRaw));
        case ResourceKind::ShaderModule: return DestroyShaderModule(ShaderModuleHandle(handleRaw));
        case ResourceKind::BindGroupLayout: return DestroyBindGroupLayout(BindGroupLayoutHandle(handleRaw));
        case ResourceKind::BindGroup: return DestroyBindGroup(BindGroupHandle(handleRaw));
        case ResourceKind::PipelineLayout: return DestroyPipelineLayout(PipelineLayoutHandle(handleRaw));
        case ResourceKind::RenderPipeline: return DestroyRenderPipeline(RenderPipelineHandle(handleRaw));
        case ResourceKind::Fence: return DestroyFence(FenceHandle(handleRaw));
        case ResourceKind::Swapchain: return DestroySwapchain(SwapchainHandle(handleRaw));
    }
    return Result<void>::Failure(MakeError(ErrorCode::InvalidArgument, "unknown resource kind"));
}

Result<NormalizedBufferDesc> DeviceBase::GetBufferDesc(BufferHandle handle) const {
    const Result<void> initialized = EnsureInitialized();
    if (initialized.IsErr()) {
        return Result<NormalizedBufferDesc>::Failure(initialized.GetError());
    }
    ErrorCode code = ErrorCode::Ok;
    const BufferRecord* record = m_buffers.Find(handle, code);
    if (record == nullptr) {
        return Result<NormalizedBufferDesc>::Failure(MakeError(code, "buffer handle is stale or invalid"));
    }
    return Result<NormalizedBufferDesc>::Success(record->desc);
}

Result<NormalizedTextureDesc> DeviceBase::GetTextureDesc(TextureHandle handle) const {
    const Result<void> initialized = EnsureInitialized();
    if (initialized.IsErr()) {
        return Result<NormalizedTextureDesc>::Failure(initialized.GetError());
    }
    ErrorCode code = ErrorCode::Ok;
    const TextureRecord* record = m_textures.Find(handle, code);
    if (record == nullptr) {
        return Result<NormalizedTextureDesc>::Failure(MakeError(code, "texture handle is stale or invalid"));
    }
    return Result<NormalizedTextureDesc>::Success(record->desc);
}

Result<TextureHandle> DeviceBase::GetTextureViewTexture(TextureViewHandle view) const {
    const Result<void> initialized = EnsureInitialized();
    if (initialized.IsErr()) {
        return Result<TextureHandle>::Failure(initialized.GetError());
    }
    ErrorCode code = ErrorCode::Ok;
    const TextureViewRecord* record = m_textureViews.Find(view, code);
    if (record == nullptr) {
        return Result<TextureHandle>::Failure(MakeError(code, "texture view handle is stale or invalid"));
    }
    if (!m_textures.IsAlive(record->texture, code)) {
        return Result<TextureHandle>::Failure(MakeError(code, "texture view underlying texture is stale or invalid"));
    }
    return Result<TextureHandle>::Success(record->texture);
}

Result<NormalizedTextureViewDesc> DeviceBase::GetTextureViewDesc(TextureViewHandle view) const {
    const Result<void> initialized = EnsureInitialized();
    if (initialized.IsErr()) {
        return Result<NormalizedTextureViewDesc>::Failure(initialized.GetError());
    }
    ErrorCode code = ErrorCode::Ok;
    const TextureViewRecord* record = m_textureViews.Find(view, code);
    if (record == nullptr) {
        return Result<NormalizedTextureViewDesc>::Failure(MakeError(code, "texture view handle is stale or invalid"));
    }
    if (!m_textures.IsAlive(record->texture, code)) {
        return Result<NormalizedTextureViewDesc>::Failure(
                MakeError(code, "texture view underlying texture is stale or invalid"));
    }
    return Result<NormalizedTextureViewDesc>::Success(record->desc);
}

Result<ShaderStage> DeviceBase::GetShaderStage(ShaderModuleHandle shader) const {
    const Result<void> initialized = EnsureInitialized();
    if (initialized.IsErr()) {
        return Result<ShaderStage>::Failure(initialized.GetError());
    }
    ErrorCode code = ErrorCode::Ok;
    const ShaderRecord* record = m_shaders.Find(shader, code);
    if (record == nullptr) {
        return Result<ShaderStage>::Failure(MakeError(code, "shader module handle is stale or invalid"));
    }
    return Result<ShaderStage>::Success(record->desc.stage);
}

Result<const RenderPipelineInfo*> DeviceBase::GetRenderPipelineInfo(RenderPipelineHandle pipeline) const {
    const Result<void> initialized = EnsureInitialized();
    if (initialized.IsErr()) {
        return Result<const RenderPipelineInfo*>::Failure(initialized.GetError());
    }
    ErrorCode code = ErrorCode::Ok;
    if (!ValidateRenderPipelineLive(pipeline, code)) {
        return Result<const RenderPipelineInfo*>::Failure(
                MakeError(code, "render pipeline handle or dependency is stale or invalid"));
    }
    const RenderPipelineRecord* record = m_pipelines.Find(pipeline, code);
    return Result<const RenderPipelineInfo*>::Success(&record->info);
}

Result<BindGroupLayoutHandle> DeviceBase::GetBindGroupLayoutHandle(BindGroupHandle group) const {
    const Result<void> initialized = EnsureInitialized();
    if (initialized.IsErr()) {
        return Result<BindGroupLayoutHandle>::Failure(initialized.GetError());
    }
    ErrorCode code = ErrorCode::Ok;
    if (!ValidateBindGroupLive(group, code)) {
        return Result<BindGroupLayoutHandle>::Failure(
                MakeError(code, "bind group handle or dependency is stale or invalid"));
    }
    const BindGroupRecord* record = m_bindGroups.Find(group, code);
    return Result<BindGroupLayoutHandle>::Success(record->layout);
}

Result<u32> DeviceBase::GetBindGroupGroup(BindGroupHandle group) const {
    const Result<void> initialized = EnsureInitialized();
    if (initialized.IsErr()) {
        return Result<u32>::Failure(initialized.GetError());
    }
    ErrorCode code = ErrorCode::Ok;
    if (!ValidateBindGroupLive(group, code)) {
        return Result<u32>::Failure(MakeError(code, "bind group handle or dependency is stale or invalid"));
    }
    const BindGroupRecord* record = m_bindGroups.Find(group, code);
    return Result<u32>::Success(record->group);
}

Result<const Array<NormalizedBindGroupEntry>*> DeviceBase::GetBindGroupEntries(BindGroupHandle group) const {
    const Result<void> initialized = EnsureInitialized();
    if (initialized.IsErr()) {
        return Result<const Array<NormalizedBindGroupEntry>*>::Failure(initialized.GetError());
    }
    ErrorCode code = ErrorCode::Ok;
    if (!ValidateBindGroupLive(group, code)) {
        return Result<const Array<NormalizedBindGroupEntry>*>::Failure(
                MakeError(code, "bind group handle or dependency is stale or invalid"));
    }
    const BindGroupRecord* record = m_bindGroups.Find(group, code);
    return Result<const Array<NormalizedBindGroupEntry>*>::Success(&record->entries);
}

Result<u32> DeviceBase::GetPipelineLayoutGroupCount(PipelineLayoutHandle layout) const {
    const Result<void> initialized = EnsureInitialized();
    if (initialized.IsErr()) {
        return Result<u32>::Failure(initialized.GetError());
    }
    ErrorCode code = ErrorCode::Ok;
    const PipelineLayoutRecord* record = m_pipelineLayouts.Find(layout, code);
    if (record == nullptr) {
        return Result<u32>::Failure(MakeError(code, "pipeline layout handle is stale or invalid"));
    }
    return Result<u32>::Success(static_cast<u32>(record->layouts.Size()));
}

Result<BindGroupLayoutHandle> DeviceBase::GetPipelineLayoutGroup(PipelineLayoutHandle layout, u32 groupIndex) const {
    const Result<void> initialized = EnsureInitialized();
    if (initialized.IsErr()) {
        return Result<BindGroupLayoutHandle>::Failure(initialized.GetError());
    }
    ErrorCode code = ErrorCode::Ok;
    const PipelineLayoutRecord* record = m_pipelineLayouts.Find(layout, code);
    if (record == nullptr) {
        return Result<BindGroupLayoutHandle>::Failure(MakeError(code, "pipeline layout handle is stale or invalid"));
    }
    if (groupIndex >= record->layouts.Size()) {
        return Result<BindGroupLayoutHandle>::Failure(
                MakeError(ErrorCode::InvalidArgument, "pipeline layout group index out of range"));
    }
    return Result<BindGroupLayoutHandle>::Success(*record->layouts.TryGet(groupIndex));
}

Result<u64> DeviceBase::GetFenceValue(FenceHandle fence) const {
    const Result<void> initialized = EnsureInitialized();
    if (initialized.IsErr()) {
        return Result<u64>::Failure(initialized.GetError());
    }
    ErrorCode code = ErrorCode::Ok;
    const FenceRecord* record = m_fences.Find(fence, code);
    if (record == nullptr) {
        return Result<u64>::Failure(MakeError(code, "fence handle is stale or invalid"));
    }
    return Result<u64>::Success(record->value);
}

Result<void> DeviceBase::WriteBuffer(BufferHandle buffer, u64 offset, Span<const u8> data) {
    const Result<void> operational = EnsureOperational();
    if (operational.IsErr()) {
        return operational;
    }
    ErrorCode code = ErrorCode::Ok;
    BufferRecord* record = m_buffers.Find(buffer, code);
    if (record == nullptr) {
        return Result<void>::Failure(MakeError(code, "buffer handle is stale or invalid"));
    }
    if (!HasUsage(record->desc.usage, BufferUsage::CopyDst) &&
        !HasUsage(record->desc.usage, BufferUsage::MapWrite)) {
        return Result<void>::Failure(
                MakeError(ErrorCode::InvalidArgument, "buffer usage does not allow host writes"));
    }
    if (data.Size() == 0) {
        return Result<void>::Success();
    }
    if (data.Data() == nullptr) {
        return Result<void>::Failure(MakeError(ErrorCode::InvalidArgument, "non-empty WriteBuffer span has null data"));
    }
    if (offset > record->desc.size || data.Size() > record->desc.size - offset) {
        return Result<void>::Failure(
                MakeError(ErrorCode::InvalidArgument, "write range exceeds buffer size"));
    }
    SubmissionToken retireAfter;
    if (m_lastSubmittedValue == UINT64_MAX) {
        return Result<void>::Failure(MakeError(ErrorCode::OutOfCapacity, "submission counter exhausted"));
    }
    retireAfter.value = m_lastSubmittedValue + 1u;
    retireAfter.epoch = m_epoch;
    UploadAllocation allocation;
    const Result<void> allocate = m_uploadRing.Allocate(data.Size(), kDirectWriteAlignment, retireAfter, allocation);
    if (allocate.IsErr()) {
        return Result<void>::Failure(
                MakeError(allocate.Code(), "upload ring allocation failed for WriteBuffer"));
    }
    memcpy(allocation.mapped, data.Data(), data.Size());
    if (offset == 0 && data.Size() == record->desc.size) {
        record->contentsInvalidated = false;
    }
    OnBufferWrite(buffer.value, offset, data.Size());
    return Result<void>::Success();
}

Result<void> DeviceBase::PrepareSubmission(const CommandBuffer& commandBuffer,
                                           SubmissionToken& outCandidateToken, FramePreflightError* outError) const noexcept {
    outCandidateToken = SubmissionToken{};
    const Result<void> operational = EnsureOperational();
    if (operational.IsErr()) {
        return operational;
    }
    if (!commandBuffer.IsSealed()) {
        return Result<void>::Failure(MakeError(ErrorCode::InvalidState, "command buffer is not sealed"));
    }
    if (commandBuffer.FormatVersion() != kCommandStreamFormatVersion) {
        return Result<void>::Failure(
                MakeError(ErrorCode::UnsupportedPlatform, "unsupported command stream format version"));
    }
    if (commandBuffer.DeviceEpoch() != m_epoch) {
        return Result<void>::Failure(
                MakeError(ErrorCode::CrossContext, "command buffer belongs to a different device epoch"));
    }
    if (IsCommandBufferPartiallyExecuted(commandBuffer.Id())) {
        return Result<void>::Failure(
                MakeError(ErrorCode::InvalidState, "partially executed command buffer cannot be resubmitted"));
    }
    if (m_lastSubmittedValue == UINT64_MAX) {
        return Result<void>::Failure(MakeError(ErrorCode::OutOfCapacity, "submission counter exhausted"));
    }

    // Walk commands first so a stale handle or invalid range is reported
    // at the offending opcode, not at a deduplicated reference-table index.
    const Span<const Barrier> barriers = commandBuffer.Barriers();
    struct StreamCheckContext {
        const DeviceBase* self = nullptr;
        Span<const Barrier> barriers;
        ResourceKind errorKind = ResourceKind::Buffer;
        u64 errorHandle = 0;
        struct Restored {
            ResourceKind kind = ResourceKind::Buffer;
            u64 handle = 0;
        };
        FixedArray<Restored, 32> restoredHandles{};
        u32 restoredCount = 0;

        [[nodiscard]] bool IsRestored(ResourceKind kind, u64 raw) const noexcept {
            for (u32 i = 0; i < restoredCount; ++i) {
                if (restoredHandles[i].kind == kind && restoredHandles[i].handle == raw) {
                    return true;
                }
            }
            return false;
        }
        void MarkRestored(ResourceKind kind, u64 raw) noexcept {
            if (!IsRestored(kind, raw) && restoredCount < restoredHandles.Size()) {
                restoredHandles[restoredCount++] = Restored{kind, raw};
            }
        }
        [[nodiscard]] bool IsBufferInvalidated(BufferHandle handle) const noexcept {
            ErrorCode code = ErrorCode::Ok;
            const BufferRecord* rec = self->m_buffers.Find(handle, code);
            return rec != nullptr && rec->contentsInvalidated && !IsRestored(ResourceKind::Buffer, handle.value);
        }
        [[nodiscard]] bool IsTextureInvalidated(TextureHandle handle) const noexcept {
            ErrorCode code = ErrorCode::Ok;
            const TextureRecord* rec = self->m_textures.Find(handle, code);
            return rec != nullptr && rec->contentsInvalidated && !IsRestored(ResourceKind::Texture, handle.value);
        }
    };

    StreamCheckContext checkCtx;
    checkCtx.self = this;
    checkCtx.barriers = barriers;

    auto perRecordCheck = [](void* userData, const CommandRecordView& rec, const CommandOpSpec&) noexcept -> Result<void> {
        StreamCheckContext& ctx = *static_cast<StreamCheckContext*>(userData);
        const DeviceBase& dev = *ctx.self;
        const u32 pos = rec.commandIndex + 1u;
        ErrorCode code = ErrorCode::Ok;
        switch (rec.op) {
            case CommandOp::BeginRenderPass: {
                const CommandBeginRenderPassPayload* payload = rec.TryAs<CommandBeginRenderPassPayload>();
                if (payload == nullptr || payload->colorCount > kMaxRenderPassColorAttachments ||
                    payload->hasDepth > 1u || (payload->colorCount == 0 && payload->hasDepth == 0)) {
                    return Result<void>::Failure(MakeError(ErrorCode::InvalidArgument, "malformed BeginRenderPass payload", pos));
                }
                for (u32 i = 0; i < payload->colorCount; ++i) {
                    const RenderPassColorAttachment& att = payload->colorAttachments[i];
                    if (!dev.ValidateTextureViewLive(att.view, code)) {
                        return Result<void>::Failure(MakeError(code, "color attachment view is stale or invalid", pos));
                    }
                    const TextureViewRecord* viewRec = dev.m_textureViews.Find(att.view, code);
                    if (att.loadOp == LoadOp::Load && ctx.IsTextureInvalidated(viewRec->texture)) {
                        return Result<void>::Failure(
                                MakeError(ErrorCode::InvalidState,
                                          "cannot load color attachment invalidated by partial submission failure", pos));
                    }
                    if (att.loadOp == LoadOp::Clear && att.storeOp == StoreOp::Store) {
                        ctx.MarkRestored(ResourceKind::Texture, viewRec->texture.value);
                    }
                    if (att.resolveTarget.IsValid()) {
                        if (!dev.ValidateTextureViewLive(att.resolveTarget, code)) {
                            return Result<void>::Failure(MakeError(code, "resolve target view is stale or invalid", pos));
                        }
                        const TextureViewRecord* resRec = dev.m_textureViews.Find(att.resolveTarget, code);
                        ctx.MarkRestored(ResourceKind::Texture, resRec->texture.value);
                    }
                }
                if (payload->hasDepth != 0) {
                    const RenderPassDepthStencilAttachment& depth = payload->depthAttachment;
                    if (!dev.ValidateTextureViewLive(depth.view, code)) {
                        return Result<void>::Failure(MakeError(code, "depth attachment view is stale or invalid", pos));
                    }
                    const TextureViewRecord* depthViewRec = dev.m_textureViews.Find(depth.view, code);
                    if ((depth.depthLoadOp == LoadOp::Load || depth.stencilLoadOp == LoadOp::Load) &&
                        ctx.IsTextureInvalidated(depthViewRec->texture)) {
                        return Result<void>::Failure(
                                MakeError(ErrorCode::InvalidState,
                                          "cannot load depth attachment invalidated by partial submission failure", pos));
                    }
                    if (depth.depthLoadOp == LoadOp::Clear && depth.depthStoreOp == StoreOp::Store) {
                        ctx.MarkRestored(ResourceKind::Texture, depthViewRec->texture.value);
                    }
                }
                return Result<void>::Success();
            }
            case CommandOp::EndRenderPass:
            case CommandOp::SetViewport:
            case CommandOp::SetScissor:
            case CommandOp::Draw:
            case CommandOp::DrawIndexed:
                return Result<void>::Success();
            case CommandOp::SetPipeline: {
                const CommandSetPipelinePayload* payload = rec.TryAs<CommandSetPipelinePayload>();
                if (payload == nullptr || !dev.ValidateRenderPipelineLive(payload->pipeline, code)) {
                    return Result<void>::Failure(
                            MakeError(payload == nullptr ? ErrorCode::InvalidState : code,
                                      "render pipeline or dependency is stale or invalid", pos));
                }
                return Result<void>::Success();
            }
            case CommandOp::SetBindGroup: {
                const CommandSetBindGroupPayload* payload = rec.TryAs<CommandSetBindGroupPayload>();
                if (payload == nullptr || !dev.ValidateBindGroupLive(payload->bindGroup, code)) {
                    return Result<void>::Failure(
                            MakeError(payload == nullptr ? ErrorCode::InvalidState : code,
                                      "bind group or dependency is stale or invalid", pos));
                }
                const BindGroupRecord* bgRec = dev.m_bindGroups.Find(payload->bindGroup, code);
                for (size_t e = 0; e < bgRec->entries.Size(); ++e) {
                    const NormalizedBindGroupEntry* entry = bgRec->entries.TryGet(e);
                    if (entry->resource.kind == BindGroupResource::Kind::Buffer) {
                        if (ctx.IsBufferInvalidated(BufferHandle(entry->resource.handle))) {
                            return Result<void>::Failure(
                                    MakeError(ErrorCode::InvalidState,
                                              "cannot bind buffer invalidated by partial submission failure", pos));
                        }
                    } else if (entry->resource.kind == BindGroupResource::Kind::TextureView) {
                        const TextureViewRecord* viewRec =
                                dev.m_textureViews.Find(TextureViewHandle(entry->resource.handle), code);
                        if (viewRec != nullptr && ctx.IsTextureInvalidated(viewRec->texture)) {
                            return Result<void>::Failure(
                                    MakeError(ErrorCode::InvalidState,
                                              "cannot sample texture invalidated by partial submission failure", pos));
                        }
                    }
                }
                return Result<void>::Success();
            }
            case CommandOp::SetVertexBuffer: {
                const CommandSetVertexBufferPayload* payload = rec.TryAs<CommandSetVertexBufferPayload>();
                if (payload == nullptr || !dev.m_buffers.IsAlive(payload->buffer, code)) {
                    return Result<void>::Failure(
                            MakeError(payload == nullptr ? ErrorCode::InvalidState : code,
                                      "vertex buffer is stale or invalid", pos));
                }
                if (ctx.IsBufferInvalidated(payload->buffer)) {
                    return Result<void>::Failure(
                            MakeError(ErrorCode::InvalidState,
                                      "cannot read vertex buffer invalidated by partial submission failure", pos));
                }
                return Result<void>::Success();
            }
            case CommandOp::SetIndexBuffer: {
                const CommandSetIndexBufferPayload* payload = rec.TryAs<CommandSetIndexBufferPayload>();
                if (payload == nullptr || !dev.m_buffers.IsAlive(payload->buffer, code)) {
                    return Result<void>::Failure(
                            MakeError(payload == nullptr ? ErrorCode::InvalidState : code,
                                      "index buffer is stale or invalid", pos));
                }
                if (ctx.IsBufferInvalidated(payload->buffer)) {
                    return Result<void>::Failure(
                            MakeError(ErrorCode::InvalidState,
                                      "cannot read index buffer invalidated by partial submission failure", pos));
                }
                return Result<void>::Success();
            }
            case CommandOp::CopyBufferToBuffer: {
                const CommandCopyBufferToBufferPayload* payload = rec.TryAs<CommandCopyBufferToBufferPayload>();
                if (payload == nullptr) {
                    return Result<void>::Failure(MakeError(ErrorCode::InvalidState, "invalid CopyBufferToBuffer in stream", pos));
                }
                const BufferRecord* srcRec = dev.m_buffers.Find(payload->source, code);
                if (srcRec == nullptr) {
                    ctx.errorKind = ResourceKind::Buffer;
                    ctx.errorHandle = payload->source.value;
                    return Result<void>::Failure(MakeError(code, "copy source buffer is stale or invalid", pos));
                }
                const BufferRecord* dstRec = dev.m_buffers.Find(payload->destination, code);
                if (dstRec == nullptr) {
                    ctx.errorKind = ResourceKind::Buffer;
                    ctx.errorHandle = payload->destination.value;
                    return Result<void>::Failure(MakeError(code, "copy destination buffer is stale or invalid", pos));
                }
                if (!HasUsage(srcRec->desc.usage, BufferUsage::CopySrc) ||
                    !HasUsage(dstRec->desc.usage, BufferUsage::CopyDst)) {
                    return Result<void>::Failure(
                            MakeError(ErrorCode::InvalidArgument, "copy buffer lacks CopySrc or CopyDst usage", pos));
                }
                if (payload->size == 0 || payload->sourceOffset > srcRec->desc.size ||
                    payload->size > srcRec->desc.size - payload->sourceOffset ||
                    payload->destinationOffset > dstRec->desc.size ||
                    payload->size > dstRec->desc.size - payload->destinationOffset) {
                    return Result<void>::Failure(
                            MakeError(ErrorCode::InvalidArgument, "CopyBufferToBuffer range out of bounds", pos));
                }
                if (payload->source == payload->destination) {
                    const u64 srcEnd = payload->sourceOffset + payload->size;
                    const u64 dstEnd = payload->destinationOffset + payload->size;
                    if (payload->sourceOffset < dstEnd && payload->destinationOffset < srcEnd) {
                        return Result<void>::Failure(
                                MakeError(ErrorCode::InvalidArgument, "CopyBufferToBuffer self-copy ranges overlap", pos));
                    }
                }
                if (ctx.IsBufferInvalidated(payload->source)) {
                    return Result<void>::Failure(
                            MakeError(ErrorCode::InvalidState,
                                      "cannot copy from buffer invalidated by partial submission failure", pos));
                }
                if (payload->destinationOffset == 0 && payload->size == dstRec->desc.size) {
                    ctx.MarkRestored(ResourceKind::Buffer, payload->destination.value);
                }
                return Result<void>::Success();
            }
            case CommandOp::CopyBufferToTexture: {
                const CommandCopyBufferToTexturePayload* payload = rec.TryAs<CommandCopyBufferToTexturePayload>();
                if (payload == nullptr) {
                    return Result<void>::Failure(MakeError(ErrorCode::InvalidState, "invalid CopyBufferToTexture in stream", pos));
                }
                const BufferRecord* srcBuf = dev.m_buffers.Find(payload->buffer, code);
                if (srcBuf == nullptr) {
                    return Result<void>::Failure(MakeError(code, "copy source buffer is stale or invalid", pos));
                }
                const TextureRecord* dstTex = dev.m_textures.Find(payload->texture, code);
                if (dstTex == nullptr) {
                    return Result<void>::Failure(MakeError(code, "copy destination texture is stale or invalid", pos));
                }
                if (!HasUsage(srcBuf->desc.usage, BufferUsage::CopySrc) ||
                    !HasUsage(dstTex->desc.usage, TextureUsage::CopyDst)) {
                    return Result<void>::Failure(
                            MakeError(ErrorCode::InvalidArgument, "CopyBufferToTexture lacks CopySrc or CopyDst usage", pos));
                }
                if (payload->mipLevel >= dstTex->desc.mipLevels || payload->arrayLayer >= dstTex->desc.arrayLayers) {
                    return Result<void>::Failure(
                            MakeError(ErrorCode::InvalidArgument, "CopyBufferToTexture mip or layer out of range", pos));
                }
                Extent3D mipExtent{};
                if (ComputeMipExtent(dstTex->desc, payload->mipLevel, mipExtent).IsErr() ||
                    payload->extent.width == 0 || payload->extent.height == 0 || payload->extent.depth == 0 ||
                    payload->origin.x > mipExtent.width || payload->extent.width > mipExtent.width - payload->origin.x ||
                    payload->origin.y > mipExtent.height || payload->extent.height > mipExtent.height - payload->origin.y ||
                    payload->origin.z > mipExtent.depth || payload->extent.depth > mipExtent.depth - payload->origin.z) {
                    return Result<void>::Failure(
                            MakeError(ErrorCode::InvalidArgument, "CopyBufferToTexture region out of bounds", pos));
                }
                const FormatInfo fmtInfo = GetFormatInfo(dstTex->desc.format);
                if (!fmtInfo.known || fmtInfo.blockWidth == 0 || fmtInfo.blockHeight == 0 || fmtInfo.bytesPerBlock == 0) {
                    return Result<void>::Failure(
                            MakeError(ErrorCode::InvalidArgument, "CopyBufferToTexture unknown destination format", pos));
                }
                const u64 blocksX = (static_cast<u64>(payload->extent.width) + fmtInfo.blockWidth - 1u) / fmtInfo.blockWidth;
                const u64 blocksY = (static_cast<u64>(payload->extent.height) + fmtInfo.blockHeight - 1u) / fmtInfo.blockHeight;
                if (blocksX > UINT64_MAX / fmtInfo.bytesPerBlock) {
                    return Result<void>::Failure(
                            MakeError(ErrorCode::SizeOverflow, "CopyBufferToTexture row byte size overflow", pos));
                }
                const u64 minRowBytes = blocksX * fmtInfo.bytesPerBlock;
                const u64 rowStride = payload->bytesPerRow == 0 ? minRowBytes : static_cast<u64>(payload->bytesPerRow);
                const u64 rowCount = payload->rowsPerImage == 0 ? blocksY : static_cast<u64>(payload->rowsPerImage);
                if (rowStride < minRowBytes || rowCount < blocksY) {
                    return Result<void>::Failure(
                            MakeError(ErrorCode::InvalidArgument, "CopyBufferToTexture bytesPerRow or rowsPerImage too small", pos));
                }
                u64 requiredBytes = 0;
                const u64 depthSlices = static_cast<u64>(payload->extent.depth);
                if (depthSlices == 1u) {
                    if (blocksY == 1u) {
                        requiredBytes = minRowBytes;
                    } else {
                        const u64 fullRows = blocksY - 1u;
                        if (fullRows > UINT64_MAX / rowStride || minRowBytes > UINT64_MAX - fullRows * rowStride) {
                            return Result<void>::Failure(
                                    MakeError(ErrorCode::SizeOverflow, "CopyBufferToTexture byte size overflow", pos));
                        }
                        requiredBytes = fullRows * rowStride + minRowBytes;
                    }
                } else {
                    if (rowCount > UINT64_MAX / rowStride) {
                        return Result<void>::Failure(
                                MakeError(ErrorCode::SizeOverflow, "CopyBufferToTexture slice stride overflow", pos));
                    }
                    const u64 sliceStride = rowCount * rowStride;
                    const u64 leadingSlices = depthSlices - 1u;
                    if (leadingSlices > UINT64_MAX / sliceStride) {
                        return Result<void>::Failure(
                                MakeError(ErrorCode::SizeOverflow, "CopyBufferToTexture depth size overflow", pos));
                    }
                    const u64 lastSliceBytes =
                            blocksY == 1u ? minRowBytes : ((blocksY - 1u) * rowStride + minRowBytes);
                    if (lastSliceBytes > UINT64_MAX - leadingSlices * sliceStride) {
                        return Result<void>::Failure(
                                MakeError(ErrorCode::SizeOverflow, "CopyBufferToTexture total size overflow", pos));
                    }
                    requiredBytes = leadingSlices * sliceStride + lastSliceBytes;
                }
                if (payload->bufferOffset > srcBuf->desc.size ||
                    requiredBytes > srcBuf->desc.size - payload->bufferOffset) {
                    return Result<void>::Failure(
                            MakeError(ErrorCode::InvalidArgument, "CopyBufferToTexture source buffer range out of bounds", pos));
                }
                if (ctx.IsBufferInvalidated(payload->buffer)) {
                    return Result<void>::Failure(
                            MakeError(ErrorCode::InvalidState,
                                      "cannot upload from buffer invalidated by partial submission failure", pos));
                }
                if (dstTex->desc.mipLevels == 1u && dstTex->desc.arrayLayers == 1u && payload->origin.x == 0 &&
                    payload->origin.y == 0 && payload->origin.z == 0 &&
                    payload->extent.width == dstTex->desc.extent.width &&
                    payload->extent.height == dstTex->desc.extent.height &&
                    payload->extent.depth == dstTex->desc.extent.depth) {
                    ctx.MarkRestored(ResourceKind::Texture, payload->texture.value);
                }
                return Result<void>::Success();
            }
            case CommandOp::Barriers: {
                const CommandBarriersPayload* payload = rec.TryAs<CommandBarriersPayload>();
                if (payload == nullptr || payload->count == 0 || payload->first > ctx.barriers.Size() ||
                    payload->count > ctx.barriers.Size() - payload->first) {
                    return Result<void>::Failure(MakeError(ErrorCode::InvalidArgument, "invalid in-stream Barriers range", pos));
                }
                for (u32 i = 0; i < payload->count; ++i) {
                    const Barrier& barrier = ctx.barriers[payload->first + i];
                    ctx.errorKind = barrier.kind;
                    ctx.errorHandle = barrier.handle;
                    if (barrier.kind == ResourceKind::Buffer) {
                        const BufferRecord* buf = dev.m_buffers.Find(BufferHandle(barrier.handle), code);
                        if (buf == nullptr) {
                            return Result<void>::Failure(MakeError(code, "stale buffer barrier", pos));
                        }
                        if (barrier.bufferOffset >= buf->desc.size ||
                            barrier.bufferSize > buf->desc.size - barrier.bufferOffset ||
                            (barrier.bufferSize == 0 && barrier.bufferOffset != 0)) {
                            return Result<void>::Failure(
                                    MakeError(ErrorCode::InvalidArgument, "buffer barrier range exceeds buffer", pos));
                        }
                    } else if (barrier.kind == ResourceKind::Texture) {
                        const TextureRecord* tex = dev.m_textures.Find(TextureHandle(barrier.handle), code);
                        if (tex == nullptr) {
                            return Result<void>::Failure(MakeError(code, "stale texture barrier", pos));
                        }
                        if (barrier.mipLevelCount == 0 || barrier.layerCount == 0 ||
                            barrier.baseMipLevel >= tex->desc.mipLevels ||
                            barrier.mipLevelCount > tex->desc.mipLevels - barrier.baseMipLevel ||
                            barrier.baseArrayLayer >= tex->desc.arrayLayers ||
                            barrier.layerCount > tex->desc.arrayLayers - barrier.baseArrayLayer ||
                            !TextureFormatSupportsAspect(tex->desc.format, barrier.aspect)) {
                            return Result<void>::Failure(
                                    MakeError(ErrorCode::InvalidArgument, "invalid texture barrier subresource", pos));
                        }
                    } else {
                        return Result<void>::Failure(
                                MakeError(ErrorCode::InvalidArgument, "unsupported barrier resource", pos));
                    }
                    ctx.errorHandle = 0;
                }
                return Result<void>::Success();
            }
        }
        return Result<void>::Failure(MakeError(ErrorCode::InvalidArgument, "unknown command opcode in stream", pos));
    };

    const CommandStreamValidationResult streamCheck = ValidateCommandStream(
            commandBuffer.Bytes(), commandBuffer.CommandCount(), barriers.Size(), perRecordCheck, &checkCtx);
    if (!streamCheck.ok) {
        if (outError != nullptr) {
            outError->commandByteOffset = static_cast<u32>(streamCheck.byteOffset);
            outError->resourceKind = checkCtx.errorKind;
            outError->resourceHandle = checkCtx.errorHandle;
        }
        return Result<void>::Failure(
                MakeError(streamCheck.code, streamCheck.message, streamCheck.commandPosition));
    }

    // Also validate indirect handles recorded outside command payloads.
    const Span<const CommandReference> references = commandBuffer.ReferencedHandles();
    for (size_t i = 0; i < references.Size(); ++i) {
        ErrorCode code = ErrorCode::Ok;
        bool alive = false;
        switch (references[i].kind) {
            case ResourceKind::Buffer: alive = m_buffers.IsAlive(BufferHandle(references[i].handle), code); break;
            case ResourceKind::Texture: alive = m_textures.IsAlive(TextureHandle(references[i].handle), code); break;
            case ResourceKind::TextureView:
                alive = ValidateTextureViewLive(TextureViewHandle(references[i].handle), code);
                break;
            case ResourceKind::Sampler: alive = m_samplers.IsAlive(SamplerHandle(references[i].handle), code); break;
            case ResourceKind::ShaderModule:
                alive = m_shaders.IsAlive(ShaderModuleHandle(references[i].handle), code);
                break;
            case ResourceKind::BindGroupLayout:
                alive = m_bindGroupLayouts.IsAlive(BindGroupLayoutHandle(references[i].handle), code);
                break;
            case ResourceKind::BindGroup:
                alive = ValidateBindGroupLive(BindGroupHandle(references[i].handle), code);
                break;
            case ResourceKind::PipelineLayout:
                alive = ValidatePipelineLayoutLive(PipelineLayoutHandle(references[i].handle), code);
                break;
            case ResourceKind::RenderPipeline:
                alive = ValidateRenderPipelineLive(RenderPipelineHandle(references[i].handle), code);
                break;
            case ResourceKind::Fence: alive = m_fences.IsAlive(FenceHandle(references[i].handle), code); break;
            case ResourceKind::Swapchain:
#if NOVA_RHI_ENABLE_SWAPCHAIN
                alive = m_swapchains.IsAlive(SwapchainHandle(references[i].handle), code);
#else
                code = ErrorCode::UnsupportedPlatform;
                alive = false;
#endif
                break;
        }
        if (!alive) {
            return Result<void>::Failure(
                    MakeError(code, "command buffer references a stale, cross-device, or invalid handle",
                              static_cast<u32>(i + 1)));
        }
    }

    outCandidateToken.value = m_lastSubmittedValue + 1u;
    outCandidateToken.epoch = m_epoch;
    return Result<void>::Success();
}

Result<FramePreflightResult> DeviceBase::PreflightFrameThunk(void* context,
                                                             const FramePreflightRequest& request) noexcept {
    if (context == nullptr) {
        return Result<FramePreflightResult>::Failure(MakeError(ErrorCode::InvalidState, "null preflight context"));
    }
    return static_cast<DeviceBase*>(context)->PreflightFrame(request);
}

void DeviceBase::ReleasePreflightThunk(void* context, u64 reservationId) noexcept {
    if (context != nullptr) {
        static_cast<DeviceBase*>(context)->ReleasePreflightReservation(reservationId);
    }
}

DevicePreflightHandle DeviceBase::GetPreflightHandle() noexcept {
    DevicePreflightHandle handle;
    handle.context = this;
    handle.epoch = m_epoch;
    handle.preflight = &DeviceBase::PreflightFrameThunk;
    handle.releaseReservation = &DeviceBase::ReleasePreflightThunk;
    return handle;
}

void DeviceBase::ReleasePreflightReservation(u64 reservationId) noexcept {
    if (reservationId != 0 && m_activePreflightReservationId == reservationId) {
        m_activePreflightReservationId = 0;
    }
}

Result<FramePreflightResult> DeviceBase::PreflightFrame(const FramePreflightRequest& request) noexcept {
    const Result<void> operational = EnsureOperational();
    if (operational.IsErr()) {
        return Result<FramePreflightResult>::Failure(operational.GetError());
    }
    if (request.expectedEpoch == 0 || request.expectedEpoch != m_epoch) {
        return Result<FramePreflightResult>::Failure(
                MakeError(ErrorCode::CrossContext, "preflight expectedEpoch mismatches device epoch"));
    }
    if (m_activePreflightReservationId != 0) {
        return Result<FramePreflightResult>::Failure(
                MakeError(ErrorCode::InvalidState, "another frame preflight reservation is already active"));
    }
    if (request.segments.Size() != 0 && request.segments.Data() == nullptr) {
        return Result<FramePreflightResult>::Failure(
                MakeError(ErrorCode::InvalidArgument, "non-empty segments span has null data"));
    }
    if (request.uploads.Size() != 0 && request.uploads.Data() == nullptr) {
        return Result<FramePreflightResult>::Failure(
                MakeError(ErrorCode::InvalidArgument, "non-empty uploads span has null data"));
    }

    if (request.segments.Size() > static_cast<size_t>(UINT32_MAX)) {
        return Result<FramePreflightResult>::Failure(
                MakeError(ErrorCode::OutOfCapacity, "preflight segment count exceeds u32 limit"));
    }

    FramePreflightResult result;
    result.epoch = m_epoch;
    result.segmentCount = static_cast<u32>(request.segments.Size());

    auto failPreflight = [&](ErrorCode code, u32 segIdx, u32 passId, u32 cmdByteOff, u32 uploadIdx,
                             ResourceKind kind, u64 handle, const char* msg) noexcept {
        result.ok = false;
        result.reservationId = 0;
        result.reservedUploadBytes = 0;
        result.firstError.code = code;
        result.firstError.frameId = request.frameId;
        result.firstError.segmentIndex = segIdx;
        result.firstError.logicalPassId = passId;
        result.firstError.commandByteOffset = cmdByteOff;
        result.firstError.uploadIndex = uploadIdx;
        result.firstError.resourceKind = kind;
        result.firstError.resourceHandle = handle;
#if defined(NOVA_SHIPPING) && NOVA_SHIPPING
        (void)msg;
        result.firstError.message = StringView();
#else
        result.firstError.message = StringView(msg);
#endif
        return Result<FramePreflightResult>::Success(result);
    };

    // 1. Validate every planned upload before any device write.
    u64 totalUploadBytes = 0;
    for (size_t i = 0; i < request.uploads.Size(); ++i) {
        const PlannedUploadDesc& up = request.uploads[i];
        if (request.segments.Size() > 0 && up.segmentIndex >= request.segments.Size()) {
            return failPreflight(ErrorCode::InvalidArgument, up.segmentIndex, kInvalidIndex32, kInvalidIndex32,
                                 up.uploadIndex, up.kind, up.handleRaw, "planned upload segmentIndex out of range");
        }
        ErrorCode code = ErrorCode::Ok;
        if (up.kind == ResourceKind::Buffer) {
            const BufferRecord* buf = m_buffers.Find(BufferHandle(up.handleRaw), code);
            if (buf == nullptr) {
                return failPreflight(code, up.segmentIndex, kInvalidIndex32, kInvalidIndex32, up.uploadIndex,
                                     ResourceKind::Buffer, up.handleRaw, "planned upload buffer is stale or invalid");
            }
            if (!HasUsage(buf->desc.usage, BufferUsage::CopyDst) &&
                !HasUsage(buf->desc.usage, BufferUsage::MapWrite)) {
                return failPreflight(ErrorCode::InvalidArgument, up.segmentIndex, kInvalidIndex32, kInvalidIndex32,
                                     up.uploadIndex, ResourceKind::Buffer, up.handleRaw,
                                     "planned upload buffer lacks CopyDst/MapWrite usage");
            }
            if (up.byteOffset > buf->desc.size || up.byteSize > buf->desc.size - up.byteOffset) {
                return failPreflight(ErrorCode::InvalidArgument, up.segmentIndex, kInvalidIndex32, kInvalidIndex32,
                                     up.uploadIndex, ResourceKind::Buffer, up.handleRaw,
                                     "planned upload byte range exceeds buffer size");
            }
            if (up.commandByteOffset == kInvalidIndex32 && up.byteSize > 0) {
                if (up.byteSize > UINT64_MAX - totalUploadBytes) {
                    return failPreflight(ErrorCode::OutOfCapacity, up.segmentIndex, kInvalidIndex32, kInvalidIndex32,
                                         up.uploadIndex, ResourceKind::Buffer, up.handleRaw,
                                         "planned upload total bytes overflow");
                }
                totalUploadBytes += up.byteSize;
            }
        } else if (up.kind == ResourceKind::Texture) {
            const TextureRecord* tex = m_textures.Find(TextureHandle(up.handleRaw), code);
            if (tex == nullptr) {
                return failPreflight(code, up.segmentIndex, kInvalidIndex32, kInvalidIndex32, up.uploadIndex,
                                     ResourceKind::Texture, up.handleRaw, "planned upload texture is stale or invalid");
            }
            if (!HasUsage(tex->desc.usage, TextureUsage::CopyDst)) {
                return failPreflight(ErrorCode::InvalidArgument, up.segmentIndex, kInvalidIndex32, kInvalidIndex32,
                                     up.uploadIndex, ResourceKind::Texture, up.handleRaw,
                                     "planned upload texture lacks CopyDst usage");
            }
            if (up.mipLevel >= tex->desc.mipLevels || up.arrayLayer >= tex->desc.arrayLayers) {
                return failPreflight(ErrorCode::InvalidArgument, up.segmentIndex, kInvalidIndex32, kInvalidIndex32,
                                     up.uploadIndex, ResourceKind::Texture, up.handleRaw,
                                     "planned upload mip or array layer out of range");
            }
            Extent3D mipExtent{};
            if (ComputeMipExtent(tex->desc, up.mipLevel, mipExtent).IsErr() || up.extent.width == 0 ||
                up.extent.height == 0 || up.extent.depth == 0 || up.origin.x > mipExtent.width ||
                up.extent.width > mipExtent.width - up.origin.x || up.origin.y > mipExtent.height ||
                up.extent.height > mipExtent.height - up.origin.y || up.origin.z > mipExtent.depth ||
                up.extent.depth > mipExtent.depth - up.origin.z) {
                return failPreflight(ErrorCode::InvalidArgument, up.segmentIndex, kInvalidIndex32, kInvalidIndex32,
                                     up.uploadIndex, ResourceKind::Texture, up.handleRaw,
                                     "planned texture upload region out of bounds");
            }
            const FormatInfo fmtInfo = GetFormatInfo(tex->desc.format);
            if (fmtInfo.known && fmtInfo.blockWidth > 0 && fmtInfo.blockHeight > 0 && fmtInfo.bytesPerBlock > 0) {
                const u64 blocksX = (static_cast<u64>(up.extent.width) + fmtInfo.blockWidth - 1u) / fmtInfo.blockWidth;
                const u64 blocksY = (static_cast<u64>(up.extent.height) + fmtInfo.blockHeight - 1u) / fmtInfo.blockHeight;
                if (blocksX > UINT64_MAX / fmtInfo.bytesPerBlock) {
                    return failPreflight(ErrorCode::SizeOverflow, up.segmentIndex, kInvalidIndex32, kInvalidIndex32,
                                         up.uploadIndex, ResourceKind::Texture, up.handleRaw,
                                         "planned texture upload row byte size overflow");
                }
                const u64 minRowBytes = blocksX * fmtInfo.bytesPerBlock;
                if ((up.bytesPerRow != 0 && static_cast<u64>(up.bytesPerRow) < minRowBytes) ||
                    (up.rowsPerImage != 0 && static_cast<u64>(up.rowsPerImage) < blocksY)) {
                    return failPreflight(ErrorCode::InvalidArgument, up.segmentIndex, kInvalidIndex32, kInvalidIndex32,
                                         up.uploadIndex, ResourceKind::Texture, up.handleRaw,
                                         "planned texture upload bytesPerRow or rowsPerImage too small");
                }
            }
        } else {
            return failPreflight(ErrorCode::InvalidArgument, up.segmentIndex, kInvalidIndex32, kInvalidIndex32,
                                 up.uploadIndex, up.kind, up.handleRaw, "unsupported planned upload resource kind");
        }
    }
    if (m_caps.backend != BackendType::WebGL2 && totalUploadBytes != 0) {
        // Free bytes alone cannot prove that each aligned write can fit
        // contiguously. Account for wrap, in-flight gaps and earlier uploads.
        const UploadRing::Trial trial(m_uploadRing);
        for (const PlannedUploadDesc& up : request.uploads) {
            if (up.kind != ResourceKind::Buffer || up.commandByteOffset != kInvalidIndex32 || up.byteSize == 0) {
                continue;
            }
            UploadAllocation scratch{};
            if (up.byteSize > m_uploadRing.FreeBytes() ||
                m_uploadRing.Allocate(static_cast<size_t>(up.byteSize), kDirectWriteAlignment, {}, scratch).IsErr()) {
                return failPreflight(ErrorCode::OutOfCapacity, up.segmentIndex, kInvalidIndex32, kInvalidIndex32,
                                     up.uploadIndex, up.kind, up.handleRaw, "planned write cannot fit in UploadRing");
            }
        }
    }

    // 2. Pre-validate every segment in order before any native command or write.
    if (static_cast<u64>(request.segments.Size()) > UINT64_MAX - m_lastSubmittedValue) {
        return failPreflight(ErrorCode::OutOfCapacity, 0u, kInvalidIndex32, kInvalidIndex32, kInvalidIndex32,
                             ResourceKind::Buffer, 0u, "submission counter would overflow for frame segments");
    }
    for (size_t s = 0; s < request.segments.Size(); ++s) {
        const PlannedSegmentDesc& seg = request.segments[s];
        if (seg.commandBuffer == nullptr) {
            return failPreflight(ErrorCode::InvalidArgument, static_cast<u32>(s), seg.logicalPassId, 0u,
                                 kInvalidIndex32, ResourceKind::Buffer, 0u, "planned segment commandBuffer is null");
        }
        SubmissionToken candidate{};
        FramePreflightError error{};
        const Result<void> prep = PrepareSubmission(*seg.commandBuffer, candidate, &error);
        if (prep.IsErr()) {
            return failPreflight(prep.Code(), static_cast<u32>(s), seg.logicalPassId, error.commandByteOffset,
                                 kInvalidIndex32, error.resourceKind, error.resourceHandle, prep.GetError().message.Data());
        }
    }

    const Result<void> backendCheck = OnBackendPreflightFrame(request);
    if (backendCheck.IsErr()) {
        return failPreflight(backendCheck.Code(), kInvalidIndex32, kInvalidIndex32, kInvalidIndex32, kInvalidIndex32,
                             ResourceKind::Buffer, 0u, backendCheck.GetError().message.Data());
    }

    const u64 reservationId = ++m_nextPreflightReservationId;
    m_activePreflightReservationId = reservationId;
    result.ok = true;
    result.reservationId = reservationId;
    result.reservedUploadBytes = totalUploadBytes;
    return Result<FramePreflightResult>::Success(result);
}

SubmissionToken DeviceBase::PublishSubmission(const CommandBuffer& commandBuffer,
                                              SubmissionToken candidateToken) noexcept {
    // Clear invalidation flags on targets fully re-initialized by this committed submission.
    CommandStreamReader reader = commandBuffer.Reader();
    CommandRecordView rec{};
    while (reader.Next(rec)) {
        ErrorCode code = ErrorCode::Ok;
        if (rec.op == CommandOp::BeginRenderPass) {
            const CommandBeginRenderPassPayload* payload = rec.TryAs<CommandBeginRenderPassPayload>();
            if (payload != nullptr) {
                for (u32 i = 0; i < payload->colorCount; ++i) {
                    const RenderPassColorAttachment& att = payload->colorAttachments[i];
                    if (att.loadOp == LoadOp::Clear && att.storeOp == StoreOp::Store) {
                        const TextureViewRecord* viewRec = m_textureViews.Find(att.view, code);
                        if (viewRec != nullptr) {
                            ClearResourceContentsInvalidated(ResourceKind::Texture, viewRec->texture.value);
                        }
                    }
                    if (att.resolveTarget.IsValid()) {
                        const TextureViewRecord* resRec = m_textureViews.Find(att.resolveTarget, code);
                        if (resRec != nullptr) {
                            ClearResourceContentsInvalidated(ResourceKind::Texture, resRec->texture.value);
                        }
                    }
                }
                if (payload->hasDepth != 0 && payload->depthAttachment.depthLoadOp == LoadOp::Clear &&
                    payload->depthAttachment.depthStoreOp == StoreOp::Store) {
                    const TextureViewRecord* depthRec = m_textureViews.Find(payload->depthAttachment.view, code);
                    if (depthRec != nullptr) {
                        ClearResourceContentsInvalidated(ResourceKind::Texture, depthRec->texture.value);
                    }
                }
            }
        } else if (rec.op == CommandOp::CopyBufferToBuffer) {
            const CommandCopyBufferToBufferPayload* payload = rec.TryAs<CommandCopyBufferToBufferPayload>();
            if (payload != nullptr) {
                BufferRecord* dstRec = m_buffers.Find(payload->destination, code);
                if (dstRec != nullptr && payload->destinationOffset == 0 && payload->size == dstRec->desc.size) {
                    dstRec->contentsInvalidated = false;
                }
            }
        } else if (rec.op == CommandOp::CopyBufferToTexture) {
            const CommandCopyBufferToTexturePayload* payload = rec.TryAs<CommandCopyBufferToTexturePayload>();
            if (payload != nullptr) {
                TextureRecord* dstTex = m_textures.Find(payload->texture, code);
                if (dstTex != nullptr && dstTex->desc.mipLevels == 1u && dstTex->desc.arrayLayers == 1u &&
                    payload->origin.x == 0 && payload->origin.y == 0 && payload->origin.z == 0 &&
                    payload->extent.width == dstTex->desc.extent.width &&
                    payload->extent.height == dstTex->desc.extent.height &&
                    payload->extent.depth == dstTex->desc.extent.depth) {
                    dstTex->contentsInvalidated = false;
                }
            }
        }
    }
    m_lastSubmittedValue = candidateToken.value;
    m_lastSubmittedToken = candidateToken;
    OnSubmissionPublished(candidateToken, commandBuffer);
    return candidateToken;
}

void DeviceBase::MarkPartialExecutionFailure(const CommandBuffer& commandBuffer, u32 executedCommandCount) noexcept {
    if (commandBuffer.Id() != 0 && !IsCommandBufferPartiallyExecuted(commandBuffer.Id())) {
        m_partiallyExecutedCommandIds[m_partiallyExecutedCursor % m_partiallyExecutedCommandIds.Size()] =
                commandBuffer.Id();
        ++m_partiallyExecutedCursor;
    }
    CommandStreamReader reader = commandBuffer.Reader();
    CommandRecordView rec{};
    u32 count = 0;
    while (count < executedCommandCount && reader.Next(rec)) {
        ErrorCode code = ErrorCode::Ok;
        if (rec.op == CommandOp::BeginRenderPass) {
            const CommandBeginRenderPassPayload* payload = rec.TryAs<CommandBeginRenderPassPayload>();
            if (payload != nullptr) {
                for (u32 i = 0; i < payload->colorCount; ++i) {
                    const TextureViewRecord* viewRec = m_textureViews.Find(payload->colorAttachments[i].view, code);
                    if (viewRec != nullptr) {
                        TextureRecord* tex = m_textures.Find(viewRec->texture, code);
                        if (tex != nullptr) {
                            tex->contentsInvalidated = true;
                        }
                    }
                    if (payload->colorAttachments[i].resolveTarget.IsValid()) {
                        const TextureViewRecord* resRec =
                                m_textureViews.Find(payload->colorAttachments[i].resolveTarget, code);
                        if (resRec != nullptr) {
                            TextureRecord* tex = m_textures.Find(resRec->texture, code);
                            if (tex != nullptr) {
                                tex->contentsInvalidated = true;
                            }
                        }
                    }
                }
                if (payload->hasDepth != 0 && !payload->depthAttachment.depthReadOnly) {
                    const TextureViewRecord* depthRec = m_textureViews.Find(payload->depthAttachment.view, code);
                    if (depthRec != nullptr) {
                        TextureRecord* tex = m_textures.Find(depthRec->texture, code);
                        if (tex != nullptr) {
                            tex->contentsInvalidated = true;
                        }
                    }
                }
            }
        } else if (rec.op == CommandOp::CopyBufferToBuffer) {
            const CommandCopyBufferToBufferPayload* payload = rec.TryAs<CommandCopyBufferToBufferPayload>();
            if (payload != nullptr) {
                BufferRecord* dst = m_buffers.Find(payload->destination, code);
                if (dst != nullptr) {
                    dst->contentsInvalidated = true;
                }
            }
        } else if (rec.op == CommandOp::CopyBufferToTexture) {
            const CommandCopyBufferToTexturePayload* payload = rec.TryAs<CommandCopyBufferToTexturePayload>();
            if (payload != nullptr) {
                TextureRecord* dst = m_textures.Find(payload->texture, code);
                if (dst != nullptr) {
                    dst->contentsInvalidated = true;
                }
            }
        }
        ++count;
    }
}

Result<SubmissionToken> DeviceBase::Submit(const CommandBuffer& commandBuffer) {
    SubmissionToken candidate{};
    const Result<void> prepared = PrepareSubmission(commandBuffer, candidate);
    if (prepared.IsErr()) {
        return Result<SubmissionToken>::Failure(prepared.GetError());
    }
    return Result<SubmissionToken>::Success(PublishSubmission(commandBuffer, candidate));
}

bool DeviceBase::IsComplete(SubmissionToken token) const noexcept {
    if (!token.IsValid() || token.epoch != m_epoch || m_lost) {
        return false;
    }
    if (token.value > m_lastSubmittedValue) {
        return false;
    }
    return token.value <= m_completedValue;
}

Result<void> DeviceBase::WaitIdle() {
    const Result<void> operational = EnsureOperational();
    if (operational.IsErr()) {
        return operational;
    }
    m_completedValue = m_lastSubmittedValue;
    CollectGarbage();
    return Result<void>::Success();
}

void DeviceBase::Poll() noexcept {
    if (m_initialized && !m_lost) {
        CollectGarbage();
    }
}

void DeviceBase::CollectGarbage() noexcept {
    if (!m_initialized) {
        return;
    }
    SubmissionToken completed;
    completed.value = m_completedValue;
    completed.epoch = m_epoch;
    (void)m_deferred.CollectCompleted(completed, &DeviceBase::DeferredDestroyThunk, this);
    (void)m_uploadRing.CollectCompleted(completed);
}

#if NOVA_RHI_ENABLE_SWAPCHAIN
Result<SwapchainImage> DeviceBase::AcquireNextImage(SwapchainHandle swapchain) {
    const Result<void> operational = EnsureOperational();
    if (operational.IsErr()) {
        return Result<SwapchainImage>::Failure(operational.GetError());
    }
    ErrorCode code = ErrorCode::Ok;
    SwapchainRecord* record = m_swapchains.Find(swapchain, code);
    if (record == nullptr) {
        return Result<SwapchainImage>::Failure(
                MakeError(code, "swapchain handle is stale, cross-device, or invalid"));
    }
    if (record->surface == nullptr) {
        return Result<SwapchainImage>::Failure(MakeError(ErrorCode::InvalidState, "swapchain has no surface"));
    }
    const SurfaceState state = record->surface->State();
    if (state == SurfaceState::Lost) {
        return Result<SwapchainImage>::Failure(MakeError(ErrorCode::SurfaceLost, "surface is lost"));
    }
    if (state == SurfaceState::Minimized) {
        return Result<SwapchainImage>::Failure(MakeError(ErrorCode::InvalidState, "surface is minimized"));
    }
    if (state == SurfaceState::OutOfDate) {
        return Result<SwapchainImage>::Failure(
                MakeError(ErrorCode::InvalidState, "surface is out of date; reconfigure swapchain"));
    }
    const Extent2D surfaceExtent = record->surface->Extent();
    if (surfaceExtent.width != record->extent.width || surfaceExtent.height != record->extent.height) {
        return Result<SwapchainImage>::Failure(
                MakeError(ErrorCode::InvalidState, "surface extent differs from swapchain; reconfigure swapchain"));
    }
    if (record->acquired) {
        return Result<SwapchainImage>::Failure(
                MakeError(ErrorCode::InvalidState, "swapchain already has an acquired image"));
    }
    if (record->views.Size() == 0 || record->textures.Size() != record->views.Size()) {
        return Result<SwapchainImage>::Failure(MakeError(ErrorCode::InvalidState, "swapchain image table is invalid"));
    }
    const u32 index = record->nextImage % static_cast<u32>(record->views.Size());
    record->acquired = true;
    record->acquiredIndex = index;
    SwapchainImage image;
    image.texture = *record->textures.TryGet(index);
    image.view = *record->views.TryGet(index);
    image.imageIndex = index;
    image.epoch = m_epoch;
    image.valid = true;
    return Result<SwapchainImage>::Success(image);
}

Result<void> DeviceBase::Present(SwapchainHandle swapchain, const SwapchainImage& image, SubmissionToken token) {
    const Result<void> operational = EnsureOperational();
    if (operational.IsErr()) {
        return operational;
    }
    ErrorCode code = ErrorCode::Ok;
    SwapchainRecord* record = m_swapchains.Find(swapchain, code);
    if (record == nullptr) {
        return Result<void>::Failure(MakeError(code, "swapchain handle is stale, cross-device, or invalid"));
    }
    if (record->surface != nullptr && record->surface->State() == SurfaceState::Lost) {
        return Result<void>::Failure(MakeError(ErrorCode::SurfaceLost, "surface is lost"));
    }
    if (!image.valid || image.epoch != m_epoch || image.imageIndex >= record->views.Size() ||
        *record->views.TryGet(image.imageIndex) != image.view ||
        *record->textures.TryGet(image.imageIndex) != image.texture) {
        return Result<void>::Failure(MakeError(ErrorCode::InvalidHandle, "swapchain image is stale or invalid"));
    }
    if (!record->acquired || record->acquiredIndex != image.imageIndex) {
        return Result<void>::Failure(MakeError(ErrorCode::InvalidState, "swapchain image was not acquired"));
    }
    if (!token.IsValid() || token.epoch != m_epoch || token.value > m_lastSubmittedValue) {
        return Result<void>::Failure(
                MakeError(ErrorCode::InvalidArgument, "present token is invalid or was not submitted"));
    }
    record->acquired = false;
    record->nextImage = (image.imageIndex + 1u) % static_cast<u32>(record->views.Size());
    OnSwapchainPresented(swapchain.value, image.imageIndex, token);
    return Result<void>::Success();
}

Result<void> DeviceBase::ReconfigureSwapchain(SwapchainHandle swapchain, u32 width, u32 height) {
    const Result<void> operational = EnsureOperational();
    if (operational.IsErr()) {
        return operational;
    }
    ErrorCode code = ErrorCode::Ok;
    SwapchainRecord* record = m_swapchains.Find(swapchain, code);
    if (record == nullptr) {
        return Result<void>::Failure(MakeError(code, "swapchain handle is stale, cross-device, or invalid"));
    }
    if (record->surface != nullptr && record->surface->State() == SurfaceState::Lost) {
        return Result<void>::Failure(MakeError(ErrorCode::SurfaceLost, "surface is lost"));
    }
    if (width == 0 || height == 0) {
        return Result<void>::Failure(MakeError(ErrorCode::InvalidArgument, "reconfigure extent must be nonzero"));
    }
    if (record->acquired) {
        return Result<void>::Failure(
                MakeError(ErrorCode::InvalidState, "swapchain has an acquired image; present it before reconfigure"));
    }
    const Extent2D newExtent{width, height};
    const u32 imageCount = static_cast<u32>(record->textures.Size());
    Array<TextureHandle> newTextures;
    Array<TextureViewHandle> newViews;
    const Result<void> images =
            CreateSwapchainImages(newExtent, record->format, imageCount, newTextures, newViews);
    if (images.IsErr()) {
        return images;
    }
    for (size_t i = 0; i < record->views.Size(); ++i) {
        const Result<void> destroyed = DestroyTextureView(*record->views.TryGet(i));
        if (destroyed.IsErr()) {
            for (size_t j = 0; j < newViews.Size(); ++j) {
                (void)DestroyTextureView(newViews.Data()[j]);
            }
            for (size_t j = 0; j < newTextures.Size(); ++j) {
                (void)DestroyTexture(newTextures.Data()[j]);
            }
            return destroyed;
        }
    }
    for (size_t i = 0; i < record->textures.Size(); ++i) {
        const Result<void> destroyed = DestroyTexture(*record->textures.TryGet(i));
        if (destroyed.IsErr()) {
            for (size_t j = 0; j < newViews.Size(); ++j) {
                (void)DestroyTextureView(newViews.Data()[j]);
            }
            for (size_t j = 0; j < newTextures.Size(); ++j) {
                (void)DestroyTexture(newTextures.Data()[j]);
            }
            return destroyed;
        }
    }
    record->textures = std::move(newTextures);
    record->views = std::move(newViews);
    record->extent = newExtent;
    record->nextImage = 0;
    record->acquired = false;
    record->acquiredIndex = 0;
    return Result<void>::Success();
}
#else
Result<SwapchainImage> DeviceBase::AcquireNextImage(SwapchainHandle) {
    return Result<SwapchainImage>::Failure(MakeShippingError(ErrorCode::UnsupportedPlatform));
}

Result<void> DeviceBase::Present(SwapchainHandle, const SwapchainImage&, SubmissionToken) {
    return Result<void>::Failure(MakeShippingError(ErrorCode::UnsupportedPlatform));
}

Result<void> DeviceBase::ReconfigureSwapchain(SwapchainHandle, u32, u32) {
    return Result<void>::Failure(MakeShippingError(ErrorCode::UnsupportedPlatform));
}
#endif

} // namespace nova::rhi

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
        ok = m_buffers.Initialize(allocator, 128, m_epoch).IsOk();
    }
    if (ok) {
        ok = m_textures.Initialize(allocator, 128, m_epoch).IsOk();
    }
    if (ok) {
        ok = m_textureViews.Initialize(allocator, 128, m_epoch).IsOk();
    }
    if (ok) {
        ok = m_samplers.Initialize(allocator, 128, m_epoch).IsOk();
    }
    if (ok) {
        ok = m_shaders.Initialize(allocator, 64, m_epoch).IsOk();
    }
    if (ok) {
        ok = m_bindGroupLayouts.Initialize(allocator, 64, m_epoch).IsOk();
    }
    if (ok) {
        ok = m_bindGroups.Initialize(allocator, 64, m_epoch).IsOk();
    }
    if (ok) {
        ok = m_pipelineLayouts.Initialize(allocator, 32, m_epoch).IsOk();
    }
    if (ok) {
        ok = m_pipelines.Initialize(allocator, 64, m_epoch).IsOk();
    }
    if (ok) {
        ok = m_fences.Initialize(allocator, 64, m_epoch).IsOk();
    }
    if (ok) {
        ok = m_swapchains.Initialize(allocator, 16, m_epoch).IsOk();
    }
    m_initialized = ok;
    m_lost = false;
    m_lostReason = ErrorCode::Ok;
    m_lastSubmittedValue = 0;
    m_completedValue = 0;
    m_lastSubmittedToken = SubmissionToken{};
    m_nextBackendId = 0;
}

DeviceBase::~DeviceBase() = default;

Error DeviceBase::MakeError(ErrorCode code, const char* message, u32 position) noexcept {
    return Error{code, StringView("RHI.Device"), StringView(message), position};
}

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
void DeviceBase::OnBackendDestroy(ResourceKind, u64, u64) noexcept {}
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
            return Result<SamplerHandle>::Success(
                    MakeHandle<SamplerTag>(m_epoch, static_cast<u32>(i), slots[i].generation));
        }
    }
    SamplerRecord record;
    record.desc = normalized;
    record.hash = hash;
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
    String diagnostic(m_allocator);
    const Result<void> layoutResult =
            ValidateAndNormalizeBindGroupLayout(desc, m_caps.limits, normalized, &diagnostic);
    if (layoutResult.IsErr()) {
        return Result<BindGroupLayoutHandle>::Failure(
                MakeError(layoutResult.Code(), "bind group layout validation failed", layoutResult.GetError().position));
    }
    const Result<void> remapResult = BuildBackendBindingRemap(normalized, m_caps.limits, remap, &diagnostic);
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
    String diagnostic(m_allocator);
    const Result<void> normalize =
            NormalizeBindGroupDesc(desc, layoutRecord->desc, m_caps.limits, entries, &diagnostic);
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
                if ((entry->resource.offset % m_caps.limits.minUniformBufferOffsetAlignment) != 0) {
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
    String diagnostic(m_allocator);
    const Result<void> vertexResult =
            CompileVertexLayout(desc.vertexLayout, m_caps.limits, m_allocator, compiled, &diagnostic);
    if (vertexResult.IsErr()) {
        return Result<RenderPipelineHandle>::Failure(
                MakeError(vertexResult.Code(), "vertex layout compilation failed", vertexResult.GetError().position));
    }
    const Result<void> stateResult = ValidateRenderPipelineState(desc, m_caps.limits, &diagnostic);
    if (stateResult.IsErr()) {
        return Result<RenderPipelineHandle>::Failure(
                MakeError(stateResult.Code(), "render pipeline state validation failed", stateResult.GetError().position));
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
    }
    info.depthFormat = desc.depthStencil.format;
    info.sampleCount = desc.sampleCount;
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
        return added;
    }
    OnBackendCreate(ResourceKind::Swapchain, added.Value().value, backendId);
    return added;
}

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
    if (!inFlight) {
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
    const Result<void> allocate = m_uploadRing.Allocate(data.Size(), 4, retireAfter, allocation);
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
                                           SubmissionToken& outCandidateToken) const noexcept {
    outCandidateToken = SubmissionToken{};
    const Result<void> operational = EnsureOperational();
    if (operational.IsErr()) {
        return operational;
    }
    if (!commandBuffer.IsSealed()) {
        return Result<void>::Failure(MakeError(ErrorCode::InvalidState, "command buffer is not sealed"));
    }
    if (IsCommandBufferPartiallyExecuted(commandBuffer.Id())) {
        return Result<void>::Failure(
                MakeError(ErrorCode::InvalidState, "partially executed command buffer cannot be resubmitted"));
    }
    if (m_lastSubmittedValue == UINT64_MAX) {
        return Result<void>::Failure(MakeError(ErrorCode::OutOfCapacity, "submission counter exhausted"));
    }

    // 1. Validate every referenced handle and its transitive dependencies.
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
                alive = m_swapchains.IsAlive(SwapchainHandle(references[i].handle), code);
                break;
        }
        if (!alive) {
            return Result<void>::Failure(
                    MakeError(code, "command buffer references a stale, cross-device, or invalid handle",
                              static_cast<u32>(i + 1)));
        }
    }

    // 2. Validate every barrier target.
    const Span<const Barrier> barriers = commandBuffer.Barriers();
    for (size_t i = 0; i < barriers.Size(); ++i) {
        ErrorCode code = ErrorCode::Ok;
        bool alive = false;
        if (barriers[i].kind == ResourceKind::Buffer) {
            alive = m_buffers.IsAlive(BufferHandle(barriers[i].handle), code);
        } else if (barriers[i].kind == ResourceKind::Texture) {
            alive = m_textures.IsAlive(TextureHandle(barriers[i].handle), code);
        } else {
            code = ErrorCode::InvalidArgument;
        }
        if (!alive) {
            return Result<void>::Failure(
                    MakeError(code, "barrier references a stale or invalid resource", static_cast<u32>(i + 1)));
        }
    }

    // 3. Validate the entire command stream structure, embedded handles, and
    //    reject reads/loads of targets invalidated by an earlier partial failure.
    FixedArray<u64, 32> restoredHandles{};
    u32 restoredCount = 0;
    auto isRestored = [&](u64 raw) -> bool {
        for (u32 i = 0; i < restoredCount; ++i) {
            if (restoredHandles[i] == raw) {
                return true;
            }
        }
        return false;
    };
    auto markRestored = [&](u64 raw) {
        if (!isRestored(raw) && restoredCount < restoredHandles.Size()) {
            restoredHandles[restoredCount++] = raw;
        }
    };
    auto isBufferInvalidated = [&](BufferHandle handle) -> bool {
        ErrorCode code = ErrorCode::Ok;
        const BufferRecord* rec = m_buffers.Find(handle, code);
        return rec != nullptr && rec->contentsInvalidated && !isRestored(handle.value);
    };
    auto isTextureInvalidated = [&](TextureHandle handle) -> bool {
        ErrorCode code = ErrorCode::Ok;
        const TextureRecord* rec = m_textures.Find(handle, code);
        return rec != nullptr && rec->contentsInvalidated && !isRestored(handle.value);
    };

    CommandStreamReader reader = commandBuffer.Reader();
    CommandRecordView rec{};
    bool inPass = false;
    while (reader.Next(rec)) {
        const u32 pos = rec.commandIndex + 1u;
        ErrorCode code = ErrorCode::Ok;
        switch (rec.op) {
            case CommandOp::BeginRenderPass: {
                if (inPass) {
                    return Result<void>::Failure(MakeError(ErrorCode::InvalidState, "nested BeginRenderPass in stream", pos));
                }
                const CommandBeginRenderPassPayload* payload = rec.TryAs<CommandBeginRenderPassPayload>();
                if (payload == nullptr || payload->colorCount > kMaxRenderPassColorAttachments || payload->hasDepth > 1u ||
                    (payload->colorCount == 0 && payload->hasDepth == 0)) {
                    return Result<void>::Failure(MakeError(ErrorCode::InvalidArgument, "malformed BeginRenderPass payload", pos));
                }
                for (u32 i = 0; i < payload->colorCount; ++i) {
                    const RenderPassColorAttachment& att = payload->colorAttachments[i];
                    if (!ValidateTextureViewLive(att.view, code)) {
                        return Result<void>::Failure(MakeError(code, "color attachment view is stale or invalid", pos));
                    }
                    const TextureViewRecord* viewRec = m_textureViews.Find(att.view, code);
                    if (att.loadOp == LoadOp::Load && isTextureInvalidated(viewRec->texture)) {
                        return Result<void>::Failure(
                                MakeError(ErrorCode::InvalidState,
                                          "cannot load color attachment invalidated by partial submission failure", pos));
                    }
                    if (att.loadOp == LoadOp::Clear && att.storeOp == StoreOp::Store) {
                        markRestored(viewRec->texture.value);
                    }
                    if (att.resolveTarget.IsValid()) {
                        if (!ValidateTextureViewLive(att.resolveTarget, code)) {
                            return Result<void>::Failure(MakeError(code, "resolve target view is stale or invalid", pos));
                        }
                        const TextureViewRecord* resRec = m_textureViews.Find(att.resolveTarget, code);
                        markRestored(resRec->texture.value);
                    }
                }
                if (payload->hasDepth != 0) {
                    const RenderPassDepthStencilAttachment& depth = payload->depthAttachment;
                    if (!ValidateTextureViewLive(depth.view, code)) {
                        return Result<void>::Failure(MakeError(code, "depth attachment view is stale or invalid", pos));
                    }
                    const TextureViewRecord* depthViewRec = m_textureViews.Find(depth.view, code);
                    if ((depth.depthLoadOp == LoadOp::Load || depth.stencilLoadOp == LoadOp::Load) &&
                        isTextureInvalidated(depthViewRec->texture)) {
                        return Result<void>::Failure(
                                MakeError(ErrorCode::InvalidState,
                                          "cannot load depth attachment invalidated by partial submission failure", pos));
                    }
                    if (depth.depthLoadOp == LoadOp::Clear && depth.depthStoreOp == StoreOp::Store) {
                        markRestored(depthViewRec->texture.value);
                    }
                }
                inPass = true;
                break;
            }
            case CommandOp::EndRenderPass: {
                if (!inPass || rec.TryAs<CommandEndRenderPassPayload>() == nullptr) {
                    return Result<void>::Failure(MakeError(ErrorCode::InvalidState, "invalid EndRenderPass in stream", pos));
                }
                inPass = false;
                break;
            }
            case CommandOp::SetPipeline: {
                const CommandSetPipelinePayload* payload = rec.TryAs<CommandSetPipelinePayload>();
                if (!inPass || payload == nullptr) {
                    return Result<void>::Failure(MakeError(ErrorCode::InvalidState, "invalid SetPipeline in stream", pos));
                }
                if (!ValidateRenderPipelineLive(payload->pipeline, code)) {
                    return Result<void>::Failure(MakeError(code, "render pipeline or dependency is stale or invalid", pos));
                }
                break;
            }
            case CommandOp::SetBindGroup: {
                const CommandSetBindGroupPayload* payload = rec.TryAs<CommandSetBindGroupPayload>();
                if (!inPass || payload == nullptr) {
                    return Result<void>::Failure(MakeError(ErrorCode::InvalidState, "invalid SetBindGroup in stream", pos));
                }
                if (!ValidateBindGroupLive(payload->bindGroup, code)) {
                    return Result<void>::Failure(MakeError(code, "bind group or dependency is stale or invalid", pos));
                }
                const BindGroupRecord* bgRec = m_bindGroups.Find(payload->bindGroup, code);
                for (size_t e = 0; e < bgRec->entries.Size(); ++e) {
                    const NormalizedBindGroupEntry* entry = bgRec->entries.TryGet(e);
                    if (entry->resource.kind == BindGroupResource::Kind::Buffer) {
                        if (isBufferInvalidated(BufferHandle(entry->resource.handle))) {
                            return Result<void>::Failure(
                                    MakeError(ErrorCode::InvalidState,
                                              "cannot bind buffer invalidated by partial submission failure", pos));
                        }
                    } else if (entry->resource.kind == BindGroupResource::Kind::TextureView) {
                        const TextureViewRecord* viewRec =
                                m_textureViews.Find(TextureViewHandle(entry->resource.handle), code);
                        if (viewRec != nullptr && isTextureInvalidated(viewRec->texture)) {
                            return Result<void>::Failure(
                                    MakeError(ErrorCode::InvalidState,
                                              "cannot sample texture invalidated by partial submission failure", pos));
                        }
                    }
                }
                break;
            }
            case CommandOp::SetVertexBuffer: {
                const CommandSetVertexBufferPayload* payload = rec.TryAs<CommandSetVertexBufferPayload>();
                if (!inPass || payload == nullptr) {
                    return Result<void>::Failure(MakeError(ErrorCode::InvalidState, "invalid SetVertexBuffer in stream", pos));
                }
                if (!m_buffers.IsAlive(payload->buffer, code)) {
                    return Result<void>::Failure(MakeError(code, "vertex buffer is stale or invalid", pos));
                }
                if (isBufferInvalidated(payload->buffer)) {
                    return Result<void>::Failure(
                            MakeError(ErrorCode::InvalidState,
                                      "cannot read vertex buffer invalidated by partial submission failure", pos));
                }
                break;
            }
            case CommandOp::SetIndexBuffer: {
                const CommandSetIndexBufferPayload* payload = rec.TryAs<CommandSetIndexBufferPayload>();
                if (!inPass || payload == nullptr) {
                    return Result<void>::Failure(MakeError(ErrorCode::InvalidState, "invalid SetIndexBuffer in stream", pos));
                }
                if (!m_buffers.IsAlive(payload->buffer, code)) {
                    return Result<void>::Failure(MakeError(code, "index buffer is stale or invalid", pos));
                }
                if (isBufferInvalidated(payload->buffer)) {
                    return Result<void>::Failure(
                            MakeError(ErrorCode::InvalidState,
                                      "cannot read index buffer invalidated by partial submission failure", pos));
                }
                break;
            }
            case CommandOp::SetViewport:
                if (!inPass || rec.TryAs<CommandSetViewportPayload>() == nullptr) {
                    return Result<void>::Failure(MakeError(ErrorCode::InvalidState, "invalid SetViewport in stream", pos));
                }
                break;
            case CommandOp::SetScissor:
                if (!inPass || rec.TryAs<CommandSetScissorPayload>() == nullptr) {
                    return Result<void>::Failure(MakeError(ErrorCode::InvalidState, "invalid SetScissor in stream", pos));
                }
                break;
            case CommandOp::Draw:
                if (!inPass || rec.TryAs<CommandDrawPayload>() == nullptr) {
                    return Result<void>::Failure(MakeError(ErrorCode::InvalidState, "invalid Draw in stream", pos));
                }
                break;
            case CommandOp::DrawIndexed:
                if (!inPass || rec.TryAs<CommandDrawIndexedPayload>() == nullptr) {
                    return Result<void>::Failure(MakeError(ErrorCode::InvalidState, "invalid DrawIndexed in stream", pos));
                }
                break;
            case CommandOp::CopyBufferToBuffer: {
                const CommandCopyBufferToBufferPayload* payload = rec.TryAs<CommandCopyBufferToBufferPayload>();
                if (inPass || payload == nullptr) {
                    return Result<void>::Failure(MakeError(ErrorCode::InvalidState, "invalid CopyBufferToBuffer in stream", pos));
                }
                const BufferRecord* srcRec = m_buffers.Find(payload->source, code);
                if (srcRec == nullptr) {
                    return Result<void>::Failure(MakeError(code, "copy source buffer is stale or invalid", pos));
                }
                const BufferRecord* dstRec = m_buffers.Find(payload->destination, code);
                if (dstRec == nullptr) {
                    return Result<void>::Failure(MakeError(code, "copy destination buffer is stale or invalid", pos));
                }
                if (isBufferInvalidated(payload->source)) {
                    return Result<void>::Failure(
                            MakeError(ErrorCode::InvalidState,
                                      "cannot copy from buffer invalidated by partial submission failure", pos));
                }
                if (payload->destinationOffset == 0 && payload->size == dstRec->desc.size) {
                    markRestored(payload->destination.value);
                }
                break;
            }
            case CommandOp::CopyBufferToTexture: {
                const CommandCopyBufferToTexturePayload* payload = rec.TryAs<CommandCopyBufferToTexturePayload>();
                if (inPass || payload == nullptr) {
                    return Result<void>::Failure(MakeError(ErrorCode::InvalidState, "invalid CopyBufferToTexture in stream", pos));
                }
                if (!m_buffers.IsAlive(payload->buffer, code)) {
                    return Result<void>::Failure(MakeError(code, "copy source buffer is stale or invalid", pos));
                }
                const TextureRecord* dstTex = m_textures.Find(payload->texture, code);
                if (dstTex == nullptr) {
                    return Result<void>::Failure(MakeError(code, "copy destination texture is stale or invalid", pos));
                }
                if (isBufferInvalidated(payload->buffer)) {
                    return Result<void>::Failure(
                            MakeError(ErrorCode::InvalidState,
                                      "cannot upload from buffer invalidated by partial submission failure", pos));
                }
                if (dstTex->desc.mipLevels == 1u && dstTex->desc.arrayLayers == 1u && payload->origin.x == 0 &&
                    payload->origin.y == 0 && payload->origin.z == 0 &&
                    payload->extent.width == dstTex->desc.extent.width &&
                    payload->extent.height == dstTex->desc.extent.height &&
                    payload->extent.depth == dstTex->desc.extent.depth) {
                    markRestored(payload->texture.value);
                }
                break;
            }
            default:
                return Result<void>::Failure(MakeError(ErrorCode::InvalidArgument, "unknown command opcode in stream", pos));
        }
    }
    if (inPass || reader.Index() != commandBuffer.CommandCount() || reader.Offset() != commandBuffer.Bytes().Size()) {
        return Result<void>::Failure(MakeError(ErrorCode::InvalidState, "command stream is unclosed or truncated"));
    }

    outCandidateToken.value = m_lastSubmittedValue + 1u;
    outCandidateToken.epoch = m_epoch;
    return Result<void>::Success();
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

} // namespace nova::rhi

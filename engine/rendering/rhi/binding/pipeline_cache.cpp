#include "binding/pipeline_cache.hpp"

namespace nova::rhi {

Result<void> PipelineCache::Initialize(AllocatorContext allocator, IDevice& device) noexcept {
    if (!allocator.IsValid()) {
        return Result<void>::Failure(Error{ErrorCode::InvalidArgument, StringView("RHI.PipelineCache"),
                                           StringView("invalid cache allocator"), 0});
    }
    if (device.GetEpoch() == 0) {
        return Result<void>::Failure(Error{ErrorCode::InvalidArgument, StringView("RHI.PipelineCache"),
                                           StringView("invalid device epoch"), 1});
    }
    m_device = &device;
    m_epoch = device.GetEpoch();
    m_allocator = allocator;
    m_entries = Array<Entry>(allocator);
    if (!m_entries.Reserve(32)) {
        m_device = nullptr;
        m_entries.Reset();
        return Result<void>::Failure(Error{ErrorCode::OutOfMemory, StringView("RHI.PipelineCache"),
                                           StringView("cache allocation failed"), 2});
    }
    m_hits = 0;
    m_misses = 0;
    return Result<void>::Success();
}

void PipelineCache::Clear() noexcept {
    m_entries.Clear();
    if (m_device != nullptr) {
        m_epoch = m_device->GetEpoch();
    }
}

PipelineKey128 PipelineCache::ComputeKey(const RenderPipelineDesc& desc) noexcept {
    return ComputeCanonicalPipelineKey(desc, 0u);
}

Result<RenderPipelineHandle> PipelineCache::GetOrCreate(const RenderPipelineDesc& desc,
                                                        PipelineKey128* outKey) noexcept {
    if (m_device == nullptr || !m_allocator.IsValid()) {
        return Result<RenderPipelineHandle>::Failure(Error{ErrorCode::InvalidState,
                                                           StringView("RHI.PipelineCache"),
                                                           StringView("pipeline cache not initialized"), 0});
    }
    if (m_device->IsLost()) {
        return Result<RenderPipelineHandle>::Failure(
                Error{ErrorCode::DeviceLost, StringView("RHI.PipelineCache"), StringView("device is lost"), 0});
    }
    const PipelineKey128 key = ComputeKey(desc);
    if (outKey != nullptr) {
        *outKey = key;
    }
    const u32 currentEpoch = m_device->GetEpoch();
    if (currentEpoch != m_epoch) {
        m_entries.Clear();
        m_epoch = currentEpoch;
    }
    for (size_t i = 0; i < m_entries.Size();) {
        const Entry* entry = m_entries.TryGet(i);
        if (entry->key != key) {
            ++i;
            continue;
        }
        bool liveEntry = entry->handle.DeviceEpoch() == currentEpoch;
        bool descMatch = false;
        if (liveEntry) {
            const Result<const RenderPipelineInfo*> infoResult = m_device->GetRenderPipelineInfo(entry->handle);
            if (infoResult.IsErr() || infoResult.Value() == nullptr) {
                liveEntry = false;
            } else {
                const RenderPipelineInfo& info = *infoResult.Value();
                const Result<ShaderStage> vsStage = m_device->GetShaderStage(info.vertexShader);
                const Result<ShaderStage> fsStage = m_device->GetShaderStage(info.fragmentShader);
                const Result<u32> groupCount = m_device->GetPipelineLayoutGroupCount(info.layout);
                if (vsStage.IsErr() || fsStage.IsErr() || groupCount.IsErr()) {
                    liveEntry = false;
                } else {
                    for (u32 g = 0; g < groupCount.Value(); ++g) {
                        const Result<BindGroupLayoutHandle> bgl =
                                m_device->GetPipelineLayoutGroup(info.layout, g);
                        if (bgl.IsErr() || !bgl.Value().IsValid() || bgl.Value().DeviceEpoch() != currentEpoch) {
                            liveEntry = false;
                            break;
                        }
                    }
                }
                if (liveEntry) {
                    // Full canonical descriptor check prevents hash-collision false hits.
                    descMatch = RenderPipelineDescMatchesInfo(desc, info);
                }
            }
        }
        if (!liveEntry) {
            SwapRemoveResult removed;
            (void)m_entries.TrySwapRemove(i, removed);
            continue;
        }
        if (descMatch) {
            ++m_hits;
            return Result<RenderPipelineHandle>::Success(entry->handle);
        }
        ++i;
    }
    const Result<RenderPipelineHandle> created = m_device->CreateRenderPipeline(desc);
    if (created.IsErr()) {
        return Result<RenderPipelineHandle>::Failure(created.GetError());
    }
    if (!m_entries.Reserve(m_entries.Size() + 1)) {
        (void)m_device->DestroyRenderPipeline(created.Value());
        return Result<RenderPipelineHandle>::Failure(
                Error{ErrorCode::OutOfMemory, StringView("RHI.PipelineCache"), StringView("cache entry allocation failed"), 1});
    }
    Entry entry;
    entry.key = key;
    entry.handle = created.Value();
    (void)m_entries.TryPushBack(entry);
    ++m_misses;
    return created;
}

} // namespace nova::rhi

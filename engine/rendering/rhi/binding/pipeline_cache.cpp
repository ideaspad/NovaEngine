#include "binding/pipeline_cache.hpp"

#include "hash/hash.hpp"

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
    u64 lo = Hash64(&desc.layout.value, sizeof(u64), 0x52484950u);
    const u64 shaderWords[2] = {desc.vertexShader.value, desc.fragmentShader.value};
    lo = Hash64(shaderWords, sizeof(shaderWords), lo);
    const u64 primitiveWords[3] = {
            static_cast<u64>(desc.primitive.topology) | (static_cast<u64>(desc.primitive.cullMode) << 8) |
                    (static_cast<u64>(desc.primitive.frontFace) << 16),
            static_cast<u64>(desc.depthStencil.format) |
                    (static_cast<u64>(desc.depthStencil.depthWriteEnabled ? 1u : 0u) << 16) |
                    (static_cast<u64>(desc.depthStencil.depthCompare) << 24) |
                    (static_cast<u64>(desc.depthStencil.stencilEnabled ? 1u : 0u) << 32),
            static_cast<u64>(desc.sampleCount)};
    lo = Hash64(primitiveWords, sizeof(primitiveWords), lo);
    const size_t bufferCount = desc.vertexLayout.buffers.Size();
    lo = Hash64(&bufferCount, sizeof(bufferCount), lo);
    for (size_t i = 0; i < desc.vertexLayout.buffers.Size(); ++i) {
        const VertexBufferLayout& buffer = desc.vertexLayout.buffers[i];
        const u64 words[3] = {buffer.slot, buffer.stride, buffer.perInstance ? 1u : 0u};
        lo = Hash64(words, sizeof(words), lo);
    }
    const size_t attributeCount = desc.vertexLayout.attributes.Size();
    lo = Hash64(&attributeCount, sizeof(attributeCount), lo);
    for (size_t i = 0; i < desc.vertexLayout.attributes.Size(); ++i) {
        const VertexAttribute& attribute = desc.vertexLayout.attributes[i];
        const u64 words[4] = {attribute.location, attribute.bufferSlot,
                              static_cast<u64>(attribute.format), attribute.offset};
        lo = Hash64(words, sizeof(words), lo);
    }
    u64 hi = Hash64(&lo, sizeof(lo), 0x52484951u);
    const size_t colorCount = desc.colorTargets.Size();
    hi = Hash64(&colorCount, sizeof(colorCount), hi);
    for (size_t i = 0; i < desc.colorTargets.Size(); ++i) {
        const ColorTargetState& target = desc.colorTargets[i];
        const u64 words[4] = {static_cast<u64>(target.format) |
                                      (static_cast<u64>(target.writeMask) << 16) |
                                      (static_cast<u64>(target.blend.enabled ? 1u : 0u) << 24),
                              static_cast<u64>(target.blend.color.srcFactor) |
                                      (static_cast<u64>(target.blend.color.dstFactor) << 8) |
                                      (static_cast<u64>(target.blend.color.operation) << 16),
                              static_cast<u64>(target.blend.alpha.srcFactor) |
                                      (static_cast<u64>(target.blend.alpha.dstFactor) << 8) |
                                      (static_cast<u64>(target.blend.alpha.operation) << 16),
                              static_cast<u64>(i)};
        hi = Hash64(words, sizeof(words), hi);
    }
    if (lo == 0 && hi == 0) {
        hi = 1;
    }
    PipelineKey128 key;
    key.lo = lo;
    key.hi = hi;
    return key;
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
    for (size_t i = 0; i < m_entries.Size(); ++i) {
        const Entry* entry = m_entries.TryGet(i);
        if (entry->key == key) {
            bool validHit = entry->handle.DeviceEpoch() == currentEpoch;
            if (validHit) {
                const Result<const RenderPipelineInfo*> infoResult = m_device->GetRenderPipelineInfo(entry->handle);
                if (infoResult.IsErr() || infoResult.Value() == nullptr) {
                    validHit = false;
                } else {
                    const RenderPipelineInfo& info = *infoResult.Value();
                    if (info.layout != desc.layout || info.vertexShader != desc.vertexShader ||
                        info.fragmentShader != desc.fragmentShader ||
                        info.colorTargetCount != static_cast<u32>(desc.colorTargets.Size()) ||
                        info.depthFormat != desc.depthStencil.format || info.sampleCount != desc.sampleCount) {
                        validHit = false;
                    }
                    if (validHit) {
                        for (u32 c = 0; c < info.colorTargetCount && c < info.colorFormats.Size(); ++c) {
                            if (info.colorFormats[c] != desc.colorTargets[c].format) {
                                validHit = false;
                                break;
                            }
                        }
                    }
                    if (validHit) {
                        const Result<ShaderStage> vsStage = m_device->GetShaderStage(info.vertexShader);
                        const Result<ShaderStage> fsStage = m_device->GetShaderStage(info.fragmentShader);
                        const Result<u32> groupCount = m_device->GetPipelineLayoutGroupCount(info.layout);
                        if (vsStage.IsErr() || fsStage.IsErr() || groupCount.IsErr()) {
                            validHit = false;
                        } else {
                            for (u32 g = 0; g < groupCount.Value(); ++g) {
                                const Result<BindGroupLayoutHandle> bgl =
                                        m_device->GetPipelineLayoutGroup(info.layout, g);
                                if (bgl.IsErr() || !bgl.Value().IsValid() ||
                                    bgl.Value().DeviceEpoch() != currentEpoch) {
                                    validHit = false;
                                    break;
                                }
                            }
                        }
                    }
                }
            }
            if (validHit) {
                ++m_hits;
                return Result<RenderPipelineHandle>::Success(entry->handle);
            }
            SwapRemoveResult removed;
            (void)m_entries.TrySwapRemove(i, removed);
            break;
        }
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

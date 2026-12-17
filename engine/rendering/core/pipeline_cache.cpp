#include "core/pipeline_cache.hpp"

#include "hash/hash.hpp"

namespace nova::render {

namespace {

[[nodiscard]] rhi::u64 MixKeyWords(const rhi::u64* words, size_t count, rhi::u64 seed) noexcept {
    return Hash64(words, count * sizeof(rhi::u64), seed);
}

} // namespace

Result<void> PipelineCache::Initialize(AllocatorContext allocator, rhi::IDevice& device) noexcept {
    if (!allocator.IsValid()) {
        return Result<void>::Failure(Error{ErrorCode::InvalidArgument, StringView("Render.PipelineCache"),
                                           StringView("invalid allocator"), 0});
    }
    m_device = &device;
    m_epoch = device.GetEpoch();
    m_allocator = allocator;
    m_entries = Array<Entry>(allocator);
    if (!m_entries.Reserve(32)) {
        m_device = nullptr;
        m_entries.Reset();
        return Result<void>::Failure(
                Error{ErrorCode::OutOfMemory, StringView("Render.PipelineCache"), StringView("cache allocation failed"), 1});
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

rhi::PipelineKey128 PipelineCache::ComputeKey(ShaderDomain domain, const rhi::RenderPipelineDesc& desc) noexcept {
    if (!IsValidShaderDomain(domain)) {
        return {};
    }
    rhi::u64 lo = Hash64(&desc.layout.value, sizeof(rhi::u64), 0x43414348u);
    const rhi::u64 shaderWords[3] = {desc.vertexShader.value, desc.fragmentShader.value,
                                     static_cast<rhi::u64>(domain)};
    lo = MixKeyWords(shaderWords, 3, lo);
    const rhi::u64 primitiveWords[3] = {
            static_cast<rhi::u64>(desc.primitive.topology) | (static_cast<rhi::u64>(desc.primitive.cullMode) << 8) |
                    (static_cast<rhi::u64>(desc.primitive.frontFace) << 16),
            static_cast<rhi::u64>(desc.depthStencil.format) |
                    (static_cast<rhi::u64>(desc.depthStencil.depthWriteEnabled ? 1u : 0u) << 16) |
                    (static_cast<rhi::u64>(desc.depthStencil.depthCompare) << 24) |
                    (static_cast<rhi::u64>(desc.depthStencil.stencilEnabled ? 1u : 0u) << 32),
            static_cast<rhi::u64>(desc.sampleCount)};
    lo = MixKeyWords(primitiveWords, 3, lo);
    const size_t bufferCount = desc.vertexLayout.buffers.Size();
    lo = Hash64(&bufferCount, sizeof(bufferCount), lo);
    for (size_t i = 0; i < desc.vertexLayout.buffers.Size(); ++i) {
        const rhi::VertexBufferLayout& buffer = desc.vertexLayout.buffers[i];
        const rhi::u64 words[3] = {buffer.slot, buffer.stride, buffer.perInstance ? 1u : 0u};
        lo = MixKeyWords(words, 3, lo);
    }
    const size_t attributeCount = desc.vertexLayout.attributes.Size();
    lo = Hash64(&attributeCount, sizeof(attributeCount), lo);
    for (size_t i = 0; i < desc.vertexLayout.attributes.Size(); ++i) {
        const rhi::VertexAttribute& attribute = desc.vertexLayout.attributes[i];
        const rhi::u64 words[4] = {attribute.location, attribute.bufferSlot,
                                   static_cast<rhi::u64>(attribute.format), attribute.offset};
        lo = MixKeyWords(words, 4, lo);
    }
    rhi::u64 hi = Hash64(&lo, sizeof(lo), 0x43414349u);
    const size_t colorCount = desc.colorTargets.Size();
    hi = Hash64(&colorCount, sizeof(colorCount), hi);
    for (size_t i = 0; i < desc.colorTargets.Size(); ++i) {
        const rhi::ColorTargetState& target = desc.colorTargets[i];
        const rhi::u64 words[4] = {static_cast<rhi::u64>(target.format) |
                                           (static_cast<rhi::u64>(target.writeMask) << 16) |
                                           (static_cast<rhi::u64>(target.blend.enabled ? 1u : 0u) << 24),
                                   static_cast<rhi::u64>(target.blend.color.srcFactor) |
                                           (static_cast<rhi::u64>(target.blend.color.dstFactor) << 8) |
                                           (static_cast<rhi::u64>(target.blend.color.operation) << 16),
                                   static_cast<rhi::u64>(target.blend.alpha.srcFactor) |
                                           (static_cast<rhi::u64>(target.blend.alpha.dstFactor) << 8) |
                                           (static_cast<rhi::u64>(target.blend.alpha.operation) << 16),
                                   static_cast<rhi::u64>(i)};
        hi = MixKeyWords(words, 4, hi);
    }
    if (lo == 0 && hi == 0) {
        hi = 1;
    }
    rhi::PipelineKey128 key;
    key.lo = lo;
    key.hi = hi;
    return key;
}

Result<rhi::RenderPipelineHandle> PipelineCache::GetOrCreate(ShaderDomain domain,
                                                             const rhi::RenderPipelineDesc& desc) noexcept {
    if (m_device == nullptr || !m_allocator.IsValid()) {
        return Result<rhi::RenderPipelineHandle>::Failure(Error{ErrorCode::InvalidState,
                                                                StringView("Render.PipelineCache"),
                                                                StringView("pipeline cache not initialized"), 0});
    }
    if (!IsValidShaderDomain(domain)) {
        return Result<rhi::RenderPipelineHandle>::Failure(
                Error{ErrorCode::InvalidArgument, StringView("Render.PipelineCache"), StringView("invalid shader domain"), 0});
    }
    if (m_device->IsLost()) {
        return Result<rhi::RenderPipelineHandle>::Failure(
                Error{ErrorCode::DeviceLost, StringView("Render.PipelineCache"), StringView("device is lost"), 0});
    }
    const rhi::u32 currentEpoch = m_device->GetEpoch();
    if (currentEpoch != m_epoch) {
        m_entries.Clear();
        m_epoch = currentEpoch;
    }
    const rhi::PipelineKey128 key = ComputeKey(domain, desc);
    for (size_t i = 0; i < m_entries.Size(); ++i) {
        const Entry* entry = m_entries.TryGet(i);
        if (entry->key == key && entry->domain == domain) {
            const Result<const rhi::RenderPipelineInfo*> info =
                    m_device->GetRenderPipelineInfo(entry->handle);
            if (info.IsOk()) {
                ++m_hits;
                return Result<rhi::RenderPipelineHandle>::Success(entry->handle);
            }
            // The cached handle is stale; fall through to recreate.
            SwapRemoveResult removed;
            (void)m_entries.TrySwapRemove(i, removed);
            break;
        }
    }
    const Result<rhi::RenderPipelineHandle> created = m_device->CreateRenderPipeline(desc);
    if (created.IsErr()) {
        return Result<rhi::RenderPipelineHandle>::Failure(created.GetError());
    }
    if (!m_entries.Reserve(m_entries.Size() + 1)) {
        (void)m_device->DestroyRenderPipeline(created.Value());
        return Result<rhi::RenderPipelineHandle>::Failure(Error{ErrorCode::OutOfMemory,
                                                                StringView("Render.PipelineCache"),
                                                                StringView("cache entry allocation failed"), 1});
    }
    Entry entry;
    entry.key = key;
    entry.domain = domain;
    entry.handle = created.Value();
    (void)m_entries.TryPushBack(entry);
    ++m_misses;
    return created;
}

} // namespace nova::render

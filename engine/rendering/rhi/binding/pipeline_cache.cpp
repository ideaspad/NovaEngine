#include "binding/pipeline_cache.hpp"

#include <utility>

#include "memory/capacity.hpp"

namespace nova::rhi {

Result<void> PipelineCache::Initialize(AllocatorContext allocator, IDevice& device, size_t maxEntries) noexcept {
    if (!allocator.IsValid()) {
        return Result<void>::Failure(
                NOVA_RHI_MAKE_ERROR(ErrorCode::InvalidArgument, "RHI.PipelineCache", "invalid cache allocator", 0));
    }
    const u32 epoch = device.GetEpoch();
    if (epoch == 0u || epoch > kHandleEpochMask) {
        return Result<void>::Failure(
                NOVA_RHI_MAKE_ERROR(ErrorCode::InvalidArgument, "RHI.PipelineCache", "invalid device epoch", 1));
    }
    constexpr size_t kDefaultInitialReserve = 32u;
    const size_t initialReserve =
            (maxEntries != 0u && maxEntries < kDefaultInitialReserve) ? maxEntries : kDefaultInitialReserve;
    Array<Entry> freshEntries(allocator);
    if (!freshEntries.Reserve(initialReserve)) {
        return Result<void>::Failure(
                NOVA_RHI_MAKE_ERROR(ErrorCode::OutOfMemory, "RHI.PipelineCache", "cache allocation failed", 2));
    }
    m_device = &device;
    m_epoch = epoch;
    m_allocator = allocator;
    m_entries = std::move(freshEntries);
    m_maxEntries = maxEntries;
    m_hits = 0;
    m_misses = 0;
    m_hashCollisions = 0;
    m_staleEvictions = 0;
    m_epochInvalidations = 0;
    return Result<void>::Success();
}

void PipelineCache::Clear() noexcept {
    m_entries.Clear();
    if (m_device != nullptr) {
        const u32 epoch = m_device->GetEpoch();
        if (epoch != 0u && epoch <= kHandleEpochMask) {
            m_epoch = epoch;
        }
    }
}

void PipelineCache::DestroyAllPipelines() noexcept {
    if (m_device != nullptr && !m_device->IsLost() && m_device->GetEpoch() == m_epoch) {
        for (size_t i = 0; i < m_entries.Size(); ++i) {
            const Entry& entry = m_entries[i];
            if (entry.handle.IsValid() && entry.handle.DeviceEpoch() == m_epoch) {
                (void)m_device->DestroyRenderPipeline(entry.handle);
            }
        }
    }
    Clear();
}

PipelineKey128 PipelineCache::ComputeKey(const RenderPipelineDesc& desc) noexcept {
    return ComputeCanonicalPipelineKey(desc, 0u);
}

bool PipelineCache::IsEntryLive(const Entry& entry, u32 currentEpoch,
                                const RenderPipelineInfo** outInfo) const noexcept {
    if (outInfo != nullptr) {
        *outInfo = nullptr;
    }
    if (m_device == nullptr || !entry.handle.IsValid() || entry.handle.DeviceEpoch() != currentEpoch) {
        return false;
    }
    const Result<const RenderPipelineInfo*> infoResult = m_device->GetRenderPipelineInfo(entry.handle);
    if (infoResult.IsErr() || infoResult.Value() == nullptr) {
        return false;
    }
    const RenderPipelineInfo& info = *infoResult.Value();
    if (!info.layout.IsValid() || info.layout.DeviceEpoch() != currentEpoch ||
        !info.vertexShader.IsValid() || info.vertexShader.DeviceEpoch() != currentEpoch ||
        !info.fragmentShader.IsValid() || info.fragmentShader.DeviceEpoch() != currentEpoch) {
        return false;
    }
    const Result<ShaderStage> vsStage = m_device->GetShaderStage(info.vertexShader);
    const Result<ShaderStage> fsStage = m_device->GetShaderStage(info.fragmentShader);
    if (vsStage.IsErr() || vsStage.Value() != ShaderStage::Vertex ||
        fsStage.IsErr() || fsStage.Value() != ShaderStage::Fragment) {
        return false;
    }
    const Result<u32> groupCount = m_device->GetPipelineLayoutGroupCount(info.layout);
    const u32 maxBindGroups = m_device->GetLimits().maxBindGroups;
    if (groupCount.IsErr() || groupCount.Value() > maxBindGroups) {
        return false;
    }
    for (u32 g = 0; g < groupCount.Value(); ++g) {
        const Result<BindGroupLayoutHandle> bgl = m_device->GetPipelineLayoutGroup(info.layout, g);
        if (bgl.IsErr() || !bgl.Value().IsValid() || bgl.Value().DeviceEpoch() != currentEpoch) {
            return false;
        }
    }
    if (outInfo != nullptr) {
        *outInfo = &info;
    }
    return true;
}

size_t PipelineCache::PruneStaleEntries(u32 currentEpoch) noexcept {
    size_t evicted = 0;
    for (size_t i = 0; i < m_entries.Size();) {
        const Entry* entry = m_entries.TryGet(i);
        const RenderPipelineInfo* info = nullptr;
        if (!IsEntryLive(*entry, currentEpoch, &info)) {
            SwapRemoveResult removed;
            (void)m_entries.TrySwapRemove(i, removed);
            ++evicted;
            ++m_staleEvictions;
            continue;
        }
        ++i;
    }
    return evicted;
}

bool PipelineCache::EnsureCapacityForInsert() noexcept {
    if (m_entries.Size() < m_entries.Capacity()) {
        return true;
    }
    size_t plusOne = 0;
    if (!CheckAddSize(m_entries.Size(), 1u, plusOne)) {
        return false;
    }
    if (m_maxEntries != 0u && plusOne > m_maxEntries) {
        return false;
    }
    size_t targetCap = m_entries.Capacity() == 0u ? 32u : m_entries.Capacity();
    size_t doubled = 0;
    if (CheckAddSize(targetCap, targetCap, doubled) && doubled >= plusOne) {
        targetCap = doubled;
    } else {
        targetCap = plusOne;
    }
    if (m_maxEntries != 0u && targetCap > m_maxEntries) {
        targetCap = m_maxEntries;
    }
    if (m_entries.Reserve(targetCap)) {
        return true;
    }
    if (targetCap > plusOne) {
        return m_entries.Reserve(plusOne);
    }
    return false;
}

Result<RenderPipelineHandle> PipelineCache::GetOrCreate(const RenderPipelineDesc& desc,
                                                        PipelineKey128* outKey) noexcept {
    return GetOrCreateInternal(desc, nullptr, outKey);
}

#if !defined(NOVA_SHIPPING) || !NOVA_SHIPPING
Result<RenderPipelineHandle> PipelineCache::GetOrCreateWithForcedKeyForTest(
        const RenderPipelineDesc& desc, PipelineKey128 forcedKey) noexcept {
    return GetOrCreateInternal(desc, &forcedKey, nullptr);
}
#endif

Result<RenderPipelineHandle> PipelineCache::GetOrCreateInternal(const RenderPipelineDesc& desc,
                                                                const PipelineKey128* forcedKey,
                                                                PipelineKey128* outKey) noexcept {
    if (m_device == nullptr || !m_allocator.IsValid()) {
        return Result<RenderPipelineHandle>::Failure(
                NOVA_RHI_MAKE_ERROR(ErrorCode::InvalidState, "RHI.PipelineCache", "pipeline cache not initialized", 0));
    }
    if (m_device->IsLost()) {
        return Result<RenderPipelineHandle>::Failure(
                NOVA_RHI_MAKE_ERROR(ErrorCode::DeviceLost, "RHI.PipelineCache", "device is lost", 0));
    }
    const u32 currentEpoch = m_device->GetEpoch();
    if (currentEpoch == 0u || currentEpoch > kHandleEpochMask) {
        const size_t evicted = m_entries.Size();
        m_entries.Clear();
        m_staleEvictions += static_cast<u64>(evicted);
        return Result<RenderPipelineHandle>::Failure(
                NOVA_RHI_MAKE_ERROR(ErrorCode::InvalidState, "RHI.PipelineCache", "invalid device epoch", 1));
    }
    const PipelineKey128 key = forcedKey != nullptr ? *forcedKey : ComputeKey(desc);
    if (outKey != nullptr) {
        *outKey = key;
    }
    if (currentEpoch != m_epoch) {
        const size_t evicted = m_entries.Size();
        m_entries.Clear();
        m_epoch = currentEpoch;
        ++m_epochInvalidations;
        m_staleEvictions += static_cast<u64>(evicted);
    }
    for (size_t i = 0; i < m_entries.Size();) {
        const Entry* entry = m_entries.TryGet(i);
        if (entry->key != key) {
            ++i;
            continue;
        }
        const RenderPipelineInfo* info = nullptr;
        if (!IsEntryLive(*entry, currentEpoch, &info)) {
            SwapRemoveResult removed;
            (void)m_entries.TrySwapRemove(i, removed);
            ++m_staleEvictions;
            continue;
        }
        // Full canonical descriptor check prevents hash-collision false hits.
        if (RenderPipelineDescMatchesInfo(desc, *info)) {
            ++m_hits;
            return Result<RenderPipelineHandle>::Success(entry->handle);
        }
        ++m_hashCollisions;
        ++i;
    }
    if ((m_maxEntries != 0u && m_entries.Size() >= m_maxEntries) || m_entries.Size() >= m_entries.Capacity()) {
        (void)PruneStaleEntries(currentEpoch);
    }
    if (m_maxEntries != 0u && m_entries.Size() >= m_maxEntries) {
        return Result<RenderPipelineHandle>::Failure(NOVA_RHI_MAKE_ERROR(
                ErrorCode::OutOfCapacity, "RHI.PipelineCache", "pipeline cache capacity exhausted", 2));
    }
    if (!EnsureCapacityForInsert()) {
        return Result<RenderPipelineHandle>::Failure(
                NOVA_RHI_MAKE_ERROR(ErrorCode::OutOfMemory, "RHI.PipelineCache", "cache entry allocation failed", 1));
    }
    const Result<RenderPipelineHandle> created = m_device->CreateRenderPipeline(desc);
    if (created.IsErr()) {
        return Result<RenderPipelineHandle>::Failure(created.GetError());
    }
    Entry entry;
    entry.key = key;
    entry.handle = created.Value();
    if (!m_entries.TryPushBack(entry)) {
        (void)m_device->DestroyRenderPipeline(created.Value());
        return Result<RenderPipelineHandle>::Failure(
                NOVA_RHI_MAKE_ERROR(ErrorCode::OutOfMemory, "RHI.PipelineCache", "cache entry push failed", 3));
    }
    ++m_misses;
    return created;
}

} // namespace nova::rhi

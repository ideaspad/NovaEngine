#include "core/pipeline_cache.hpp"

#include "memory/capacity.hpp"

namespace nova::render {

namespace {

template <typename T>
[[nodiscard]] bool EnsureEntryCapacity(Array<T>& arr) noexcept {
    if (arr.Size() < arr.Capacity()) {
        return true;
    }
    size_t nextCap = arr.Capacity() == 0 ? 32u : arr.Capacity();
    size_t doubled = 0;
    if (!CheckAddSize(nextCap, nextCap, doubled)) {
        size_t plusOne = 0;
        if (!CheckAddSize(arr.Size(), 1u, plusOne)) {
            return false;
        }
        return arr.Reserve(plusOne);
    }
    return arr.Reserve(doubled);
}

} // namespace

Result<void> PipelineCache::Initialize(AllocatorContext allocator, rhi::IDevice& device) noexcept {
    if (!allocator.IsValid()) {
        return Result<void>::Failure(Error{ErrorCode::InvalidArgument, StringView("Render.PipelineCache"),
                                           StringView("invalid allocator"), 0});
    }
    if (device.GetEpoch() == 0u) {
        return Result<void>::Failure(Error{ErrorCode::InvalidArgument, StringView("Render.PipelineCache"),
                                           StringView("invalid device epoch"), 1});
    }
    m_device = &device;
    m_epoch = device.GetEpoch();
    m_allocator = allocator;
    m_entries = Array<Entry>(allocator);
    if (!m_entries.Reserve(32)) {
        m_device = nullptr;
        m_entries.Reset();
        return Result<void>::Failure(Error{ErrorCode::OutOfMemory, StringView("Render.PipelineCache"),
                                           StringView("cache allocation failed"), 2});
    }
    m_leaseValidator = {};
    m_hits = 0;
    m_misses = 0;
    m_hashCollisions = 0;
    m_staleEvictions = 0;
    m_leaseRejections = 0;
    m_epochInvalidations = 0;
    m_firstBoundCount = 0;
    m_firstDrawnCount = 0;
    m_totalCreateUs = 0.0;
    m_totalFirstDrawUs = 0.0;
    return Result<void>::Success();
}

void PipelineCache::Clear() noexcept {
    m_entries.Clear();
    if (m_device != nullptr) {
        m_epoch = m_device->GetEpoch();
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

rhi::PipelineKey128 PipelineCache::ComputeKey(ShaderDomain domain, const rhi::RenderPipelineDesc& desc) noexcept {
    if (!IsValidShaderDomain(domain)) {
        return {};
    }
    // Single canonical key shared with DeviceBase and rhi::PipelineCache (domainTag > 0 distinguishes domains).
    return rhi::ComputeCanonicalPipelineKey(desc, static_cast<rhi::u32>(domain) + 1u);
}

bool PipelineCache::VerifyDependenciesLive(const rhi::RenderPipelineInfo& info, rhi::u32 currentEpoch) const noexcept {
    if (m_device == nullptr) {
        return false;
    }
    if (info.vertexShader.DeviceEpoch() != currentEpoch || info.fragmentShader.DeviceEpoch() != currentEpoch ||
        info.layout.DeviceEpoch() != currentEpoch) {
        return false;
    }
    const Result<rhi::ShaderStage> vsStage = m_device->GetShaderStage(info.vertexShader);
    const Result<rhi::ShaderStage> fsStage = m_device->GetShaderStage(info.fragmentShader);
    const Result<rhi::u32> groupCount = m_device->GetPipelineLayoutGroupCount(info.layout);
    if (vsStage.IsErr() || fsStage.IsErr() || groupCount.IsErr()) {
        return false;
    }
    for (rhi::u32 g = 0; g < groupCount.Value(); ++g) {
        const Result<rhi::BindGroupLayoutHandle> bgl = m_device->GetPipelineLayoutGroup(info.layout, g);
        if (bgl.IsErr() || !bgl.Value().IsValid() || bgl.Value().DeviceEpoch() != currentEpoch) {
            return false;
        }
    }
    return true;
}

rhi::u64 PipelineCache::CountDistinctPrograms() const noexcept {
    rhi::u64 distinct = 0;
    for (size_t i = 0; i < m_entries.Size(); ++i) {
        const Entry& a = m_entries[i];
        bool seenBefore = false;
        for (size_t j = 0; j < i; ++j) {
            const Entry& b = m_entries[j];
            if (a.vertexShader == b.vertexShader && a.fragmentShader == b.fragmentShader &&
                a.hasMappingDigest == b.hasMappingDigest &&
                (!a.hasMappingDigest || a.mappingDigest == b.mappingDigest)) {
                seenBefore = true;
                break;
            }
        }
        if (!seenBefore) {
            ++distinct;
        }
    }
    return distinct;
}

Result<rhi::RenderPipelineHandle> PipelineCache::GetOrCreate(ShaderDomain domain,
                                                             const rhi::RenderPipelineDesc& desc) noexcept {
    const Result<PipelineAcquireResult> res = GetOrCreateInternal(domain, desc, nullptr, PipelineLeaseTag{}, nullptr);
    if (res.IsErr()) {
        return Result<rhi::RenderPipelineHandle>::Failure(res.GetError());
    }
    return Result<rhi::RenderPipelineHandle>::Success(res.Value().handle);
}

Result<PipelineAcquireResult> PipelineCache::GetOrCreateEx(ShaderDomain domain,
                                                           const rhi::RenderPipelineDesc& desc,
                                                           PipelineLeaseTag lease,
                                                           PipelineNowUsFn nowUs) noexcept {
    return GetOrCreateInternal(domain, desc, nullptr, lease, nowUs);
}

#if !defined(NOVA_SHIPPING) || !NOVA_SHIPPING
Result<PipelineAcquireResult> PipelineCache::GetOrCreateWithForcedKeyForTest(
        ShaderDomain domain,
        const rhi::RenderPipelineDesc& desc,
        rhi::PipelineKey128 forcedKey,
        PipelineLeaseTag lease,
        PipelineNowUsFn nowUs) noexcept {
    return GetOrCreateInternal(domain, desc, &forcedKey, lease, nowUs);
}
#endif

Result<PipelineAcquireResult> PipelineCache::GetOrCreateInternal(
        ShaderDomain domain,
        const rhi::RenderPipelineDesc& desc,
        const rhi::PipelineKey128* forcedKey,
        PipelineLeaseTag lease,
        PipelineNowUsFn nowUs) noexcept {
    if (m_device == nullptr || !m_allocator.IsValid()) {
        return Result<PipelineAcquireResult>::Failure(Error{ErrorCode::InvalidState,
                                                            StringView("Render.PipelineCache"),
                                                            StringView("pipeline cache not initialized"), 0});
    }
    if (!IsValidShaderDomain(domain)) {
        return Result<PipelineAcquireResult>::Failure(
                Error{ErrorCode::InvalidArgument, StringView("Render.PipelineCache"), StringView("invalid shader domain"), 0});
    }
    if (m_device->IsLost()) {
        return Result<PipelineAcquireResult>::Failure(
                Error{ErrorCode::DeviceLost, StringView("Render.PipelineCache"), StringView("device is lost"), 0});
    }

    const rhi::u32 currentEpoch = m_device->GetEpoch();
    if (currentEpoch != m_epoch) {
        m_entries.Clear();
        m_epoch = currentEpoch;
        ++m_epochInvalidations;
    }

    // Reject expired package leases BEFORE consulting or inserting into the cache.
    if (!m_leaseValidator.Check(lease, currentEpoch)) {
        ++m_leaseRejections;
        return Result<PipelineAcquireResult>::Failure(Error{ErrorCode::InvalidState,
                                                            StringView("Render.PipelineCache"),
                                                            StringView("package lease expired"), 1});
    }

    const rhi::PipelineKey128 key = forcedKey != nullptr ? *forcedKey : ComputeKey(domain, desc);

    // Scan bucket for matching key + domain; ALWAYS verify full canonical descriptor, epoch,
    // indirect dependency liveness, and lease validity (never hash-only!).
    size_t i = 0;
    while (i < m_entries.Size()) {
        const Entry* entry = m_entries.TryGet(i);
        if (entry->key != key || entry->domain != domain) {
            ++i;
            continue;
        }
        // Check entry lease liveness first.
        if (entry->lease.IsValid() && !m_leaseValidator.Check(entry->lease, currentEpoch)) {
            if (entry->handle.DeviceEpoch() == currentEpoch && m_device->GetRenderPipelineInfo(entry->handle).IsOk()) {
                (void)m_device->DestroyRenderPipeline(entry->handle);
            }
            SwapRemoveResult removed{};
            (void)m_entries.TrySwapRemove(i, removed);
            ++m_leaseRejections;
            ++m_staleEvictions;
            continue;
        }
        // Check device epoch & live RenderPipelineInfo + indirect dependencies.
        const Result<const rhi::RenderPipelineInfo*> infoRes =
                (entry->handle.DeviceEpoch() == currentEpoch) ? m_device->GetRenderPipelineInfo(entry->handle)
                                                              : Result<const rhi::RenderPipelineInfo*>::Failure(
                                                                        Error{ErrorCode::CrossContext,
                                                                              StringView("Render.PipelineCache"),
                                                                              StringView("stale device epoch"), 0});
        if (infoRes.IsErr() || infoRes.Value() == nullptr || !VerifyDependenciesLive(*infoRes.Value(), currentEpoch)) {
            SwapRemoveResult removed{};
            (void)m_entries.TrySwapRemove(i, removed);
            ++m_staleEvictions;
            continue;
        }
        // Full canonical descriptor equality check (handles same-hash different layout & same-program different blend!).
        if (!rhi::RenderPipelineDescMatchesInfo(desc, *infoRes.Value())) {
            ++m_hashCollisions;
            ++i;
            continue;
        }
        // Lease tag mismatch (e.g. different active package leases): keep separate.
        if (entry->lease != lease) {
            ++i;
            continue;
        }
        ++m_hits;
        PipelineAcquireResult hit{};
        hit.handle = entry->handle;
        hit.key = key;
        hit.fromCache = true;
        hit.createUs = 0.0;
        return Result<PipelineAcquireResult>::Success(hit);
    }

    const double t0 = nowUs != nullptr ? nowUs() : 0.0;
    const Result<rhi::RenderPipelineHandle> created = m_device->CreateRenderPipeline(desc);
    const double t1 = nowUs != nullptr ? nowUs() : 0.0;
    if (created.IsErr()) {
        return Result<PipelineAcquireResult>::Failure(created.GetError());
    }
    if (!EnsureEntryCapacity(m_entries)) {
        (void)m_device->DestroyRenderPipeline(created.Value());
        return Result<PipelineAcquireResult>::Failure(Error{ErrorCode::OutOfMemory,
                                                            StringView("Render.PipelineCache"),
                                                            StringView("cache entry allocation failed"), 2});
    }

    const double elapsedUs = (t1 >= t0) ? (t1 - t0) : 0.0;
    Entry entry{};
    entry.key = key;
    entry.domain = domain;
    entry.lease = lease;
    entry.handle = created.Value();
    entry.vertexShader = desc.vertexShader;
    entry.fragmentShader = desc.fragmentShader;
    if (desc.programDesc != nullptr) {
        entry.hasMappingDigest = true;
        entry.mappingDigest = desc.programDesc->mappingDigest;
    }
    entry.createUs = elapsedUs;
    (void)m_entries.TryPushBack(entry);

    ++m_misses;
    m_totalCreateUs += elapsedUs;

    PipelineAcquireResult out{};
    out.handle = created.Value();
    out.key = key;
    out.fromCache = false;
    out.createUs = elapsedUs;
    return Result<PipelineAcquireResult>::Success(out);
}

void PipelineCache::RecordPipelineBound(rhi::RenderPipelineHandle handle, rhi::u64 frameIndex) noexcept {
    if (!handle.IsValid()) {
        return;
    }
    for (size_t i = 0; i < m_entries.Size(); ++i) {
        Entry& e = m_entries.Data()[i];
        if (e.handle == handle) {
            if (!e.boundRecorded) {
                e.boundRecorded = true;
                e.firstBoundFrame = frameIndex;
                ++m_firstBoundCount;
            }
            return;
        }
    }
}

void PipelineCache::RecordPipelineFirstDraw(rhi::RenderPipelineHandle handle,
                                            rhi::u64 frameIndex,
                                            double drawUs) noexcept {
    if (!handle.IsValid()) {
        return;
    }
    for (size_t i = 0; i < m_entries.Size(); ++i) {
        Entry& e = m_entries.Data()[i];
        if (e.handle == handle) {
            if (!e.boundRecorded) {
                e.boundRecorded = true;
                e.firstBoundFrame = frameIndex;
                ++m_firstBoundCount;
            }
            if (!e.firstDrawRecorded) {
                e.firstDrawRecorded = true;
                e.firstDrawFrame = frameIndex;
                e.firstDrawUs = drawUs >= 0.0 ? drawUs : 0.0;
                ++m_firstDrawnCount;
                m_totalFirstDrawUs += e.firstDrawUs;
            }
            return;
        }
    }
}

size_t PipelineCache::InvalidateLease(PipelineLeaseTag lease, bool destroyHandles) noexcept {
    if (!lease.IsValid()) {
        return 0u;
    }
    size_t evicted = 0;
    size_t i = 0;
    while (i < m_entries.Size()) {
        if (m_entries[i].lease == lease) {
            if (destroyHandles && m_device != nullptr && !m_device->IsLost() &&
                m_device->GetEpoch() == m_epoch && m_entries[i].handle.DeviceEpoch() == m_epoch) {
                (void)m_device->DestroyRenderPipeline(m_entries[i].handle);
            }
            SwapRemoveResult removed{};
            (void)m_entries.TrySwapRemove(i, removed);
            ++evicted;
            ++m_staleEvictions;
        } else {
            ++i;
        }
    }
    return evicted;
}

PipelineCacheStats PipelineCache::Stats() const noexcept {
    PipelineCacheStats s{};
    s.hits = m_hits;
    s.misses = m_misses;
    s.hashCollisions = m_hashCollisions;
    s.staleEvictions = m_staleEvictions;
    s.leaseRejections = m_leaseRejections;
    s.epochInvalidations = m_epochInvalidations;
    s.distinctPrograms = CountDistinctPrograms();
    s.firstBoundCount = m_firstBoundCount;
    s.firstDrawnCount = m_firstDrawnCount;
    rhi::u64 unused = 0;
    for (size_t i = 0; i < m_entries.Size(); ++i) {
        if (!m_entries[i].firstDrawRecorded) {
            ++unused;
        }
    }
    s.prewarmedUnusedCount = unused;
    s.totalCreateUs = m_totalCreateUs;
    s.totalFirstDrawUs = m_totalFirstDrawUs;
    return s;
}

} // namespace nova::render

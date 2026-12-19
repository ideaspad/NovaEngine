#include "batch_frames2d.hpp"

namespace nova::render {

namespace {

#if defined(NOVA_SHIPPING) && NOVA_SHIPPING
[[nodiscard]] inline Error FrameError(ErrorCode code, const char*) noexcept {
    return Error{code, StringView{}, StringView{}};
}
#else
[[nodiscard]] Error FrameError(ErrorCode code, const char* reason) noexcept {
    return Error{code, StringView("Renderer2D.BatchFrames2D"), StringView(reason)};
}
#endif

} // namespace

bool BatchFrames2D::CachedGroup::Matches(const CachedGroup& other) const noexcept {
    if (layout != other.layout || count != other.count) {
        return false;
    }
    for (size_t i = 0; i < count; ++i) {
        const auto& a = entries[i].resource;
        const auto& b = other.entries[i].resource;
        if (entries[i].binding != other.entries[i].binding || a.kind != b.kind || a.handle != b.handle ||
            a.offset != b.offset || a.size != b.size || generations[i] != other.generations[i]) {
            return false;
        }
    }
    return true;
}

bool BatchFrames2D::CachedGroup::Uses(rhi::TextureViewHandle view, const uint64_t* replacement) const noexcept {
    for (size_t i = 0; i < count; ++i) {
        const auto& r = entries[i].resource;
        if (r.kind == rhi::BindGroupResource::Kind::TextureView && r.handle == view.value &&
            (!replacement || generations[i] != *replacement)) {
            return true;
        }
    }
    return false;
}

BatchFrames2D::~BatchFrames2D() {
    m_current = nullptr;
    (void)Shutdown();
}

bool BatchFrames2D::Live() const noexcept {
    return m_device && m_device->GetEpoch() == m_epoch && !m_device->IsLost();
}

Result<void> BatchFrames2D::Initialize(AllocatorContext allocator, rhi::IDevice& device, size_t cacheLimit) noexcept {
    if (m_device || !allocator.IsValid() || !cacheLimit) {
        return FrameError(ErrorCode::InvalidArgument, "expected unbound cache, allocator and positive capacity");
    }
    if (device.IsLost() || !device.GetEpoch()) {
        return FrameError(ErrorCode::DeviceLost, "device unavailable");
    }
    m_cache = Array<CachedGroup>(allocator);
    if (!m_cache.Reserve(cacheLimit)) {
        return FrameError(ErrorCode::OutOfMemory, "group cache reserve failed");
    }
    for (size_t i = 0; i < m_slots.Size(); ++i) {
        Slot& slot = m_slots[i];
        slot.bindings = Array<BatchBindings2D>(allocator);
        slot.handles = Array<rhi::BindGroupHandle>(allocator);
        slot.views = Array<View>(allocator);
    }
    m_device = &device;
    m_epoch = device.GetEpoch();
    m_lastRetirement = 0;
    m_lruTick = 0;
    m_cursor = 0;
    m_stats = {};
    m_stats.cacheLimit = cacheLimit;
    return Result<void>::Success();
}

Result<void> BatchFrames2D::Shutdown() noexcept {
    if (Live()) {
        const auto cleared = InvalidateAll();
        if (!cleared) {
            return cleared;
        }
    } else {
        // Never destroy old handles through a new epoch, even when slots collide.
        m_stats.evictions += m_cache.Size();
    }
    m_current = nullptr;
    for (size_t i = 0; i < m_slots.Size(); ++i) {
        m_slots[i] = Slot{};
    }
    m_cache.Reset();
    m_device = nullptr;
    m_epoch = 0;
    return Result<void>::Success();
}

Result<uint32_t> BatchFrames2D::BeginFrame(size_t batchCapacity, size_t viewCapacity) noexcept {
    if (!m_device || m_current) {
        return FrameError(ErrorCode::InvalidState, "expected initialized idle frame slots");
    }
    if (batchCapacity > SIZE_MAX / rhi::kDefaultMaxBindGroups) {
        return FrameError(ErrorCode::SizeOverflow, "batch group table overflow");
    }
    if (Live()) {
        m_device->Poll();
    }
    if (!Live()) {
        return FrameError(ErrorCode::DeviceLost, "device rebind required");
    }
    for (uint32_t i = 0; i < rhi::kMaxFramesInFlight; ++i) {
        const uint32_t index = (m_cursor + i) % rhi::kMaxFramesInFlight;
        Slot& slot = m_slots[index];
        if (slot.token.IsValid() && !m_device->IsComplete(slot.token)) {
            continue;
        }
        if (!slot.bindings.Reserve(batchCapacity) || !slot.handles.Reserve(batchCapacity * rhi::kDefaultMaxBindGroups) ||
            !slot.views.Reserve(viewCapacity)) {
            return FrameError(ErrorCode::OutOfMemory, "frame table reserve failed");
        }
        m_current = &slot;
        m_cursor = (index + 1u) % rhi::kMaxFramesInFlight;
        return index;
    }
    ++m_stats.busyFrames;
    return FrameError(ErrorCode::OutOfCapacity, "all frame slots in flight");
}

Result<void> BatchFrames2D::RegisterView(rhi::TextureHandle texture, rhi::TextureViewHandle view,
                                         uint64_t generation) noexcept {
    if (!m_current || !Live()) {
        return FrameError(ErrorCode::InvalidState, "no live frame");
    }
    const auto source = m_device->GetTextureViewTexture(view);
    if (!source || source.Value() != texture) {
        return FrameError(ErrorCode::InvalidHandle, "view and source texture disagree");
    }
    for (size_t i = 0; i < m_current->views.Size(); ++i) {
        const View& registered = *m_current->views.TryGet(i);
        if (registered.handle == view) {
            if (registered.generation != generation) {
                return FrameError(ErrorCode::VersionMismatch, "view generation changed during frame");
            }
            return Result<void>::Success();
        }
    }
    if (m_current->views.Size() == m_current->views.Capacity()) {
        return FrameError(ErrorCode::OutOfCapacity, "frame view reserve exhausted");
    }
    const auto removed = RemoveView(view, &generation);
    if (!removed) {
        return removed;
    }
    (void)m_current->views.TryPushBack(View{texture, view, generation});
    return Result<void>::Success();
}

Result<rhi::TextureViewHandle> BatchFrames2D::FindView(rhi::TextureHandle texture) const noexcept {
    if (!m_current || !Live()) {
        return FrameError(ErrorCode::InvalidState, "no live frame");
    }
    for (size_t i = 0; i < m_current->views.Size(); ++i) {
        const View& registered = *m_current->views.TryGet(i);
        if (registered.texture == texture) {
            return registered.handle;
        }
    }
    return FrameError(ErrorCode::NotFound, "texture has no registered view");
}

Result<rhi::BindGroupHandle> BatchFrames2D::ResolveGroup(const rhi::BindGroupDesc& desc) noexcept {
    if (!m_current || !Live()) {
        return FrameError(ErrorCode::InvalidState, "no live frame");
    }
    CachedGroup key{};
    if (desc.layout.DeviceEpoch() != m_epoch || desc.entries.Size() > key.entries.Size()) {
        return FrameError(ErrorCode::InvalidArgument, "foreign layout or unsupported binding count");
    }
    key.layout = desc.layout;
    key.count = desc.entries.Size();
    for (size_t i = 0; i < key.count; ++i) {
        key.entries[i] = desc.entries[i];
        const auto& resource = desc.entries[i].resource;
        if (resource.kind == rhi::BindGroupResource::Kind::TextureView) {
            size_t j = 0;
            while (j < m_current->views.Size() && m_current->views.TryGet(j)->handle.value != resource.handle) {
                ++j;
            }
            if (j == m_current->views.Size()) {
                return FrameError(ErrorCode::InvalidHandle, "unregistered batch view");
            }
            key.generations[i] = m_current->views.TryGet(j)->generation;
        }
    }
    size_t victim = m_cache.Size();
    uint64_t oldestTick = UINT64_MAX;
    for (size_t i = 0; i < m_cache.Size(); ++i) {
        CachedGroup& cached = *m_cache.TryGet(i);
        if (cached.Matches(key)) {
            // RHI revalidates the group and every live dependency.
            const auto layout = m_device->GetBindGroupLayoutHandle(cached.group);
            if (!layout) {
                return layout.GetError();
            }
            cached.pinned = true;
            cached.lastUsedTick = ++m_lruTick;
            ++m_stats.hits;
            return cached.group;
        }
        if (!cached.pinned && cached.lastUsedTick < oldestTick) {
            oldestTick = cached.lastUsedTick;
            victim = i;
        }
    }
    if (m_cache.Size() == m_stats.cacheLimit) {
        if (victim == m_cache.Size()) {
            return FrameError(ErrorCode::OutOfCapacity, "all cached groups used by active frame");
        }
        const auto removed = Evict(victim);
        if (!removed) {
            return removed.GetError();
        }
    }
    const auto created = m_device->CreateBindGroup(desc);
    if (!created) {
        return created.GetError();
    }
    key.group = created.Value();
    key.lastUsedTick = ++m_lruTick;
    key.pinned = true;
    (void)m_cache.TryPushBack(key);
    ++m_stats.creates;
    return key.group;
}

Result<void> BatchFrames2D::AddBatch(Span<const rhi::BindGroupHandle> groups, uint32_t textureGroup) noexcept {
    if (!m_current || !Live()) {
        return FrameError(ErrorCode::InvalidState, "no live frame");
    }
    Slot& slot = *m_current;
    if (groups.Size() > rhi::kDefaultMaxBindGroups || slot.bindings.Size() == slot.bindings.Capacity() ||
        groups.Size() > slot.handles.Capacity() - slot.handles.Size()) {
        return FrameError(ErrorCode::OutOfCapacity, "frame batch reserve exhausted");
    }
    if (!groups.IsEmpty() && textureGroup >= groups.Size()) {
        return FrameError(ErrorCode::InvalidArgument, "invalid texture group");
    }
    const size_t first = slot.handles.Size();
    // External groups (e.g. per-slot uniforms) may accompany cached ones.
    // A handle from a prior frame must not bypass this frame's generation checks.
    for (size_t i = 0; i < groups.Size(); ++i) {
        if (groups[i].DeviceEpoch() != m_epoch) {
            return FrameError(ErrorCode::InvalidHandle, "foreign bind group");
        }
        for (size_t j = 0; j < m_cache.Size(); ++j) {
            const auto& cached = *m_cache.TryGet(j);
            if (cached.group == groups[i] && !cached.pinned) {
                return FrameError(ErrorCode::InvalidState, "resolve cached group in current frame first");
            }
        }
    }
    for (size_t i = 0; i < groups.Size(); ++i) {
        (void)slot.handles.TryPushBack(groups[i]);
    }
    (void)slot.bindings.TryPushBack(BatchBindings2D{slot.handles.AsSpan().Subspan(first, groups.Size()), textureGroup});
    return Result<void>::Success();
}

Span<const BatchBindings2D> BatchFrames2D::Bindings() const noexcept {
    if (!m_current || !Live()) {
        return {};
    }
    return m_current->bindings.AsSpan();
}

Result<void> BatchFrames2D::EndFrame(rhi::SubmissionToken lastToken) noexcept {
    if (!m_current) {
        return FrameError(ErrorCode::InvalidState, "no frame to end");
    }
    if (lastToken != rhi::SubmissionToken{}) {
        if (lastToken.epoch != m_epoch || lastToken.value <= m_lastRetirement) {
            return FrameError(ErrorCode::InvalidHandle, "invalid or stale retirement token");
        }
        m_lastRetirement = lastToken.value;
    }
    m_current->token = lastToken;
    m_current->bindings.Clear();
    m_current->handles.Clear();
    m_current->views.Clear();
    m_current = nullptr;
    for (size_t i = 0; i < m_cache.Size(); ++i) {
        m_cache.TryGet(i)->pinned = false;
    }
    return Result<void>::Success();
}

Result<void> BatchFrames2D::Evict(size_t index) noexcept {
    // DeviceBase defers backend destruction through its last submitted token.
    const auto removed = m_device->DestroyBindGroup(m_cache.TryGet(index)->group);
    if (!removed) {
        return removed;
    }
    SwapRemoveResult moved{};
    (void)m_cache.TrySwapRemove(index, moved);
    ++m_stats.evictions;
    return Result<void>::Success();
}

Result<void> BatchFrames2D::RemoveView(rhi::TextureViewHandle view, const uint64_t* replacement) noexcept {
    for (size_t i = m_cache.Size(); i > 0; --i) {
        const CachedGroup& cached = *m_cache.TryGet(i - 1u);
        if (cached.Uses(view, replacement)) {
            if (cached.pinned) {
                return FrameError(ErrorCode::InvalidState, "view already borrowed");
            }
            const auto removed = Evict(i - 1u);
            if (!removed) {
                return removed;
            }
        }
    }
    return Result<void>::Success();
}

Result<void> BatchFrames2D::InvalidateView(rhi::TextureViewHandle view) noexcept {
    if (m_current || !Live() || view.DeviceEpoch() != m_epoch) {
        return FrameError(ErrorCode::InvalidState, "invalidate live views between frames");
    }
    return RemoveView(view, nullptr);
}

Result<void> BatchFrames2D::EvictUnpinnedView(rhi::TextureViewHandle view) noexcept {
    if (!Live() || view.DeviceEpoch() != m_epoch) {
        return FrameError(ErrorCode::InvalidState, "evict view requires live matching epoch");
    }
    if (m_current != nullptr) {
        for (size_t i = 0; i < m_current->views.Size(); ++i) {
            if (m_current->views.TryGet(i)->handle == view) {
                return FrameError(ErrorCode::InvalidState, "view registered in active frame");
            }
        }
    }
    return RemoveView(view, nullptr);
}

Result<void> BatchFrames2D::InvalidateAll() noexcept {
    if (m_current || !Live()) {
        return FrameError(ErrorCode::InvalidState, "invalidate live groups between frames");
    }
    while (!m_cache.IsEmpty()) {
        const auto removed = Evict(m_cache.Size() - 1u);
        if (!removed) {
            return removed;
        }
    }
    return Result<void>::Success();
}

BatchFrameStats2D BatchFrames2D::Stats() const noexcept {
    BatchFrameStats2D stats = m_stats;
    stats.cachedGroups = m_cache.Size();
    stats.residentBytes = m_cache.Capacity() * sizeof(CachedGroup);
    for (size_t i = 0; i < m_slots.Size(); ++i) {
        const Slot& slot = m_slots[i];
        stats.residentBytes += slot.bindings.Capacity() * sizeof(BatchBindings2D) +
                               slot.handles.Capacity() * sizeof(rhi::BindGroupHandle) +
                               slot.views.Capacity() * sizeof(View);
    }
    return stats;
}

Result<void> CreateBlendPipelines2D(rhi::IDevice& device, const rhi::RenderPipelineDesc& baseDesc,
                                    rhi::Format colorFormat, BlendPipelineSet2D& out) noexcept {
    out = BlendPipelineSet2D{};
    if (colorFormat == rhi::Format::Undefined) {
        return FrameError(ErrorCode::InvalidArgument, "valid colorFormat required for 5-blend pipeline set");
    }
    for (uint32_t i = 0u; i < kBlendMode2DCount; ++i) {
        const BlendMode2D mode = static_cast<BlendMode2D>(i);
        const rhi::ColorTargetState target = MakeColorTargetState2D(mode, colorFormat);
        rhi::RenderPipelineDesc desc = baseDesc;
        desc.colorTargets = Span<const rhi::ColorTargetState>(&target, 1u);
        const Result<rhi::RenderPipelineHandle> created = device.CreateRenderPipeline(desc);
        if (created.IsErr()) {
            (void)DestroyBlendPipelines2D(device, out);
            return created.GetError();
        }
        out.Set(mode, created.Value());
    }
    return Result<void>::Success();
}

Result<void> DestroyBlendPipelines2D(rhi::IDevice& device, BlendPipelineSet2D& set) noexcept {
    Result<void> firstErr = Result<void>::Success();
    for (uint32_t i = 0u; i < kBlendMode2DCount; ++i) {
        const BlendMode2D mode = static_cast<BlendMode2D>(i);
        const rhi::RenderPipelineHandle handle = set.Get(mode);
        if (handle.IsValid()) {
            const Result<void> destroyed = device.DestroyRenderPipeline(handle);
            if (destroyed.IsErr() && firstErr.IsOk()) {
                firstErr = destroyed;
            }
            set.Set(mode, rhi::RenderPipelineHandle{});
        }
    }
    return firstErr;
}

} // namespace nova::render

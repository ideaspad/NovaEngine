#include "texture_view_cache2d.hpp"

namespace nova::render {

namespace {

[[nodiscard]] Error ViewCacheError(ErrorCode code, const char* message, uint32_t position = 0u) noexcept {
    return Error{code, StringView("Renderer2D.TextureViewCache2D"), StringView(message), position};
}

} // namespace

TextureViewCache2D::~TextureViewCache2D() {
    m_inFrame = false;
    (void)Shutdown(nullptr);
}

bool TextureViewCache2D::Live() const noexcept {
    return m_device != nullptr && m_device->GetEpoch() == m_epoch && !m_device->IsLost();
}

Result<void> TextureViewCache2D::Initialize(AllocatorContext allocator, rhi::IDevice& device,
                                            size_t capacity) noexcept {
    if (m_device != nullptr || !allocator.IsValid() || capacity == 0u) {
        return ViewCacheError(ErrorCode::InvalidArgument, "expected unbound view cache, allocator, and capacity > 0",
                              1u);
    }
    if (device.IsLost() || device.GetEpoch() == 0u) {
        return ViewCacheError(ErrorCode::DeviceLost, "device unavailable for TextureViewCache2D", 2u);
    }
    m_entries = Array<Entry>(allocator);
    if (!m_entries.Reserve(capacity)) {
        return ViewCacheError(ErrorCode::OutOfMemory, "TextureViewCache2D reserve failed", 3u);
    }
    m_device = &device;
    m_epoch = device.GetEpoch();
    m_capacity = capacity;
    m_accessTick = 0u;
    m_nextViewGeneration = 1u;
    m_inFrame = false;
    m_stats = TextureViewCacheStats2D{};
    m_stats.capacity = capacity;
    return Result<void>::Success();
}

Result<void> TextureViewCache2D::Shutdown(BatchFrames2D* dependentFrames) noexcept {
    if (m_device == nullptr) {
        return Result<void>::Success();
    }
    m_inFrame = false;
    for (size_t i = 0; i < m_entries.Size(); ++i) {
        m_entries.TryGet(i)->pinned = false;
    }
    if (Live()) {
        const Result<void> cleared = InvalidateAll(dependentFrames);
        if (cleared.IsErr()) {
            return cleared;
        }
    } else {
        // Never destroy old-epoch views through a lost or replaced device.
        m_stats.invalidations += m_entries.Size();
        m_entries.Clear();
    }
    m_entries.Reset();
    m_device = nullptr;
    m_epoch = 0u;
    m_capacity = 0u;
    m_accessTick = 0u;
    return Result<void>::Success();
}

Result<void> TextureViewCache2D::RebindDevice(rhi::IDevice& device, BatchFrames2D* dependentFrames) noexcept {
    if (m_device == nullptr) {
        return ViewCacheError(ErrorCode::InvalidState, "TextureViewCache2D not initialized", 1u);
    }
    if (device.IsLost() || device.GetEpoch() == 0u) {
        return ViewCacheError(ErrorCode::DeviceLost, "replacement device unavailable", 2u);
    }
    m_inFrame = false;
    for (size_t i = 0; i < m_entries.Size(); ++i) {
        m_entries.TryGet(i)->pinned = false;
    }
    if (Live() && m_device == &device && m_epoch == device.GetEpoch()) {
        const Result<void> cleared = InvalidateAll(dependentFrames);
        if (cleared.IsErr()) {
            return cleared;
        }
    } else {
        m_stats.invalidations += m_entries.Size();
        m_entries.Clear();
    }
    m_device = &device;
    m_epoch = device.GetEpoch();
    m_accessTick = 0u;
    return Result<void>::Success();
}

void TextureViewCache2D::BeginFrame() noexcept {
    m_inFrame = true;
    for (size_t i = 0; i < m_entries.Size(); ++i) {
        m_entries.TryGet(i)->pinned = false;
    }
}

void TextureViewCache2D::EndFrame() noexcept {
    m_inFrame = false;
    for (size_t i = 0; i < m_entries.Size(); ++i) {
        m_entries.TryGet(i)->pinned = false;
    }
}

Result<void> TextureViewCache2D::EvictAt(size_t index, BatchFrames2D* dependentFrames, bool countAsEviction) noexcept {
    Entry* entry = m_entries.TryGet(index);
    if (entry == nullptr) {
        return ViewCacheError(ErrorCode::InvalidArgument, "view cache entry index out of range", 1u);
    }
    if (entry->pinned) {
        return ViewCacheError(ErrorCode::InvalidState, "cannot evict or invalidate a view pinned in active frame", 2u);
    }
    if (dependentFrames != nullptr) {
        const Result<void> invBg = dependentFrames->EvictUnpinnedView(entry->view);
        if (invBg.IsErr()) {
            return invBg;
        }
    }
    const Result<void> destroyed = m_device->DestroyTextureView(entry->view);
    if (destroyed.IsErr() && destroyed.Code() != ErrorCode::InvalidHandle) {
        return destroyed;
    }
    SwapRemoveResult moved{};
    (void)m_entries.TrySwapRemove(index, moved);
    if (countAsEviction) {
        ++m_stats.evictions;
    } else {
        ++m_stats.invalidations;
    }
    return Result<void>::Success();
}

Result<rhi::TextureViewHandle> TextureViewCache2D::AcquireView(rhi::TextureHandle texture,
                                                               const rhi::TextureViewDesc& desc,
                                                               uint64_t contentGeneration,
                                                               uint64_t* outViewGeneration,
                                                               BatchFrames2D* dependentFrames) noexcept {
    if (m_device == nullptr) {
        return ViewCacheError(ErrorCode::InvalidState, "TextureViewCache2D not initialized", 1u);
    }
    if (!Live()) {
        return ViewCacheError(ErrorCode::DeviceLost, "TextureViewCache2D requires device rebind", 2u);
    }
    if (!texture.IsValid()) {
        return ViewCacheError(ErrorCode::InvalidHandle, "invalid texture handle", 3u);
    }
    if (texture.DeviceEpoch() != m_epoch) {
        return ViewCacheError(ErrorCode::CrossContext, "foreign device epoch texture handle rejected", 4u);
    }

    const Result<rhi::NormalizedTextureDesc> texDesc = m_device->GetTextureDesc(texture);
    if (texDesc.IsErr()) {
        return texDesc.GetError();
    }
    rhi::NormalizedTextureViewDesc normalized{};
    const Result<void> normRes = rhi::NormalizeTextureViewDesc(texDesc.Value(), desc, normalized);
    if (normRes.IsErr()) {
        return normRes.GetError();
    }

    TextureViewCacheKey2D key{};
    key.deviceEpoch = m_epoch;
    key.texture = texture;
    key.viewDesc = normalized;

    size_t lruVictim = m_entries.Size();
    uint64_t oldestTick = UINT64_MAX;
    for (size_t i = 0; i < m_entries.Size(); ++i) {
        Entry& e = *m_entries.TryGet(i);
        if (e.key == key) {
            const Result<rhi::TextureHandle> liveTex = m_device->GetTextureViewTexture(e.view);
            if (liveTex.IsOk() && liveTex.Value() == texture) {
                if (e.contentGeneration != contentGeneration) {
                    e.contentGeneration = contentGeneration;
                    e.viewGeneration = m_nextViewGeneration++;
                }
                e.lastUsedTick = ++m_accessTick;
                if (m_inFrame) {
                    e.pinned = true;
                }
                ++m_stats.hits;
                if (outViewGeneration != nullptr) {
                    *outViewGeneration = e.viewGeneration;
                }
                return e.view;
            }
            // Cached view became invalid externally; invalidate stale bind groups first and recreate below.
            const rhi::TextureViewHandle staleView = e.view;
            if (dependentFrames != nullptr) {
                const Result<void> invBg = dependentFrames->EvictUnpinnedView(staleView);
                if (invBg.IsErr()) {
                    return invBg.GetError();
                }
            }
            e.pinned = false;
            SwapRemoveResult moved{};
            (void)m_entries.TrySwapRemove(i, moved);
            ++m_stats.invalidations;
            break;
        }
    }

    // Re-scan for true LRU unpinned victim if cache is at capacity.
    if (m_entries.Size() == m_capacity) {
        lruVictim = m_entries.Size();
        oldestTick = UINT64_MAX;
        for (size_t i = 0; i < m_entries.Size(); ++i) {
            const Entry& e = *m_entries.TryGet(i);
            if (!e.pinned && e.lastUsedTick < oldestTick) {
                oldestTick = e.lastUsedTick;
                lruVictim = i;
            }
        }
        if (lruVictim == m_entries.Size()) {
            return ViewCacheError(ErrorCode::OutOfCapacity, "all cached texture views are pinned in active frame", 5u);
        }
        const Result<void> evicted = EvictAt(lruVictim, dependentFrames, true);
        if (evicted.IsErr()) {
            return evicted.GetError();
        }
    }

    const Result<rhi::TextureViewHandle> created = m_device->CreateTextureView(texture, desc);
    if (created.IsErr()) {
        return created.GetError();
    }

    Entry fresh{};
    fresh.key = key;
    fresh.view = created.Value();
    fresh.contentGeneration = contentGeneration;
    fresh.viewGeneration = m_nextViewGeneration++;
    fresh.lastUsedTick = ++m_accessTick;
    fresh.pinned = m_inFrame;
    (void)m_entries.TryPushBack(fresh);
    ++m_stats.misses;
    ++m_stats.creates;
    if (outViewGeneration != nullptr) {
        *outViewGeneration = fresh.viewGeneration;
    }
    return fresh.view;
}

Result<uint32_t> TextureViewCache2D::InvalidateTexture(rhi::TextureHandle texture,
                                                       BatchFrames2D* dependentFrames) noexcept {
    if (m_device == nullptr || !Live()) {
        return ViewCacheError(ErrorCode::InvalidState, "TextureViewCache2D requires live device", 1u);
    }
    if (m_inFrame) {
        return ViewCacheError(ErrorCode::InvalidState, "invalidate texture views between frames", 2u);
    }
    if (texture.DeviceEpoch() != m_epoch) {
        return ViewCacheError(ErrorCode::CrossContext, "foreign device epoch texture handle", 3u);
    }
    uint32_t removedCount = 0u;
    for (size_t i = m_entries.Size(); i > 0u; --i) {
        const Entry& e = *m_entries.TryGet(i - 1u);
        if (e.key.texture == texture) {
            const Result<void> res = EvictAt(i - 1u, dependentFrames, false);
            if (res.IsErr()) {
                return res.GetError();
            }
            ++removedCount;
        }
    }
    return removedCount;
}

Result<bool> TextureViewCache2D::InvalidateView(rhi::TextureViewHandle view,
                                                BatchFrames2D* dependentFrames) noexcept {
    if (m_device == nullptr || !Live()) {
        return ViewCacheError(ErrorCode::InvalidState, "TextureViewCache2D requires live device", 1u);
    }
    if (m_inFrame) {
        return ViewCacheError(ErrorCode::InvalidState, "invalidate texture view between frames", 2u);
    }
    if (view.DeviceEpoch() != m_epoch) {
        return ViewCacheError(ErrorCode::CrossContext, "foreign device epoch texture view handle", 3u);
    }
    for (size_t i = 0; i < m_entries.Size(); ++i) {
        if (m_entries.TryGet(i)->view == view) {
            const Result<void> res = EvictAt(i, dependentFrames, false);
            if (res.IsErr()) {
                return res.GetError();
            }
            return true;
        }
    }
    return false;
}

Result<void> TextureViewCache2D::InvalidateAll(BatchFrames2D* dependentFrames) noexcept {
    if (m_device == nullptr || !Live()) {
        return ViewCacheError(ErrorCode::InvalidState, "TextureViewCache2D requires live device", 1u);
    }
    if (m_inFrame) {
        return ViewCacheError(ErrorCode::InvalidState, "invalidate all views between frames", 2u);
    }
    while (!m_entries.IsEmpty()) {
        const Result<void> res = EvictAt(m_entries.Size() - 1u, dependentFrames, false);
        if (res.IsErr()) {
            return res;
        }
    }
    return Result<void>::Success();
}

TextureViewCacheStats2D TextureViewCache2D::Stats() const noexcept {
    TextureViewCacheStats2D out = m_stats;
    out.liveCount = m_entries.Size();
    out.residentBytes = m_entries.Capacity() * sizeof(Entry);
    return out;
}

} // namespace nova::render

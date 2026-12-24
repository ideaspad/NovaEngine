#include "runtime_app_internal.hpp"
#include "runtime_asset_api.hpp"

#include "accounting/host_memory_trim.hpp"
#include "accounting/memory_residency.hpp"
#include "asset_manager.hpp"

namespace nova::runtime2d {

using namespace internal;

namespace internal {
namespace {

struct AssetMemSpinGuard {
    explicit AssetMemSpinGuard(std::atomic<bool>& lock) noexcept : m_lock(lock) {
        while (m_lock.exchange(true, std::memory_order_acquire)) {
        }
    }
    ~AssetMemSpinGuard() noexcept { m_lock.store(false, std::memory_order_release); }
    AssetMemSpinGuard(const AssetMemSpinGuard&) = delete;
    AssetMemSpinGuard& operator=(const AssetMemSpinGuard&) = delete;

    std::atomic<bool>& m_lock;
};

class HistogramDomainAllocator final : public IAllocator {
public:
    using ClockFn = uint64_t (*)(void*) noexcept;

    HistogramDomainAllocator() noexcept : m_instanceId(NextAllocatorInstanceId()) {}

    void Bind(TrackedMemorySession* session, MemoryDomainId domain, ClockFn clockFn, void* clockCtx,
              MemoryDomainResidencyReport* report, std::atomic<bool>* reportLock) noexcept {
        m_session = session;
        m_domain = domain;
        m_clockFn = clockFn;
        m_clockCtx = clockCtx;
        m_report = report;
        m_reportLock = reportLock;
    }

    void DetachReport() noexcept {
        m_report = nullptr;
        m_reportLock = nullptr;
    }

    void Reset() noexcept {
        m_session = nullptr;
        m_domain = kInvalidMemoryDomain;
        m_clockFn = nullptr;
        m_clockCtx = nullptr;
        m_report = nullptr;
        m_reportLock = nullptr;
    }

    [[nodiscard]] AllocatorContext Context() noexcept { return MakeAllocatorContext(*this); }

    void* Allocate(size_t sizeBytes, size_t alignment) noexcept override {
        if (m_session == nullptr || m_domain == kInvalidMemoryDomain) {
            return nullptr;
        }
        const uint64_t monotonicNs = m_clockFn != nullptr ? m_clockFn(m_clockCtx) : 0u;
        void* ptr = m_session->AllocateOwned(m_domain, sizeBytes, alignment, monotonicNs);
        if (m_report != nullptr && m_reportLock != nullptr) {
            AssetMemSpinGuard guard(*m_reportLock);
            if (ptr != nullptr) {
                (void)m_report->RecordAllocate(m_domain, static_cast<uint64_t>(sizeBytes));
            } else {
                (void)m_report->RecordAllocationFailure(m_domain, 1u);
            }
        }
        return ptr;
    }

    bool Deallocate(void* ptr, size_t sizeBytes, size_t alignment) noexcept override {
        if (m_session == nullptr || m_domain == kInvalidMemoryDomain) {
            return false;
        }
        const uint64_t monotonicNs = m_clockFn != nullptr ? m_clockFn(m_clockCtx) : 0u;
        const uint64_t retriesBefore = m_session->RefusedFreeRetryCount(m_domain);
        const bool ok = m_session->ReleaseOwned(m_domain, ptr, sizeBytes, alignment, monotonicNs);
        const uint64_t retriesAfter = m_session->RefusedFreeRetryCount(m_domain);
        if (m_report != nullptr && m_reportLock != nullptr) {
            AssetMemSpinGuard guard(*m_reportLock);
            if (retriesAfter > retriesBefore) {
                (void)m_report->RecordRefusedFreeRetry(m_domain, retriesAfter - retriesBefore);
            }
            if (ok && ptr != nullptr) {
                (void)m_report->RecordFree(m_domain, static_cast<uint64_t>(sizeBytes));
            }
        }
        return ok;
    }

    uint64_t InstanceId() const noexcept override { return m_instanceId; }

private:
    uint64_t m_instanceId = 0u;
    TrackedMemorySession* m_session = nullptr;
    MemoryDomainId m_domain = kInvalidMemoryDomain;
    ClockFn m_clockFn = nullptr;
    void* m_clockCtx = nullptr;
    MemoryDomainResidencyReport* m_report = nullptr;
    std::atomic<bool>* m_reportLock = nullptr;
};

constexpr size_t kMaxRuntimeAssetMemorySlots = 64u;
constexpr uint64_t kDefaultAssetTotalBudgetBytes =
    UINT64_C(2) * static_cast<uint64_t>(asset::kDefaultMaxAssetBytes);
constexpr uint64_t kDefaultAssetMaxPinnedBytes = static_cast<uint64_t>(asset::kDefaultMaxAssetBytes);

struct DomainHookSlot {
    const void* owner = nullptr;
    bool inUse = false;
    HistogramDomainAllocator runtimeAlloc;
    HistogramDomainAllocator renderAlloc;
    HistogramDomainAllocator uiAlloc;
    HistogramDomainAllocator jobsAlloc;
};

DomainHookSlot g_domainHookSlots[kMaxRuntimeAssetMemorySlots]{};
std::atomic<bool> g_assetMemoryRegistryLock{false};

struct RuntimeAssetMemoryState;

struct TrackedProjectTextureAsset {
    uint64_t assetId = 0u;
    asset::AssetHandle<asset::Texture> handle{};
    asset::AssetResidencyTier tier = asset::AssetResidencyTier::HighPriority;
};

struct StagedProjectTextureReload {
    bool active = false;
    uint64_t assetId = 0u;
    uint32_t width = 0u;
    uint32_t height = 0u;
    bool premultiplied = false;
    asset::ReloadTransaction tx{};
    Array<uint8_t> rgbaPixels;

    explicit StagedProjectTextureReload(AllocatorContext alloc) noexcept : rgbaPixels(alloc) {}
};

class RuntimeScratchCachePool final : public IReclaimableMemoryPool {
public:
    RuntimeScratchCachePool(Runtime2DAppImpl& owner, Array<uint8_t>& scratch,
                            uint32_t& inFlightReloads) noexcept
        : m_owner(owner), m_scratch(scratch), m_inFlightReloads(inFlightReloads) {}

    [[nodiscard]] const char* PoolName() const noexcept override { return "runtime2d.scratch_cache"; }
    [[nodiscard]] MemoryDomainId Domain() const noexcept override { return m_owner.domRender; }
    [[nodiscard]] uint64_t ResidentBytes() const noexcept override {
        return static_cast<uint64_t>(m_scratch.Capacity());
    }
    [[nodiscard]] uint64_t ReclaimableBytes() const noexcept override {
        return IsPinnedOrInFlight() ? 0u : static_cast<uint64_t>(m_scratch.Capacity());
    }
    [[nodiscard]] bool IsPinnedOrInFlight() const noexcept override {
        return m_owner.stepActive || m_owner.extractedFrameReady || m_owner.mountingPackage ||
               m_owner.updatingSurface || m_inFlightReloads > 0u;
    }
    [[nodiscard]] MemoryPoolTrimOutcome TrimBytes(uint64_t targetBytes) noexcept override {
        MemoryPoolTrimOutcome out{};
        if (IsPinnedOrInFlight()) {
            out.status = MemoryPoolTrimStatus::PinnedOrInFlight;
            out.residentBytesAfter = ResidentBytes();
            return out;
        }
        const uint64_t cap = static_cast<uint64_t>(m_scratch.Capacity());
        if (cap > 0u && targetBytes > 0u) {
            m_scratch.Reset();
            out.reclaimedBytes = cap;
        }
        out.status = MemoryPoolTrimStatus::Trimmed;
        out.residentBytesAfter = ResidentBytes();
        return out;
    }

private:
    Runtime2DAppImpl& m_owner;
    Array<uint8_t>& m_scratch;
    uint32_t& m_inFlightReloads;
};

class RuntimeAssetCachePool final : public IReclaimableMemoryPool {
public:
    RuntimeAssetCachePool(Runtime2DAppImpl& owner, Unique<asset::AssetManager>& manager,
                          Array<TrackedProjectTextureAsset>& trackedTextures,
                          uint32_t& inFlightReloads) noexcept
        : m_owner(owner), m_manager(manager), m_trackedTextures(trackedTextures),
          m_inFlightReloads(inFlightReloads) {}

    [[nodiscard]] const char* PoolName() const noexcept override { return "runtime2d.asset_cache"; }
    [[nodiscard]] MemoryDomainId Domain() const noexcept override { return m_owner.domRender; }
    [[nodiscard]] uint64_t ResidentBytes() const noexcept override {
        if (!m_manager) {
            return 0u;
        }
        const auto bd = m_manager->QueryResidencyBreakdown();
        return bd.totalResidentBytes >= bd.totalTierPinnedBytes
                   ? (bd.totalResidentBytes - bd.totalTierPinnedBytes)
                   : 0u;
    }
    [[nodiscard]] uint64_t ReclaimableBytes() const noexcept override {
        if (!m_manager || IsPinnedOrInFlight()) {
            return 0u;
        }
        return m_manager->InspectMemory().evictableBytes;
    }
    [[nodiscard]] bool IsPinnedOrInFlight() const noexcept override {
        return m_inFlightReloads > 0u || m_owner.stepActive || m_owner.mountingPackage;
    }
    [[nodiscard]] MemoryPoolTrimOutcome TrimBytes(uint64_t targetBytes) noexcept override {
        MemoryPoolTrimOutcome out{};
        if (!m_manager) {
            out.status = MemoryPoolTrimStatus::Trimmed;
            return out;
        }
        if (IsPinnedOrInFlight()) {
            out.status = MemoryPoolTrimStatus::PinnedOrInFlight;
            out.residentBytesAfter = ResidentBytes();
            return out;
        }
        const uint64_t freed = m_manager->Reclaim(targetBytes);
        // Prune any tracked project texture handles whose slots were evicted by Reclaim().
        size_t writeIdx = 0u;
        for (size_t i = 0u; i < m_trackedTextures.Size(); ++i) {
            const auto& entry = m_trackedTextures.Data()[i];
            if (m_manager->Inspect(entry.handle).IsOk()) {
                if (writeIdx != i) {
                    m_trackedTextures.Data()[writeIdx] = entry;
                }
                ++writeIdx;
            }
        }
        while (m_trackedTextures.Size() > writeIdx) {
            m_trackedTextures.PopBack();
        }
        out.status = MemoryPoolTrimStatus::Trimmed;
        out.reclaimedBytes = freed;
        out.residentBytesAfter = ResidentBytes();
        return out;
    }

private:
    Runtime2DAppImpl& m_owner;
    Unique<asset::AssetManager>& m_manager;
    Array<TrackedProjectTextureAsset>& m_trackedTextures;
    uint32_t& m_inFlightReloads;
};

class RendererSpriteAssetPool final : public IReclaimableMemoryPool {
public:
    explicit RendererSpriteAssetPool(Runtime2DAppImpl& owner) noexcept : m_owner(owner) {}

    [[nodiscard]] const char* PoolName() const noexcept override { return "runtime2d.renderer_sprite_cache"; }
    [[nodiscard]] MemoryDomainId Domain() const noexcept override { return m_owner.domRender; }
    [[nodiscard]] uint64_t ResidentBytes() const noexcept override {
        if (!m_owner.renderer.IsInitialized()) {
            return 0u;
        }
        const AssetTextureStateInfo st = m_owner.renderer.AssetTextureState();
        return st.hydratedGpuBytes + m_owner.assetTrim.retiredLeaseBytes;
    }
    [[nodiscard]] uint64_t ReclaimableBytes() const noexcept override {
        if (!m_owner.renderer.IsInitialized() || IsPinnedOrInFlight()) {
            return 0u;
        }
        if (m_owner.assetTrim.pendingBytes > 0u) {
            return m_owner.assetTrim.pendingBytes;
        }
        const AssetTextureStateInfo st = m_owner.renderer.AssetTextureState();
        if (st.pendingRetiredTextures > 0u || m_owner.renderer.ExternalViewStats().retiredPendingCount > 0u) {
            return UINT64_C(4096);
        }
        return 0u;
    }
    [[nodiscard]] bool IsPinnedOrInFlight() const noexcept override {
        if (!m_owner.renderer.IsInitialized()) {
            return false;
        }
        const AssetTextureStateInfo st = m_owner.renderer.AssetTextureState();
        return st.activeReaderCount > 0u || m_owner.stepActive || m_owner.extractedFrameReady || m_owner.deviceLost;
    }
    [[nodiscard]] MemoryPoolTrimOutcome TrimBytes(uint64_t targetBytes) noexcept override {
        MemoryPoolTrimOutcome out{};
        if (!m_owner.renderer.IsInitialized()) {
            out.status = MemoryPoolTrimStatus::Trimmed;
            return out;
        }
        if (IsPinnedOrInFlight()) {
            out.status = MemoryPoolTrimStatus::PinnedOrInFlight;
            out.residentBytesAfter = ResidentBytes();
            return out;
        }
        const uint64_t beforeRetiredTex = m_owner.renderer.AssetTextureState().reclaimedRetiredTextures;
        const uint64_t beforeRetiredViews = m_owner.renderer.ExternalViewStats().reclaims;
        m_owner.renderer.ReclaimRetiredTextures();
        m_owner.renderer.ReclaimRetiredExternalViews();
        const uint64_t afterRetiredTex = m_owner.renderer.AssetTextureState().reclaimedRetiredTextures;
        const uint64_t afterRetiredViews = m_owner.renderer.ExternalViewStats().reclaims;

        uint64_t reclaimed = 0u;
        if (afterRetiredTex > beforeRetiredTex) {
            reclaimed += (afterRetiredTex - beforeRetiredTex) * UINT64_C(64);
        }
        if (afterRetiredViews > beforeRetiredViews) {
            reclaimed += (afterRetiredViews - beforeRetiredViews) * UINT64_C(64);
        }
        if (targetBytes > m_owner.assetTrim.pendingBytes && reclaimed < targetBytes) {
            m_owner.assetTrim.pendingBytes = targetBytes - reclaimed;
        }
        out.status = MemoryPoolTrimStatus::Trimmed;
        out.reclaimedBytes = reclaimed;
        out.residentBytesAfter = ResidentBytes();
        return out;
    }

private:
    Runtime2DAppImpl& m_owner;
};

class CoreUiFontPinnedPool final : public IReclaimableMemoryPool {
public:
    CoreUiFontPinnedPool(Runtime2DAppImpl& owner, Unique<asset::AssetManager>& manager) noexcept
        : m_owner(owner), m_manager(manager) {}

    [[nodiscard]] const char* PoolName() const noexcept override { return "runtime2d.core_ui_font_pinned"; }
    [[nodiscard]] MemoryDomainId Domain() const noexcept override { return m_owner.domUi; }
    [[nodiscard]] uint64_t ResidentBytes() const noexcept override {
        return m_manager ? m_manager->QueryResidencyBreakdown().totalTierPinnedBytes : 0u;
    }
    [[nodiscard]] uint64_t ReclaimableBytes() const noexcept override { return 0u; }
    [[nodiscard]] bool IsPinnedOrInFlight() const noexcept override { return true; }
    [[nodiscard]] MemoryPoolTrimOutcome TrimBytes(uint64_t) noexcept override {
        MemoryPoolTrimOutcome out{};
        out.status = MemoryPoolTrimStatus::PinnedOrInFlight;
        out.residentBytesAfter = ResidentBytes();
        return out;
    }

private:
    Runtime2DAppImpl& m_owner;
    Unique<asset::AssetManager>& m_manager;
};

struct RuntimeAssetMemoryState {
    static constexpr size_t kMaxStagedReloads = 16u;

    Runtime2DAppImpl& owner;
    DomainHookSlot* hookSlot = nullptr;
    std::atomic<bool> reportLock{false};
    MemoryDomainResidencyReport residencyReport{};
    HostMemoryTrimCoordinator trimCoordinator{};

    Unique<asset::AssetManager> assetManager;
    uint64_t nextAssetVersion = 0u;
    uint32_t inFlightReloadCount = 0u;

    Array<uint8_t> nrg1PackScratch;
    Array<TrackedProjectTextureAsset> trackedTextures;
    Array<StagedProjectTextureReload> stagedReloads;

    RuntimeScratchCachePool scratchPool;
    RuntimeAssetCachePool assetCachePool;
    RendererSpriteAssetPool rendererSpritePool;
    CoreUiFontPinnedPool coreUiFontPinnedPool;

    TrimPoolHandle scratchPoolHandle{};
    TrimPoolHandle assetCachePoolHandle{};
    TrimPoolHandle rendererSpritePoolHandle{};
    TrimPoolHandle coreUiFontPinnedPoolHandle{};

    explicit RuntimeAssetMemoryState(Runtime2DAppImpl& impl, AllocatorContext renderAlloc) noexcept
        : owner(impl),
          nrg1PackScratch(renderAlloc),
          trackedTextures(renderAlloc),
          stagedReloads(renderAlloc),
          scratchPool(impl, nrg1PackScratch, inFlightReloadCount),
          assetCachePool(impl, assetManager, trackedTextures, inFlightReloadCount),
          rendererSpritePool(impl),
          coreUiFontPinnedPool(impl, assetManager) {}

    [[nodiscard]] TrackedProjectTextureAsset* FindTrackedTexture(uint64_t assetId) noexcept {
        for (size_t i = 0u; i < trackedTextures.Size(); ++i) {
            if (trackedTextures.Data()[i].assetId == assetId) {
                return &trackedTextures.Data()[i];
            }
        }
        return nullptr;
    }

    [[nodiscard]] const TrackedProjectTextureAsset* FindTrackedTexture(uint64_t assetId) const noexcept {
        for (size_t i = 0u; i < trackedTextures.Size(); ++i) {
            if (trackedTextures.Data()[i].assetId == assetId) {
                return &trackedTextures.Data()[i];
            }
        }
        return nullptr;
    }

    [[nodiscard]] StagedProjectTextureReload* FindStagedReload(const asset::ReloadTransaction& tx) noexcept {
        for (size_t i = 0u; i < stagedReloads.Size(); ++i) {
            auto& entry = stagedReloads.Data()[i];
            if (entry.active && entry.tx == tx) {
                return &entry;
            }
        }
        return nullptr;
    }

    [[nodiscard]] uint64_t EffectiveTotalBudget() const noexcept {
        return assetManager ? assetManager->CurrentLimits().totalBudgetBytes : 0u;
    }
    [[nodiscard]] uint64_t EffectivePinnedCap() const noexcept {
        if (!assetManager) {
            return 0u;
        }
        const asset::Limits lim = assetManager->CurrentLimits();
        if (lim.maxPinnedBytes > 0u && lim.totalBudgetBytes > 0u) {
            return lim.maxPinnedBytes < lim.totalBudgetBytes ? lim.maxPinnedBytes : lim.totalBudgetBytes;
        }
        if (lim.maxPinnedBytes > 0u) {
            return lim.maxPinnedBytes;
        }
        return lim.totalBudgetBytes;
    }
};

struct RuntimeAssetMemorySlot {
    const Runtime2DAppImpl* impl = nullptr;
    const Renderer2D* rendererKey = nullptr;
    RuntimeAssetMemoryState* state = nullptr;
};

RuntimeAssetMemorySlot g_runtimeAssetMemorySlots[kMaxRuntimeAssetMemorySlots]{};

[[nodiscard]] RuntimeAssetMemoryState* LookupAssetMemoryState(const Runtime2DAppImpl* impl) noexcept {
    if (impl == nullptr) {
        return nullptr;
    }
    AssetMemSpinGuard guard(g_assetMemoryRegistryLock);
    for (size_t i = 0u; i < kMaxRuntimeAssetMemorySlots; ++i) {
        if (g_runtimeAssetMemorySlots[i].impl == impl) {
            return g_runtimeAssetMemorySlots[i].state;
        }
    }
    return nullptr;
}

[[nodiscard]] RuntimeAssetMemoryState* LookupAssetMemoryStateByApp(const Runtime2DApp& app) noexcept {
    if (!app.IsInitialized()) {
        return nullptr;
    }
    const Renderer2D* key = app.Renderer();
    if (key == nullptr) {
        return nullptr;
    }
    AssetMemSpinGuard guard(g_assetMemoryRegistryLock);
    for (size_t i = 0u; i < kMaxRuntimeAssetMemorySlots; ++i) {
        if (g_runtimeAssetMemorySlots[i].rendererKey == key) {
            return g_runtimeAssetMemorySlots[i].state;
        }
    }
    return nullptr;
}

[[nodiscard]] DomainHookSlot* AcquireDomainHookSlot(const void* owner) noexcept {
    AssetMemSpinGuard guard(g_assetMemoryRegistryLock);
    for (size_t i = 0u; i < kMaxRuntimeAssetMemorySlots; ++i) {
        if (!g_domainHookSlots[i].inUse) {
            g_domainHookSlots[i].owner = owner;
            g_domainHookSlots[i].inUse = true;
            return &g_domainHookSlots[i];
        }
    }
    return nullptr;
}

void ResetScratchIfGrown(Array<uint8_t>& scratch, size_t prevCap) noexcept {
    if (scratch.Capacity() > prevCap) {
        scratch.Reset();
    } else {
        scratch.Clear();
    }
}

[[nodiscard]] bool PackRgba8ToNrg1(Array<uint8_t>& scratch, uint32_t width, uint32_t height,
                                   Span<const uint8_t> rgbaPixels) noexcept {
    if (width == 0u || height == 0u || width > asset::kDefaultMaxTextureDimension ||
        height > asset::kDefaultMaxTextureDimension || rgbaPixels.Data() == nullptr) {
        return false;
    }
    const uint64_t pixelBytes = static_cast<uint64_t>(width) * static_cast<uint64_t>(height) * 4u;
    if (rgbaPixels.Size() != pixelBytes) {
        return false;
    }
    const size_t prevCap = scratch.Capacity();
    const size_t totalBytes = static_cast<size_t>(pixelBytes + asset::kNrg1HeaderBytes);
    scratch.Clear();
    if (!scratch.Reserve(totalBytes)) {
        ResetScratchIfGrown(scratch, prevCap);
        return false;
    }
    const uint8_t header[asset::kNrg1HeaderBytes] = {
        'N', 'R', 'G', '1',
        static_cast<uint8_t>(width & 0xFFu),
        static_cast<uint8_t>((width >> 8u) & 0xFFu),
        static_cast<uint8_t>(height & 0xFFu),
        static_cast<uint8_t>((height >> 8u) & 0xFFu),
    };
    for (uint8_t b : header) {
        if (!scratch.TryPushBack(b)) {
            ResetScratchIfGrown(scratch, prevCap);
            return false;
        }
    }
    for (size_t i = 0u; i < rgbaPixels.Size(); ++i) {
        if (!scratch.TryPushBack(rgbaPixels.Data()[i])) {
            ResetScratchIfGrown(scratch, prevCap);
            return false;
        }
    }
    return true;
}

[[nodiscard]] Error CheckAssetLimitsFailClosed(const RuntimeAssetMemoryState& state, uint64_t incomingBytes) noexcept {
    if (!state.assetManager) {
        return Error{};
    }
    const asset::Limits lim = state.assetManager->CurrentLimits();
    if (incomingBytes > static_cast<uint64_t>(lim.maxBytes)) {
        return MakeRuntimeError(ErrorCode::OutOfCapacity, "Runtime2D asset exceeds single-asset byte limit", 41u);
    }
    const uint64_t pendingNow = static_cast<uint64_t>(state.assetManager->PendingBytes());
    if (pendingNow > static_cast<uint64_t>(lim.pendingBytes) ||
        incomingBytes > static_cast<uint64_t>(lim.pendingBytes) - pendingNow) {
        return MakeRuntimeError(ErrorCode::OutOfCapacity, "Runtime2D asset exceeds staging byte limit", 41u);
    }
    return Error{};
}

[[nodiscard]] Error CheckTotalBudgetFailClosed(const RuntimeAssetMemoryState& state, uint64_t incomingBytes) noexcept {
    const uint64_t totalBudget = state.EffectiveTotalBudget();
    if (totalBudget == 0u || !state.assetManager) {
        return Error{};
    }
    const auto breakdown = state.assetManager->QueryResidencyBreakdown();
    const uint64_t used = breakdown.totalResidentBytes + breakdown.retiredLeaseBytes + breakdown.pendingStagingBytes;
    if (used > totalBudget || incomingBytes > totalBudget - used) {
        return MakeRuntimeError(ErrorCode::OutOfCapacity, "Runtime2D asset residency budget exceeded", 41u);
    }
    return Error{};
}

[[nodiscard]] Error CheckPinnedBudgetFailClosed(const RuntimeAssetMemoryState& state, uint64_t additionalPinnedBytes) noexcept {
    const uint64_t pinnedCap = state.EffectivePinnedCap();
    if (pinnedCap == 0u || !state.assetManager) {
        return Error{};
    }
    const auto breakdown = state.assetManager->QueryResidencyBreakdown();
    if (breakdown.totalTierPinnedBytes > pinnedCap || additionalPinnedBytes > pinnedCap - breakdown.totalTierPinnedBytes) {
        return MakeRuntimeError(ErrorCode::OutOfCapacity, "Runtime2D pinned asset budget exceeded", 41u);
    }
    return Error{};
}

[[nodiscard]] Error CheckPinnedReloadBudgetFailClosed(RuntimeAssetMemoryState& state, uint64_t assetId,
                                                      uint64_t incomingBytes) noexcept {
    const uint64_t pinnedCap = state.EffectivePinnedCap();
    if (pinnedCap == 0u || !state.assetManager) {
        return Error{};
    }
    uint64_t currentSlotBytes = 0u;
    if (const auto* tracked = state.FindTrackedTexture(assetId)) {
        auto lease = state.assetManager->Acquire(tracked->handle);
        if (lease.IsOk()) {
            currentSlotBytes = static_cast<uint64_t>(lease.Value().Bytes().Size());
        }
    }
    const uint64_t growth = incomingBytes > currentSlotBytes ? (incomingBytes - currentSlotBytes) : 0u;
    const auto bd = state.assetManager->QueryResidencyBreakdown();
    if (bd.totalTierPinnedBytes > pinnedCap || growth > pinnedCap - bd.totalTierPinnedBytes) {
        return MakeRuntimeError(ErrorCode::OutOfCapacity, "Runtime2D pinned asset budget exceeded", 41u);
    }
    return Error{};
}

[[nodiscard]] Result<void> PublishTypedAssetWithTier(RuntimeAssetMemoryState& state, asset::AssetKey key,
                                                     Span<const uint8_t> payloadBytes,
                                                     asset::AssetResidencyTier tier,
                                                     asset::AssetHandle<asset::Texture>* outTexHandle = nullptr) noexcept {
    if (!state.assetManager || !state.assetManager->IsValid()) {
        return MakeRuntimeError(ErrorCode::InvalidState, "Runtime2D asset manager unavailable", 41u);
    }
    if (key.guid == 0u || payloadBytes.Data() == nullptr || payloadBytes.IsEmpty() ||
        payloadBytes.Size() > UINT32_MAX) {
        return MakeRuntimeError(ErrorCode::InvalidArgument, "invalid Runtime2D asset payload", 41u);
    }
    const Error limitErr = CheckAssetLimitsFailClosed(state, static_cast<uint64_t>(payloadBytes.Size()));
    if (!limitErr.IsOk()) {
        return limitErr;
    }
    const Error totalBudgetErr = CheckTotalBudgetFailClosed(state, static_cast<uint64_t>(payloadBytes.Size()));
    if (!totalBudgetErr.IsOk()) {
        return totalBudgetErr;
    }
    if (tier == asset::AssetResidencyTier::Pinned) {
        const Error pinnedErr = CheckPinnedBudgetFailClosed(state, static_cast<uint64_t>(payloadBytes.Size()));
        if (!pinnedErr.IsOk()) {
            return pinnedErr;
        }
    }

    const asset::Content content{
        ++state.nextAssetVersion,
        static_cast<uint32_t>(payloadBytes.Size()),
        Fnv1a64(payloadBytes.Data(), payloadBytes.Size()),
    };

    auto publishTyped = [&]<class Tag>() noexcept -> Result<void> {
        auto req = state.assetManager->Load<Tag>(key, content);
        if (req.IsErr()) {
            return req.GetError();
        }
        if (req.Value().started) {
            auto comp = state.assetManager->Complete(req.Value().subscription.ticket, payloadBytes);
            if (comp.IsErr()) {
                return comp.GetError();
            }
            auto pub = state.assetManager->Publish(req.Value().subscription.ticket);
            if (pub.IsErr()) {
                return pub.GetError();
            }
        }
        if (tier != asset::AssetResidencyTier::Evictable) {
            auto tierRes = state.assetManager->SetAssetResidencyTier(req.Value().handle, tier);
            if (tierRes.IsErr()) {
                return tierRes.GetError();
            }
        }
        if constexpr (Tag::kType == asset::AssetType::Texture) {
            if (outTexHandle != nullptr) {
                *outTexHandle = req.Value().handle;
            }
        }
        return Result<void>::Success();
    };

    switch (key.type) {
        case asset::AssetType::Blob:
            return publishTyped.template operator()<asset::Blob>();
        case asset::AssetType::Texture:
            return publishTyped.template operator()<asset::Texture>();
        case asset::AssetType::Scene:
            return publishTyped.template operator()<asset::Scene>();
        case asset::AssetType::Script:
            return publishTyped.template operator()<asset::Script>();
        case asset::AssetType::UIDocument:
            return publishTyped.template operator()<asset::UIDocument>();
        case asset::AssetType::UIStyle:
            return publishTyped.template operator()<asset::UIStyle>();
    }
    return MakeRuntimeError(ErrorCode::InvalidArgument, "unsupported Runtime2D asset type", 41u);
}

[[nodiscard]] Result<void> UpsertTrackedTexture(RuntimeAssetMemoryState& state, uint64_t assetId,
                                                asset::AssetHandle<asset::Texture> handle,
                                                asset::AssetResidencyTier tier) noexcept {
    if (auto* existing = state.FindTrackedTexture(assetId)) {
        existing->handle = handle;
        existing->tier = tier;
        return Result<void>::Success();
    }
    if (state.trackedTextures.Size() == state.trackedTextures.Capacity()) {
        const size_t nextCap = state.trackedTextures.Capacity() > 0u ? state.trackedTextures.Capacity() * 2u : 16u;
        if (!state.trackedTextures.Reserve(nextCap)) {
            return MakeRuntimeError(ErrorCode::OutOfMemory, "tracked project texture table reserve failed", 41u);
        }
    }
    if (!state.trackedTextures.TryPushBack(TrackedProjectTextureAsset{assetId, handle, tier})) {
        return MakeRuntimeError(ErrorCode::OutOfMemory, "tracked project texture table push failed", 41u);
    }
    return Result<void>::Success();
}

const CatalogTextureEntry* FindTexture(const Array<CatalogTextureEntry>& entries, uint64_t guid) noexcept {
    for (const auto& entry : entries.AsSpan()) {
        if (entry.guid == guid) return &entry;
    }
    return nullptr;
}

bool SceneUsesTexture(const SceneWorld* scene, uint64_t guid) noexcept {
    if (!scene || !guid) return false;
    const auto& pool = scene->Entities();
    for (uint32_t slot = 0u; slot < pool.Capacity(); ++slot) {
        const auto entity = pool.At(slot);
        if (!entity.IsValid() || !pool.IsAlive(entity)) continue;
        const auto* sprite = scene->GetSprite2D(entity);
        if (sprite && sprite->textureAssetId == guid) return true;
    }
    return false;
}

bool InUse(const LivePresentationBundle& b, const SceneWorld* scene, uint64_t guid) noexcept {
    if (SceneUsesTexture(scene, guid)) return true;
    for (const auto& request : b.activeSpriteDraws.AsSpan()) {
        if (request.image.guid == guid) return true;
    }
#if defined(NOVA_RUNTIME2D_HAS_UI) && NOVA_RUNTIME2D_HAS_UI
    for (size_t i = 0u; i < b.uiMountedDocs.Size(); ++i) {
        if (b.uiMountedDocActive[i] && b.uiSlotBindings[i].slotKey && b.uiSlotBindings[i].textureGuid == guid) return true;
    }
#endif
    return false;
}

Result<void> BindTexture(LivePresentationBundle& b, uint64_t guid, uint32_t variant, uint64_t version,
                         uint32_t width, uint32_t height, rhi::TextureHandle handle, bool premultiplied) noexcept {
    ::nova::presentation::sprites::StandaloneTextureDesc desc{};
    desc.textureGuid = guid;
    desc.variant = variant;
    desc.width = width;
    desc.height = height;
    desc.texture = handle;
    desc.contentVersion = version;
    desc.deviceEpoch = b.spriteCache.CurrentDeviceEpoch();
    desc.premultiplied = premultiplied;
    return b.spriteCache.PrepareStandaloneTexture(desc);
}

} // namespace

ProjectTextureTransaction::~ProjectTextureTransaction() {
    if (!m_active) return;
    m_bundle.spriteCache.RollbackStandaloneBatch();
    m_renderer.RollbackProjectTextureBatch();
}

Result<void> ProjectTextureTransaction::Begin() noexcept {
    auto started = m_renderer.BeginProjectTextureBatch();
    if (started.IsErr()) return started;
    started = m_bundle.spriteCache.BeginStandaloneBatch();
    if (started.IsErr()) {
        m_renderer.RollbackProjectTextureBatch();
        return started;
    }
    m_active = true;
    return {};
}

Result<void> ProjectTextureTransaction::Stage(uint64_t guid, uint32_t variant, uint64_t contentVersion,
                                               uint32_t width, uint32_t height, Span<const uint8_t> pixels,
                                               bool premultiplied) noexcept {
    // A replacement changes the natural size of every existing whole-texture binding.
    // Validate the currently published transforms before uploading or committing this batch.
    if (!m_bundle.activeSpriteDraws.IsEmpty()) {
        const auto image = ::nova::presentation::sprites::SpriteImageRef::MakeTexture(guid, variant);
        auto resolved = m_bundle.spriteCache.ResolveImageRef(image);
        auto& source = resolved.source;
        if (!resolved.IsReady() || source.sourceWidth != width || source.sourceHeight != height) {
            source.sourceWidth = source.cropW = width;
            source.sourceHeight = source.cropH = height;
            for (const auto& draw : m_bundle.activeSpriteDraws.AsSpan()) {
                if (draw.image.guid != guid || draw.image.variant != variant) continue;
                Rect2 bounds{};
                const auto geometry = ::nova::presentation::sprites::ComputeSpriteWorldBounds(
                    source, draw.worldTransform, draw.style, bounds);
                if (geometry.IsErr()) return geometry;
            }
        }
    }
    auto upload = m_renderer.PrepareProjectTextureRGBA8(guid, width, height, pixels, premultiplied);
    if (upload.IsErr()) return upload.GetError();
    return BindTexture(m_bundle, guid, variant, contentVersion, width, height, upload.Value(), premultiplied);
}

Result<void> ProjectTextureTransaction::RemoveBinding(uint64_t guid) noexcept {
    const auto* previous = FindTexture(m_bundle.catalogTextures, guid);
    return m_bundle.spriteCache.PrepareStandaloneRemoval(guid, previous ? previous->variant : 0u);
}

Result<void> ProjectTextureTransaction::PrepareOverride(uint64_t id, uint32_t width, uint32_t height,
                                                         Span<const uint8_t> pixels, bool premultiplied) noexcept {
    if (m_bundle.IsPrivateTexture(id)) {
        return MakeRuntimeError(ErrorCode::InvalidState, "texture is owned by a presentation extension");
    }
    auto step = Begin();
    if (step.IsErr()) return step;
    const auto* previous = FindTexture(m_bundle.catalogTextures, id);
    if (previous && previous->variant != 0u && InUse(m_bundle, m_scene, id)) {
        return MakeRuntimeError(ErrorCode::InvalidState, "cannot replace an active variant with a default binding");
    }
    m_explicitId = id;
    step = RemoveBinding(id);
    if (step.IsErr()) return step;
    return Stage(id, 0u, 1u, width, height, pixels, premultiplied);
}

Result<void> ProjectTextureTransaction::PrepareRemoval(uint64_t id) noexcept {
    if (m_bundle.IsPrivateTexture(id)) {
        return MakeRuntimeError(ErrorCode::InvalidState, "texture is owned by a presentation extension");
    }
    auto step = Begin();
    if (step.IsErr()) return step;
    if (id && InUse(m_bundle, m_scene, id)) return MakeRuntimeError(ErrorCode::InvalidState, "project texture still in use");
    m_explicitId = id;
    step = m_renderer.PrepareProjectTextureRemoval(id);
    if (step.IsErr()) return step;
    return RemoveBinding(id);
}

Result<void> ProjectTextureTransaction::PrepareCatalog(const asset::PresentationCatalog& catalog,
                                                        Span<const uint8_t> payload) noexcept {
    // Physical project textures are keyed by GUID. Never alias two variants to the last upload.
    const auto records = catalog.Records();
    size_t count = 0u;
    for (const auto& rec : records) {
        if (rec.kind == asset::CatalogKind::TextureNrg1) ++count;
    }
    if (count == 0u && m_bundle.catalogTextures.IsEmpty()) return {};
    if (count > 64u) return MakeRuntimeError(ErrorCode::OutOfCapacity, "catalog exceeds project texture limit");
    if (count && !m_catalog.Reserve(count)) return MakeRuntimeError(ErrorCode::OutOfMemory, "catalog texture index");
    for (const auto& rec : records) {
        if (rec.kind != asset::CatalogKind::TextureNrg1) continue;
        if (FindTexture(m_catalog, rec.guid)) {
            return MakeRuntimeError(ErrorCode::DuplicateKey, "multiple catalog textures use the same project GUID");
        }
        if (!FindTexture(m_bundle.catalogTextures, rec.guid) && m_renderer.ResolveProjectTexture(rec.guid).IsValid()) {
            return MakeRuntimeError(ErrorCode::AlreadyExists, "catalog texture conflicts with a project texture");
        }
        if (!m_catalog.TryPushBack(CatalogTextureEntry{rec.guid, rec.variant, rec.contentVersion})) {
            return MakeRuntimeError(ErrorCode::OutOfMemory, "catalog texture record");
        }
    }
    auto step = Begin();
    if (step.IsErr()) return step;
    // Mark retired rows before adding anything, including a complete 64-to-64 replacement.
    for (const auto& old : m_bundle.catalogTextures.AsSpan()) {
        const auto* next = FindTexture(m_catalog, old.guid);
        if (next && next->variant == old.variant) continue;
        if (InUse(m_bundle, m_scene, old.guid)) {
            return MakeRuntimeError(ErrorCode::InvalidState, "cannot retire texture of an active presentation");
        }
        step = RemoveBinding(old.guid);
        if (step.IsErr()) return step;
        if (!next) {
            step = m_renderer.PrepareProjectTextureRemoval(old.guid);
            if (step.IsErr()) return step;
        }
    }

    asset::CatalogDiagnostic diagnostic{};
    for (size_t i = 0u; i < records.Size(); ++i) {
        const auto& rec = records[i];
        if (rec.kind != asset::CatalogKind::TextureNrg1) continue;
        auto wire = catalog.SlicePayload(static_cast<uint32_t>(i), payload, &diagnostic);
        if (wire.IsErr()) return wire.GetError();
        if (wire.Value().Size() > asset::kDefaultMaxAssetBytes) {
            return MakeRuntimeError(ErrorCode::OutOfCapacity, "catalog texture exceeds asset byte limit");
        }
        auto nrg = asset::Nrg1TextureView::Parse(wire.Value(), asset::kDefaultMaxTextureDimension, &diagnostic);
        if (nrg.IsErr()) return nrg.GetError();
        step = Stage(rec.guid, rec.variant, rec.contentVersion, nrg.Value().Width(), nrg.Value().Height(),
                     nrg.Value().Pixels(), false);
        if (step.IsErr()) return step;
    }
    return {};
}

void ProjectTextureTransaction::Commit() noexcept {
    if (!m_active) return;
    m_renderer.CommitProjectTextureBatch();
    m_bundle.spriteCache.CommitStandaloneBatch();
    if (m_explicitId) {
        auto& owned = m_bundle.catalogTextures;
        for (size_t i = 0u; i < owned.Size(); ++i) {
            if (owned[i].guid != m_explicitId) continue;
            owned[i] = owned[owned.Size() - 1u];
            owned.PopBack();
            break;
        }
    } else {
        m_bundle.catalogTextures = std::move(m_catalog);
    }
    m_active = false;
}

Result<void> RefreshProjectTextureBindings(Renderer2D& renderer, LivePresentationBundle& bundle) noexcept {
    const auto count = renderer.ProjectTextureCount();
    if (!count) return {};
    auto result = bundle.spriteCache.BeginStandaloneBatch();
    if (result.IsErr()) return result;
    for (uint32_t i = 0u; i < count; ++i) {
        uint64_t guid = 0u;
        uint32_t width = 0u, height = 0u;
        rhi::TextureHandle texture{};
        if (!renderer.ProjectTextureAt(i, guid, width, height, texture) || !texture.IsValid()) {
            result = MakeRuntimeError(ErrorCode::InvalidHandle, "project texture unavailable during rebind", i + 1u);
            break;
        }
        if (bundle.IsPrivateTexture(guid)) continue;
        const auto* entry = FindTexture(bundle.catalogTextures, guid);
        result = BindTexture(bundle, guid, entry ? entry->variant : 0u, entry ? entry->contentVersion : 1u,
                             width, height, texture, renderer.IsProjectTexturePremultiplied(guid));
        if (result.IsErr()) break;
    }
    if (result.IsErr()) {
        bundle.spriteCache.RollbackStandaloneBatch();
        return result;
    }
    bundle.spriteCache.CommitStandaloneBatch();
    return {};
}

} // namespace internal

const internal::ProjectAtlasPage* Runtime2DAppImpl::FindProjectAtlas(uint64_t id) const noexcept {
    for (const auto& page : projectAtlases.AsSpan()) {
        if (page.assetId == id) {
            return &page;
        }
    }
    return nullptr;
}

Result<Rect2> Runtime2DAppImpl::ResolveSpriteUv(const Sprite2DComponent* sprite) const noexcept {
    const Rect2 full(Vec2(0.0f, 0.0f), Vec2(1.0f, 1.0f));
    if (!sprite) {
        return Result<Rect2>::Success(full);
    }
    if (sprite->useExplicitUv) {
        return Result<Rect2>::Success(
            Rect2(Vec2(sprite->u0, sprite->v0), Vec2(sprite->u1 - sprite->u0, sprite->v1 - sprite->v0)));
    }
    if (sprite->textureAssetId == 0u) {
        const uint32_t tile = sprite->atlasTileIndex & 3u;
        const float u0 = (tile & 1u) ? 0.5f : 0.0f;
        const float v0 = (tile & 2u) ? 0.5f : 0.0f;
        return Result<Rect2>::Success(Rect2(Vec2(u0, v0), Vec2(0.5f, 0.5f)));
    }
    const auto* page = FindProjectAtlas(sprite->textureAssetId);
    if (!page) {
        return Result<Rect2>::Success(full);
    }
    const auto* tile = page->Find(sprite->atlasTileIndex);
    if (!tile) {
        return Result<Rect2>::Failure(
            MakeRuntimeError(ErrorCode::NotFound, "project sprite tile not found", sprite->atlasTileIndex));
    }
    const float pageWidth = static_cast<float>(page->width);
    const float pageHeight = static_cast<float>(page->height);
    // The sampler clamps only at the outer page. For an unpadded sub-rectangle,
    // interpolate between texel centers so filtering cannot pull in its neighbors.
    const bool linear = sprite->sampler == SpriteSamplerMode2D::Linear;
    const float dx = linear && tile->width < page->width ? 0.5f : 0.0f;
    const float dy = linear && tile->height < page->height ? 0.5f : 0.0f;
    const float u0 = (static_cast<float>(tile->x) + dx) / pageWidth;
    const float v0 = (static_cast<float>(tile->y) + dy) / pageHeight;
    const float u1 = (static_cast<float>(tile->x + tile->width) - dx) / pageWidth;
    const float v1 = (static_cast<float>(tile->y + tile->height) - dy) / pageHeight;
    return Result<Rect2>::Success(Rect2(Vec2(u0, v0), Vec2(u1 - u0, v1 - v0)));
}

Result<void> Runtime2DApp::RegisterProjectTextureRGBA8(uint64_t assetId, uint32_t width, uint32_t height,
                                                       Span<const uint8_t> rgbaPixels, bool premultiplied) noexcept {
    if (!IsInitialized()) return MakeRuntimeError(ErrorCode::InvalidState, "Runtime2DApp not initialized", 39u);
    if (m_impl->scriptWorldCtx && m_impl->scriptWorldCtx->IsBound()) {
        return MakeRuntimeError(ErrorCode::InvalidState, "project texture change during script transaction");
    }
    const auto* page = m_impl->FindProjectAtlas(assetId);
    if (page && (width != page->width || height != page->height)) {
        return MakeRuntimeError(ErrorCode::InvalidArgument, "replacement changes project atlas dimensions");
    }

    RuntimeAssetMemoryState* memState = LookupAssetMemoryState(m_impl);
    const bool trackable = memState != nullptr && memState->assetManager && assetId != 0u && width > 0u &&
                           height > 0u && width <= asset::kDefaultMaxTextureDimension &&
                           height <= asset::kDefaultMaxTextureDimension && rgbaPixels.Data() != nullptr &&
                           rgbaPixels.Size() == static_cast<uint64_t>(width) * static_cast<uint64_t>(height) * 4u;

    bool hasStagedReload = false;
    asset::ReloadTransaction stagedReloadTx{};
    bool hasPendingLoad = false;
    asset::Subscription pendingSub{};
    asset::AssetHandle<asset::Texture> pendingHandle{};
    const size_t prevScratchCap = trackable ? memState->nrg1PackScratch.Capacity() : 0u;

    if (trackable) {
        const asset::AssetKey key{assetId, asset::AssetType::Texture, 0u};
        const auto existingTier = memState->assetManager->GetAssetResidencyTier(key);
        const bool slotKnown = existingTier.IsOk();

        const uint64_t incomingBytes = static_cast<uint64_t>(rgbaPixels.Size()) + asset::kNrg1HeaderBytes;
        const Error limitErr = CheckAssetLimitsFailClosed(*memState, incomingBytes);
        if (!limitErr.IsOk()) {
            return limitErr;
        }
        const Error budgetErr = CheckTotalBudgetFailClosed(*memState, incomingBytes);
        if (!budgetErr.IsOk()) {
            return budgetErr;
        }
        if (slotKnown && existingTier.Value() == asset::AssetResidencyTier::Pinned) {
            const Error pinnedErr = CheckPinnedReloadBudgetFailClosed(*memState, assetId, incomingBytes);
            if (!pinnedErr.IsOk()) {
                return pinnedErr;
            }
        }
        if (!PackRgba8ToNrg1(memState->nrg1PackScratch, width, height, rgbaPixels)) {
            RequestAssetTrim(rgbaPixels.Size());
            return MakeRuntimeError(ErrorCode::OutOfMemory, "project texture NRG1 staging OOM", 39u);
        }
        const Span<const uint8_t> nrg1Bytes(memState->nrg1PackScratch.Data(), memState->nrg1PackScratch.Size());
        if (slotKnown) {
            auto reloadRes = memState->assetManager->BeginAssetReload(key, nrg1Bytes);
            if (reloadRes.IsOk()) {
                stagedReloadTx = reloadRes.Value();
                hasStagedReload = true;
            } else if (reloadRes.Code() != ErrorCode::InvalidState) {
                ResetScratchIfGrown(memState->nrg1PackScratch, prevScratchCap);
                if (reloadRes.Code() == ErrorCode::OutOfMemory) {
                    RequestAssetTrim(rgbaPixels.Size());
                }
                return reloadRes.GetError();
            }
        }
        if (!hasStagedReload) {
            const asset::Content content{
                ++memState->nextAssetVersion,
                static_cast<uint32_t>(nrg1Bytes.Size()),
                Fnv1a64(nrg1Bytes.Data(), nrg1Bytes.Size()),
            };
            auto req = memState->assetManager->Load<asset::Texture>(key, content);
            if (req.IsErr()) {
                ResetScratchIfGrown(memState->nrg1PackScratch, prevScratchCap);
                if (req.Code() == ErrorCode::OutOfMemory) {
                    RequestAssetTrim(rgbaPixels.Size());
                }
                return req.GetError();
            }
            pendingHandle = req.Value().handle;
            if (req.Value().started) {
                pendingSub = req.Value().subscription;
                auto comp = memState->assetManager->Complete(pendingSub.ticket, nrg1Bytes);
                if (comp.IsErr()) {
                    ResetScratchIfGrown(memState->nrg1PackScratch, prevScratchCap);
                    if (comp.Code() == ErrorCode::OutOfMemory) {
                        RequestAssetTrim(rgbaPixels.Size());
                    }
                    return comp.GetError();
                }
                hasPendingLoad = true;
            }
        }
    }

    Result<void> result{};
    if (m_impl->livePresentation.bundle) {
        ProjectTextureTransaction tx(m_impl->renderer, *m_impl->livePresentation.bundle, m_impl->ActiveSceneWorld());
        result = tx.PrepareOverride(assetId, width, height, rgbaPixels, premultiplied);
        if (result.IsOk()) tx.Commit();
    } else {
        result = m_impl->renderer.RegisterProjectTextureRGBA8(assetId, width, height, rgbaPixels, premultiplied);
    }

    if (result.IsErr()) {
        if (hasStagedReload) {
            (void)memState->assetManager->RollbackAssetReload(stagedReloadTx);
        } else if (hasPendingLoad) {
            (void)memState->assetManager->Cancel(pendingSub);
        }
        if (trackable) {
            ResetScratchIfGrown(memState->nrg1PackScratch, prevScratchCap);
        }
        if (result.Code() == ErrorCode::OutOfMemory) RequestAssetTrim(rgbaPixels.Size());
        return result;
    }

    if (trackable) {
        if (hasStagedReload) {
            auto commitRes = memState->assetManager->CommitAssetReload(stagedReloadTx);
            if (commitRes.IsErr()) {
                (void)memState->assetManager->RollbackAssetReload(stagedReloadTx);
                ResetScratchIfGrown(memState->nrg1PackScratch, prevScratchCap);
                return commitRes.GetError();
            }
            if (commitRes.Value() > memState->nextAssetVersion) {
                memState->nextAssetVersion = commitRes.Value();
            }
            const asset::AssetHandle<asset::Texture> handle{stagedReloadTx.ticket.index,
                                                            stagedReloadTx.ticket.generation};
            auto curTier =
                memState->assetManager->GetAssetResidencyTier(asset::AssetKey{assetId, asset::AssetType::Texture, 0u});
            asset::AssetResidencyTier finalTier =
                curTier.IsOk() ? curTier.Value() : asset::AssetResidencyTier::HighPriority;
            if (memState->FindTrackedTexture(assetId) == nullptr && finalTier == asset::AssetResidencyTier::Evictable) {
                (void)memState->assetManager->SetAssetResidencyTier(handle, asset::AssetResidencyTier::HighPriority);
                finalTier = asset::AssetResidencyTier::HighPriority;
            }
            (void)UpsertTrackedTexture(*memState, assetId, handle, finalTier);
        } else {
            if (hasPendingLoad) {
                auto pub = memState->assetManager->Publish(pendingSub.ticket);
                if (pub.IsErr()) {
                    (void)memState->assetManager->Cancel(pendingSub);
                    ResetScratchIfGrown(memState->nrg1PackScratch, prevScratchCap);
                    return pub.GetError();
                }
            }
            (void)memState->assetManager->SetAssetResidencyTier(pendingHandle, asset::AssetResidencyTier::HighPriority);
            (void)UpsertTrackedTexture(*memState, assetId, pendingHandle, asset::AssetResidencyTier::HighPriority);
        }
    }

    m_impl->RefreshVfxProjectTexture(assetId);
    return result;
}

Result<void> Runtime2DApp::UnregisterProjectTexture(uint64_t assetId) noexcept {
    if (!IsInitialized()) return MakeRuntimeError(ErrorCode::InvalidState, "Runtime2DApp not initialized", 39u);
    if (m_impl->scriptWorldCtx && m_impl->scriptWorldCtx->IsBound()) {
        return MakeRuntimeError(ErrorCode::InvalidState, "project texture change during script transaction");
    }
    if (m_impl->VfxUsesProjectTexture(assetId)) {
        return MakeRuntimeError(ErrorCode::InvalidState, "project texture still in use by VFX");
    }
    Result<void> result{};
    if (m_impl->livePresentation.bundle) {
        ProjectTextureTransaction tx(m_impl->renderer, *m_impl->livePresentation.bundle, m_impl->ActiveSceneWorld());
        result = tx.PrepareRemoval(assetId);
        if (result.IsOk()) tx.Commit();
    } else {
        if (SceneUsesTexture(m_impl->ActiveSceneWorld(), assetId)) {
            return MakeRuntimeError(ErrorCode::InvalidState, "project texture still in use by scene");
        }
        result = m_impl->renderer.UnregisterProjectTexture(assetId);
    }
    // Only initial project PNGs can have an alias. A live project GUID already
    // excludes catalog ownership, and a later registration must not inherit it.
    if (result.IsOk()) {
        m_impl->ForgetVfxProjectTexture(assetId);
        if (RuntimeAssetMemoryState* memState = LookupAssetMemoryState(m_impl)) {
            if (memState->assetManager) {
                (void)memState->assetManager->SetAssetResidencyTier(
                    asset::AssetKey{assetId, asset::AssetType::Texture, 0u}, asset::AssetResidencyTier::Evictable);
            }
            for (size_t i = 0u; i < memState->trackedTextures.Size(); ++i) {
                if (memState->trackedTextures.Data()[i].assetId == assetId) {
                    if (i + 1u < memState->trackedTextures.Size()) {
                        memState->trackedTextures.Data()[i] =
                            memState->trackedTextures.Data()[memState->trackedTextures.Size() - 1u];
                    }
                    memState->trackedTextures.PopBack();
                    break;
                }
            }
        }
        auto& pages = m_impl->projectAtlases;
        for (size_t i = 0u; i < pages.Size(); ++i) {
            if (pages[i].assetId != assetId) {
                continue;
            }
            if (i + 1u < pages.Size()) {
                pages[i] = std::move(pages[pages.Size() - 1u]);
            }
            pages.PopBack();
            break;
        }
    }
    return result;
}

#if !defined(NOVA_SHIPPING) || !NOVA_SHIPPING
rhi::TextureHandle Runtime2DApp::InspectVfxOutputTexture(uint32_t emitterIndex, uint32_t outputIndex) const noexcept {
    if (!IsInitialized() || IsDeviceLost() || m_impl->vfxOutputSet.IsDeviceLost() ||
        !m_impl->vfxSystem.IsAlive(m_impl->vfxHandle)) return {};
    for (const auto& binding : m_impl->vfxOutputSet.ActiveBindings()) {
        if (binding.instanceGeneration == m_impl->vfxHandle.generation &&
            binding.emitterIndex == emitterIndex && binding.outputIndex == outputIndex) {
            return binding.config.texture;
        }
    }
    return {};
}

bool Runtime2DApp::InspectProjectTexture(uint64_t guid, uint32_t variant, ProjectTextureSnapshot& out) const noexcept {
    out = {};
    if (!IsInitialized() || !m_impl->livePresentation.bundle) return false;
    const auto& cache = m_impl->livePresentation.bundle->spriteCache;
    const auto image = ::nova::presentation::sprites::SpriteImageRef::MakeTexture(guid, variant);
    const auto resolved = cache.ResolveImageRef(image);
    if (!resolved.IsReady()) return false;
    const auto& source = resolved.source;
    out = {source.texture, source.assetVersion, source.deviceEpoch, source.sourceWidth, source.sourceHeight,
           source.premultiplied};
    return true;
}
#endif

// ============================================================================
// Wave 10 C02/C12 Internal Lifecycle Hooks & Public Facade Helpers
// ============================================================================

namespace internal {

void DestroyRuntimeAssetMemoryState(Runtime2DAppImpl& impl) noexcept;
void ReleaseRuntimeDomainHookSlot(const void* implRaw) noexcept;

Result<void> CreateRuntimeAssetMemoryState(Runtime2DAppImpl& impl) noexcept {
    DestroyRuntimeAssetMemoryState(impl);
    if (!impl.domainsReady) {
        return MakeRuntimeError(ErrorCode::InvalidState, "memory domains unavailable", 41u);
    }

    DomainHookSlot* hookSlot = AcquireDomainHookSlot(&impl);
    if (hookSlot == nullptr) {
        return MakeRuntimeError(ErrorCode::OutOfCapacity, "Runtime2D domain hook table full", 41u);
    }

    AllocatorContext baseRuntimeAlloc = impl.runtimeDomainAlloc.Context();
    void* raw = baseRuntimeAlloc.AllocateRaw(sizeof(RuntimeAssetMemoryState), alignof(RuntimeAssetMemoryState));
    if (raw == nullptr) {
        ReleaseRuntimeDomainHookSlot(&impl);
        return MakeRuntimeError(ErrorCode::OutOfMemory, "RuntimeAssetMemoryState alloc failed", 41u);
    }

    auto* state = new (raw) RuntimeAssetMemoryState(impl, impl.renderDomainAlloc.Context());
    state->hookSlot = hookSlot;

    // Register the exact 5 Runtime2D domains matching impl.memLedger IDs (0..4).
    const MemoryDomainId dRoot = state->residencyReport.RegisterDomain("runtime2d_root");
    const MemoryDomainId dRuntime = state->residencyReport.RegisterDomain("runtime2d", dRoot);
    const MemoryDomainId dRender = state->residencyReport.RegisterDomain("render2d", dRoot);
    const MemoryDomainId dUi = state->residencyReport.RegisterDomain("ui2d", dRoot);
    const MemoryDomainId dJobs = state->residencyReport.RegisterDomain("jobs2d", dRoot);
    if (dRoot != impl.domRoot || dRuntime != impl.domRuntime || dRender != impl.domRender ||
        dUi != impl.domUi || dJobs != impl.domJobs) {
        state->~RuntimeAssetMemoryState();
        (void)baseRuntimeAlloc.DeallocateRaw(state, sizeof(RuntimeAssetMemoryState), alignof(RuntimeAssetMemoryState));
        ReleaseRuntimeDomainHookSlot(&impl);
        return MakeRuntimeError(ErrorCode::InternalError, "residency domain layout mismatch", 41u);
    }

    // Bind histogram-recording domain allocators onto impl so every subsequent subsystem allocation
    // updates both memSession/memLedger and the 8-bucket AllocationSizeHistogram.
    hookSlot->runtimeAlloc.Bind(&impl.memSession, impl.domRuntime, &Runtime2DAppImpl::SampleClockStatic, &impl,
                                &state->residencyReport, &state->reportLock);
    hookSlot->renderAlloc.Bind(&impl.memSession, impl.domRender, &Runtime2DAppImpl::SampleClockStatic, &impl,
                               &state->residencyReport, &state->reportLock);
    hookSlot->uiAlloc.Bind(&impl.memSession, impl.domUi, &Runtime2DAppImpl::SampleClockStatic, &impl,
                           &state->residencyReport, &state->reportLock);
    hookSlot->jobsAlloc.Bind(&impl.memSession, impl.domJobs, &Runtime2DAppImpl::SampleClockStatic, &impl,
                             &state->residencyReport, &state->reportLock);

    impl.allocator = hookSlot->runtimeAlloc.Context();
    impl.renderAllocator = hookSlot->renderAlloc.Context();
    impl.uiAllocator = hookSlot->uiAlloc.Context();
    impl.jobsAllocator = hookSlot->jobsAlloc.Context();

    // Rebind internal arrays to the tracked histogram render allocator.
    state->nrg1PackScratch = Array<uint8_t>(impl.renderAllocator);
    state->trackedTextures = Array<TrackedProjectTextureAsset>(impl.renderAllocator);
    state->stagedReloads = Array<StagedProjectTextureReload>(impl.renderAllocator);

    asset::Limits limits{};
    limits.maxBytes = asset::kDefaultMaxAssetBytes;
    limits.pendingBytes = asset::kDefaultPendingBytes;
    limits.maxDimension = asset::kDefaultMaxTextureDimension;
    limits.totalBudgetBytes = kDefaultAssetTotalBudgetBytes;
    limits.maxPinnedBytes = kDefaultAssetMaxPinnedBytes;
    const asset::Domain assetDomain{
        impl.runtimeSessionId != 0u ? impl.runtimeSessionId : 1u,
        1u,
        impl.activeWorldKey != 0u ? impl.activeWorldKey : 1u,
    };
    state->assetManager = MakeUnique<asset::AssetManager>(impl.renderAllocator, impl.renderAllocator, assetDomain,
                                                          asset::ReadSource{}, limits);
    if (!state->assetManager || !state->assetManager->IsValid()) {
        hookSlot->runtimeAlloc.DetachReport();
        hookSlot->renderAlloc.DetachReport();
        hookSlot->uiAlloc.DetachReport();
        hookSlot->jobsAlloc.DetachReport();
        state->~RuntimeAssetMemoryState();
        (void)baseRuntimeAlloc.DeallocateRaw(state, sizeof(RuntimeAssetMemoryState), alignof(RuntimeAssetMemoryState));
        return MakeRuntimeError(ErrorCode::OutOfMemory, "Runtime2D AssetManager alloc failed", 41u);
    }

    state->trimCoordinator.AttachResidencyReport(&state->residencyReport);
    state->scratchPoolHandle = state->trimCoordinator.RegisterPool(&state->scratchPool, kTrimPriorityCritical, false);
    state->assetCachePoolHandle = state->trimCoordinator.RegisterPool(&state->assetCachePool, kTrimPriorityHigh, false);
    state->rendererSpritePoolHandle =
        state->trimCoordinator.RegisterPool(&state->rendererSpritePool, kTrimPriorityNormal, false);
    state->coreUiFontPinnedPoolHandle =
        state->trimCoordinator.RegisterPool(&state->coreUiFontPinnedPool, kTrimPriorityLow, true);

    bool registered = false;
    {
        AssetMemSpinGuard guard(g_assetMemoryRegistryLock);
        for (size_t i = 0u; i < kMaxRuntimeAssetMemorySlots; ++i) {
            if (g_runtimeAssetMemorySlots[i].impl == nullptr) {
                g_runtimeAssetMemorySlots[i].impl = &impl;
                g_runtimeAssetMemorySlots[i].rendererKey = &impl.renderer;
                g_runtimeAssetMemorySlots[i].state = state;
                registered = true;
                break;
            }
        }
    }
    if (!registered) {
        (void)state->trimCoordinator.UnregisterPool(state->coreUiFontPinnedPoolHandle);
        (void)state->trimCoordinator.UnregisterPool(state->rendererSpritePoolHandle);
        (void)state->trimCoordinator.UnregisterPool(state->assetCachePoolHandle);
        (void)state->trimCoordinator.UnregisterPool(state->scratchPoolHandle);
        state->trimCoordinator.AttachResidencyReport(nullptr);
        state->assetManager.Reset();
        hookSlot->runtimeAlloc.DetachReport();
        hookSlot->renderAlloc.DetachReport();
        hookSlot->uiAlloc.DetachReport();
        hookSlot->jobsAlloc.DetachReport();
        state->~RuntimeAssetMemoryState();
        (void)baseRuntimeAlloc.DeallocateRaw(state, sizeof(RuntimeAssetMemoryState), alignof(RuntimeAssetMemoryState));
        return MakeRuntimeError(ErrorCode::OutOfCapacity, "Runtime2D asset memory registry full", 41u);
    }
    return Result<void>::Success();
}

void DestroyRuntimeAssetMemoryState(Runtime2DAppImpl& impl) noexcept {
    RuntimeAssetMemoryState* state = nullptr;
    {
        AssetMemSpinGuard guard(g_assetMemoryRegistryLock);
        for (size_t i = 0u; i < kMaxRuntimeAssetMemorySlots; ++i) {
            if (g_runtimeAssetMemorySlots[i].impl == &impl) {
                state = g_runtimeAssetMemorySlots[i].state;
                g_runtimeAssetMemorySlots[i].impl = nullptr;
                g_runtimeAssetMemorySlots[i].rendererKey = nullptr;
                g_runtimeAssetMemorySlots[i].state = nullptr;
                break;
            }
        }
    }
    if (state == nullptr) {
        return;
    }

    // Abort any uncommitted staged texture reloads and balance coordinator in-flight counts.
    for (size_t i = 0u; i < state->stagedReloads.Size(); ++i) {
        auto& entry = state->stagedReloads.Data()[i];
        if (entry.active) {
            if (state->assetManager) {
                (void)state->assetManager->RollbackAssetReload(entry.tx);
            }
            entry.rgbaPixels.Reset();
            entry.active = false;
            if (state->inFlightReloadCount > 0u) {
                --state->inFlightReloadCount;
                (void)state->trimCoordinator.EndPoolInFlight(state->assetCachePoolHandle);
            }
        }
    }
    while (state->inFlightReloadCount > 0u) {
        --state->inFlightReloadCount;
        (void)state->trimCoordinator.EndPoolInFlight(state->assetCachePoolHandle);
    }

    if (state->coreUiFontPinnedPoolHandle.IsValid()) {
        (void)state->trimCoordinator.UnregisterPool(state->coreUiFontPinnedPoolHandle);
    }
    if (state->rendererSpritePoolHandle.IsValid()) {
        (void)state->trimCoordinator.UnregisterPool(state->rendererSpritePoolHandle);
    }
    if (state->assetCachePoolHandle.IsValid()) {
        (void)state->trimCoordinator.UnregisterPool(state->assetCachePoolHandle);
    }
    if (state->scratchPoolHandle.IsValid()) {
        (void)state->trimCoordinator.UnregisterPool(state->scratchPoolHandle);
    }
    state->trimCoordinator.AttachResidencyReport(nullptr);

    // Detach report pointers before releasing internal storage so any late destructors in
    // ~Runtime2DAppImpl safely forward only to impl.memSession.
    if (state->hookSlot != nullptr) {
        state->hookSlot->runtimeAlloc.DetachReport();
        state->hookSlot->renderAlloc.DetachReport();
        state->hookSlot->uiAlloc.DetachReport();
        state->hookSlot->jobsAlloc.DetachReport();
    }

    state->stagedReloads.Reset();
    state->trackedTextures.Reset();
    state->nrg1PackScratch.Reset();
    state->assetManager.Reset();

    impl.allocator = impl.runtimeDomainAlloc.Context();
    impl.renderAllocator = impl.renderDomainAlloc.Context();
    impl.uiAllocator = impl.uiDomainAlloc.Context();
    impl.jobsAllocator = impl.jobsDomainAlloc.Context();

    AllocatorContext baseRuntimeAlloc = impl.runtimeDomainAlloc.Context();
    state->~RuntimeAssetMemoryState();
    (void)baseRuntimeAlloc.DeallocateRaw(state, sizeof(RuntimeAssetMemoryState), alignof(RuntimeAssetMemoryState));
}

void ReleaseRuntimeDomainHookSlot(const void* implRaw) noexcept {
    if (implRaw == nullptr) {
        return;
    }
    AssetMemSpinGuard guard(g_assetMemoryRegistryLock);
    for (size_t i = 0u; i < kMaxRuntimeAssetMemorySlots; ++i) {
        if (g_domainHookSlots[i].inUse && g_domainHookSlots[i].owner == implRaw) {
            g_domainHookSlots[i].runtimeAlloc.Reset();
            g_domainHookSlots[i].renderAlloc.Reset();
            g_domainHookSlots[i].uiAlloc.Reset();
            g_domainHookSlots[i].jobsAlloc.Reset();
            g_domainHookSlots[i].owner = nullptr;
            g_domainHookSlots[i].inUse = false;
            break;
        }
    }
}

Result<void> TrackRuntimeCoreUiAsset(Runtime2DAppImpl& impl, uint64_t guid, asset::AssetType type,
                                     Span<const uint8_t> bytes, asset::AssetResidencyTier tier) noexcept {
    RuntimeAssetMemoryState* state = LookupAssetMemoryState(&impl);
    if (state == nullptr || !state->assetManager || guid == 0u || bytes.Data() == nullptr || bytes.IsEmpty()) {
        return Result<void>::Success();
    }
    if (!asset::DefaultValidateContent(type, bytes, 4096u)) {
        return Result<void>::Success();
    }
    const asset::AssetKey key{guid, type, 0u};
    if (state->assetManager->GetAssetResidencyTier(key).IsOk()) {
        auto reload = state->assetManager->BeginAssetReload(key, bytes);
        if (reload.IsErr()) {
            return reload.GetError();
        }
        auto committed = state->assetManager->CommitAssetReload(reload.Value());
        if (committed.IsErr()) {
            (void)state->assetManager->RollbackAssetReload(reload.Value());
            return committed.GetError();
        }
        return state->assetManager->SetAssetResidencyTier(key, tier);
    }
    return PublishTypedAssetWithTier(*state, key, bytes, tier);
}

Result<void> TrackRuntimeInitialProjectTexture(Runtime2DAppImpl& impl, uint64_t assetId, uint32_t width,
                                               uint32_t height, Span<const uint8_t> rgbaPixels) noexcept {
    RuntimeAssetMemoryState* state = LookupAssetMemoryState(&impl);
    if (state == nullptr || !state->assetManager) {
        return Result<void>::Success();
    }
    if (assetId == 0u || width == 0u || height == 0u || width > asset::kDefaultMaxTextureDimension ||
        height > asset::kDefaultMaxTextureDimension || rgbaPixels.Data() == nullptr ||
        rgbaPixels.Size() != static_cast<uint64_t>(width) * static_cast<uint64_t>(height) * 4u) {
        return MakeRuntimeError(ErrorCode::InvalidArgument, "invalid initial project texture RGBA8 payload", 41u);
    }
    const uint64_t incomingBytes = static_cast<uint64_t>(rgbaPixels.Size()) + asset::kNrg1HeaderBytes;
    const Error limitErr = CheckAssetLimitsFailClosed(*state, incomingBytes);
    if (!limitErr.IsOk()) {
        return limitErr;
    }
    const Error budgetErr = CheckTotalBudgetFailClosed(*state, incomingBytes);
    if (!budgetErr.IsOk()) {
        return budgetErr;
    }
    const size_t prevScratchCap = state->nrg1PackScratch.Capacity();
    if (!PackRgba8ToNrg1(state->nrg1PackScratch, width, height, rgbaPixels)) {
        return MakeRuntimeError(ErrorCode::OutOfMemory, "initial project texture NRG1 staging OOM", 41u);
    }
    const Span<const uint8_t> nrg1Bytes(state->nrg1PackScratch.Data(), state->nrg1PackScratch.Size());
    asset::AssetHandle<asset::Texture> handle{};
    Result<void> pub = PublishTypedAssetWithTier(*state, asset::AssetKey{assetId, asset::AssetType::Texture, 0u},
                                                 nrg1Bytes, asset::AssetResidencyTier::HighPriority, &handle);
    if (pub.IsErr()) {
        ResetScratchIfGrown(state->nrg1PackScratch, prevScratchCap);
        return pub;
    }
    Result<void> upserted = UpsertTrackedTexture(*state, assetId, handle, asset::AssetResidencyTier::HighPriority);
    if (upserted.IsErr()) {
        ResetScratchIfGrown(state->nrg1PackScratch, prevScratchCap);
    }
    return upserted;
}

} // namespace internal

MemoryTrimResult TrimRuntime2DHostMemory(Runtime2DApp& app, uint64_t targetBytes) noexcept {
    RuntimeAssetMemoryState* state = LookupAssetMemoryStateByApp(app);
    if (state == nullptr) {
        return MemoryTrimResult{};
    }
    const MemoryTrimResult result = state->trimCoordinator.TrimReclaimableMemory(targetBytes);
    (void)app.DrainRetainedMemory();
    return result;
}

asset::AssetManager::ResidencyBreakdown QueryRuntime2DAssetResidencyBreakdown(const Runtime2DApp& app) noexcept {
    RuntimeAssetMemoryState* state = LookupAssetMemoryStateByApp(app);
    if (state == nullptr || !state->assetManager) {
        return asset::AssetManager::ResidencyBreakdown{};
    }
    return state->assetManager->QueryResidencyBreakdown();
}

bool QueryRuntime2DMemoryResidencyReport(const Runtime2DApp& app, MemoryDomainResidencyReport& outReport) noexcept {
    RuntimeAssetMemoryState* state = LookupAssetMemoryStateByApp(app);
    if (state == nullptr) {
        outReport.Reset();
        return false;
    }
    {
        AssetMemSpinGuard guard(state->reportLock);
        outReport = state->residencyReport;
    }
    TrackedMemorySnapshot snap{};
    if (app.CopyMemorySnapshot(snap)) {
        const size_t count = outReport.DomainCount() < snap.domainCount ? outReport.DomainCount() : snap.domainCount;
        for (size_t i = 0u; i < count; ++i) {
            const MemoryDomainId id = static_cast<MemoryDomainId>(i);
            if (!snap.DomainTrusted(id)) {
                (void)outReport.MarkDomainUntrusted(id);
            }
        }
    }
    return true;
}

Result<void> ConfigureRuntime2DAssetBudget(Runtime2DApp& app, uint64_t totalBudgetBytes,
                                           uint64_t maxPinnedBytes) noexcept {
    RuntimeAssetMemoryState* state = LookupAssetMemoryStateByApp(app);
    if (state == nullptr || !state->assetManager) {
        return MakeRuntimeError(ErrorCode::InvalidState, "Runtime2DApp not initialized", 41u);
    }
    return state->assetManager->ConfigureBudgets(totalBudgetBytes, maxPinnedBytes);
}

Result<void> SetRuntime2DProjectTextureResidencyTier(Runtime2DApp& app, uint64_t assetId,
                                                     asset::AssetResidencyTier tier) noexcept {
    RuntimeAssetMemoryState* state = LookupAssetMemoryStateByApp(app);
    if (state == nullptr || !state->assetManager) {
        return MakeRuntimeError(ErrorCode::InvalidState, "Runtime2DApp not initialized", 41u);
    }
    const asset::AssetKey key{assetId, asset::AssetType::Texture, 0u};
    const auto currentTier = state->assetManager->GetAssetResidencyTier(key);
    if (currentTier.IsErr()) {
        return currentTier.GetError();
    }
    if (tier == asset::AssetResidencyTier::Pinned && currentTier.Value() != asset::AssetResidencyTier::Pinned) {
        const auto* tracked = state->FindTrackedTexture(assetId);
        uint64_t slotBytes = 0u;
        if (tracked != nullptr) {
            auto lease = state->assetManager->Acquire(tracked->handle);
            if (lease.IsOk()) {
                slotBytes = static_cast<uint64_t>(lease.Value().Bytes().Size());
            }
        }
        const Error pinErr = CheckPinnedBudgetFailClosed(*state, slotBytes);
        if (!pinErr.IsOk()) {
            return pinErr;
        }
    }
    Result<void> r = state->assetManager->SetAssetResidencyTier(key, tier);
    if (r.IsOk()) {
        if (auto* tracked = state->FindTrackedTexture(assetId)) {
            tracked->tier = tier;
        }
    }
    return r;
}

Result<asset::AssetResidencyTier> GetRuntime2DProjectTextureResidencyTier(const Runtime2DApp& app,
                                                                          uint64_t assetId) noexcept {
    RuntimeAssetMemoryState* state = LookupAssetMemoryStateByApp(app);
    if (state == nullptr || !state->assetManager) {
        return MakeRuntimeError(ErrorCode::InvalidState, "Runtime2DApp not initialized", 41u);
    }
    return state->assetManager->GetAssetResidencyTier(asset::AssetKey{assetId, asset::AssetType::Texture, 0u});
}

Result<asset::ReadLease> AcquireRuntime2DProjectTextureLease(Runtime2DApp& app, uint64_t assetId) noexcept {
    RuntimeAssetMemoryState* state = LookupAssetMemoryStateByApp(app);
    if (state == nullptr || !state->assetManager) {
        return MakeRuntimeError(ErrorCode::InvalidState, "Runtime2DApp not initialized", 41u);
    }
    const auto* tracked = state->FindTrackedTexture(assetId);
    if (tracked == nullptr || !tracked->handle.IsValid()) {
        return MakeRuntimeError(ErrorCode::NotFound, "project texture asset not tracked", 41u);
    }
    return state->assetManager->Acquire(tracked->handle);
}

Result<asset::ReloadTransaction> BeginRuntime2DProjectTextureReload(Runtime2DApp& app, uint64_t assetId,
                                                                    uint32_t width, uint32_t height,
                                                                    Span<const uint8_t> rgbaPixels,
                                                                    bool premultiplied) noexcept {
    RuntimeAssetMemoryState* state = LookupAssetMemoryStateByApp(app);
    if (state == nullptr || !state->assetManager) {
        return MakeRuntimeError(ErrorCode::InvalidState, "Runtime2DApp not initialized", 41u);
    }
    Runtime2DAppImpl& impl = state->owner;
    if (impl.scriptWorldCtx && impl.scriptWorldCtx->IsBound()) {
        return MakeRuntimeError(ErrorCode::InvalidState, "project texture reload during script transaction", 41u);
    }
    const auto* page = impl.FindProjectAtlas(assetId);
    if (page && (width != page->width || height != page->height)) {
        return MakeRuntimeError(ErrorCode::InvalidArgument, "reload changes project atlas dimensions", 41u);
    }
    if (assetId == 0u || width == 0u || height == 0u || width > asset::kDefaultMaxTextureDimension ||
        height > asset::kDefaultMaxTextureDimension || rgbaPixels.Data() == nullptr ||
        rgbaPixels.Size() != static_cast<uint64_t>(width) * static_cast<uint64_t>(height) * 4u) {
        return MakeRuntimeError(ErrorCode::InvalidArgument, "invalid reload texture RGBA8 payload", 41u);
    }

    const asset::AssetKey key{assetId, asset::AssetType::Texture, 0u};
    const auto curTier = state->assetManager->GetAssetResidencyTier(key);
    if (curTier.IsErr()) {
        return curTier.GetError();
    }

    const uint64_t incomingBytes = static_cast<uint64_t>(rgbaPixels.Size()) + asset::kNrg1HeaderBytes;
    const Error limitErr = CheckAssetLimitsFailClosed(*state, incomingBytes);
    if (!limitErr.IsOk()) {
        return limitErr;
    }
    const Error totalBudgetErr = CheckTotalBudgetFailClosed(*state, incomingBytes);
    if (!totalBudgetErr.IsOk()) {
        return totalBudgetErr;
    }
    if (curTier.Value() == asset::AssetResidencyTier::Pinned) {
        const Error pinnedErr = CheckPinnedReloadBudgetFailClosed(*state, assetId, incomingBytes);
        if (!pinnedErr.IsOk()) {
            return pinnedErr;
        }
    }

    const size_t prevScratchCap = state->nrg1PackScratch.Capacity();
    if (!PackRgba8ToNrg1(state->nrg1PackScratch, width, height, rgbaPixels)) {
        return MakeRuntimeError(ErrorCode::OutOfMemory, "reload NRG1 staging OOM", 41u);
    }
    const Span<const uint8_t> nrg1Bytes(state->nrg1PackScratch.Data(), state->nrg1PackScratch.Size());

    // Reserve staged record slot BEFORE mutating AssetManager so capacity errors fail closed.
    StagedProjectTextureReload* slot = nullptr;
    for (size_t i = 0u; i < state->stagedReloads.Size(); ++i) {
        if (!state->stagedReloads.Data()[i].active) {
            slot = &state->stagedReloads.Data()[i];
            break;
        }
    }
    if (slot == nullptr) {
        if (state->stagedReloads.Size() >= RuntimeAssetMemoryState::kMaxStagedReloads) {
            ResetScratchIfGrown(state->nrg1PackScratch, prevScratchCap);
            return MakeRuntimeError(ErrorCode::OutOfCapacity, "too many concurrent staged texture reloads", 41u);
        }
        if (state->stagedReloads.Size() == state->stagedReloads.Capacity()) {
            const size_t nextCap = state->stagedReloads.Capacity() > 0u ? state->stagedReloads.Capacity() * 2u : 4u;
            if (!state->stagedReloads.Reserve(nextCap)) {
                ResetScratchIfGrown(state->nrg1PackScratch, prevScratchCap);
                return MakeRuntimeError(ErrorCode::OutOfMemory, "staged reload table reserve failed", 41u);
            }
        }
        if (!state->stagedReloads.TryEmplaceBack(impl.renderAllocator)) {
            ResetScratchIfGrown(state->nrg1PackScratch, prevScratchCap);
            return MakeRuntimeError(ErrorCode::OutOfMemory, "staged reload table emplace failed", 41u);
        }
        slot = &state->stagedReloads.Data()[state->stagedReloads.Size() - 1u];
    }

    slot->rgbaPixels.Clear();
    if (!slot->rgbaPixels.Reserve(rgbaPixels.Size())) {
        ResetScratchIfGrown(state->nrg1PackScratch, prevScratchCap);
        return MakeRuntimeError(ErrorCode::OutOfMemory, "staged reload pixel copy OOM", 41u);
    }
    for (size_t i = 0u; i < rgbaPixels.Size(); ++i) {
        if (!slot->rgbaPixels.TryPushBack(rgbaPixels.Data()[i])) {
            slot->rgbaPixels.Reset();
            ResetScratchIfGrown(state->nrg1PackScratch, prevScratchCap);
            return MakeRuntimeError(ErrorCode::OutOfMemory, "staged reload pixel copy OOM", 41u);
        }
    }

    auto reloadRes = state->assetManager->BeginAssetReload(key, nrg1Bytes);
    if (reloadRes.IsErr()) {
        slot->rgbaPixels.Reset();
        ResetScratchIfGrown(state->nrg1PackScratch, prevScratchCap);
        return reloadRes.GetError();
    }

    slot->active = true;
    slot->assetId = assetId;
    slot->width = width;
    slot->height = height;
    slot->premultiplied = premultiplied;
    slot->tx = reloadRes.Value();

    ++state->inFlightReloadCount;
    (void)state->trimCoordinator.BeginPoolInFlight(state->assetCachePoolHandle);
    return reloadRes;
}

Result<asset::AssetVersion> CommitRuntime2DProjectTextureReload(Runtime2DApp& app,
                                                                const asset::ReloadTransaction& tx) noexcept {
    RuntimeAssetMemoryState* state = LookupAssetMemoryStateByApp(app);
    if (state == nullptr || !state->assetManager) {
        return MakeRuntimeError(ErrorCode::InvalidState, "Runtime2DApp not initialized", 41u);
    }
    StagedProjectTextureReload* slot = state->FindStagedReload(tx);
    if (slot == nullptr) {
        return MakeRuntimeError(ErrorCode::StaleLease, "unknown or already completed reload transaction", 41u);
    }
    Runtime2DAppImpl& impl = state->owner;
    if (impl.scriptWorldCtx && impl.scriptWorldCtx->IsBound()) {
        return MakeRuntimeError(ErrorCode::InvalidState, "project texture commit during script transaction", 41u);
    }

    const uint64_t assetId = slot->assetId;
    Result<void> gpuRes{};
    if (impl.livePresentation.bundle) {
        ProjectTextureTransaction ptx(impl.renderer, *impl.livePresentation.bundle, impl.ActiveSceneWorld());
        gpuRes = ptx.PrepareOverride(assetId, slot->width, slot->height, slot->rgbaPixels.AsSpan(),
                                     slot->premultiplied);
        if (gpuRes.IsOk()) {
            ptx.Commit();
        }
    } else {
        gpuRes = impl.renderer.RegisterProjectTextureRGBA8(assetId, slot->width, slot->height,
                                                           slot->rgbaPixels.AsSpan(), slot->premultiplied);
    }

    auto finishInFlight = [&]() noexcept {
        slot->rgbaPixels.Reset();
        slot->active = false;
        slot->tx = {};
        if (state->inFlightReloadCount > 0u) {
            --state->inFlightReloadCount;
            (void)state->trimCoordinator.EndPoolInFlight(state->assetCachePoolHandle);
        }
    };

    if (gpuRes.IsErr()) {
        (void)state->assetManager->RollbackAssetReload(tx);
        finishInFlight();
        if (gpuRes.Code() == ErrorCode::OutOfMemory) {
            app.RequestAssetTrim(static_cast<uint64_t>(tx.stagedBytes));
        }
        return gpuRes.GetError();
    }

    auto committed = state->assetManager->CommitAssetReload(tx);
    finishInFlight();
    if (committed.IsErr()) {
        return committed;
    }
    if (committed.Value() > state->nextAssetVersion) {
        state->nextAssetVersion = committed.Value();
    }
    impl.RefreshVfxProjectTexture(assetId);
    return committed;
}

Result<void> RollbackRuntime2DProjectTextureReload(Runtime2DApp& app, const asset::ReloadTransaction& tx) noexcept {
    RuntimeAssetMemoryState* state = LookupAssetMemoryStateByApp(app);
    if (state == nullptr || !state->assetManager) {
        return MakeRuntimeError(ErrorCode::InvalidState, "Runtime2DApp not initialized", 41u);
    }
    StagedProjectTextureReload* slot = state->FindStagedReload(tx);
    if (slot == nullptr) {
        return MakeRuntimeError(ErrorCode::StaleLease, "unknown or already completed reload transaction", 41u);
    }
    Result<void> rb = state->assetManager->RollbackAssetReload(tx);
    slot->rgbaPixels.Reset();
    slot->active = false;
    slot->tx = {};
    if (state->inFlightReloadCount > 0u) {
        --state->inFlightReloadCount;
        (void)state->trimCoordinator.EndPoolInFlight(state->assetCachePoolHandle);
    }
    return rb;
}

#if !defined(NOVA_SHIPPING) || !NOVA_SHIPPING
Result<void> RegisterRuntime2DCacheAsset(Runtime2DApp& app, asset::AssetKey key, Span<const uint8_t> payloadBytes,
                                         asset::AssetResidencyTier tier) noexcept {
    RuntimeAssetMemoryState* state = LookupAssetMemoryStateByApp(app);
    if (state == nullptr || !state->assetManager) {
        return MakeRuntimeError(ErrorCode::InvalidState, "Runtime2DApp not initialized", 41u);
    }
    asset::AssetHandle<asset::Texture> texHandle{};
    Result<void> r = PublishTypedAssetWithTier(*state, key, payloadBytes, tier,
                                               key.type == asset::AssetType::Texture ? &texHandle : nullptr);
    if (r.IsOk() && key.type == asset::AssetType::Texture && texHandle.IsValid()) {
        (void)UpsertTrackedTexture(*state, key.guid, texHandle, tier);
    }
    return r;
}

Result<void> SetRuntime2DAssetPoolPinned(Runtime2DApp& app, bool pinned) noexcept {
    RuntimeAssetMemoryState* state = LookupAssetMemoryStateByApp(app);
    if (state == nullptr || !state->assetCachePoolHandle.IsValid()) {
        return MakeRuntimeError(ErrorCode::InvalidState, "Runtime2DApp not initialized", 41u);
    }
    if (!state->trimCoordinator.SetPoolPinned(state->assetCachePoolHandle, pinned)) {
        return MakeRuntimeError(ErrorCode::InvalidState, "failed to update asset pool pin state", 41u);
    }
    return Result<void>::Success();
}
#endif

} // namespace nova::runtime2d

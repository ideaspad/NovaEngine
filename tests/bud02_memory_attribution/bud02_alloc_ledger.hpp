#pragma once

#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "accounting/domain_bound_allocator.hpp"
#include "accounting/memory_accounting.hpp"
#include "device/device_base.hpp"
#include "foundation.hpp"
#include "memory_pressure.hpp"
#include "resources/format.hpp"

namespace nova::bud02 {

// Independent shadow oracle verifying same-instant simultaneous peaks across
// Asset child domains (BundleA + BundleB + Staging) and full managed CPU.
struct SimultaneousPeakOracle {
    MemoryDomainId domainA = kInvalidMemoryDomain;
    MemoryDomainId domainB = kInvalidMemoryDomain;
    MemoryDomainId domainStaging = kInvalidMemoryDomain;

    uint64_t liveTotal = 0;
    uint64_t peakTotal = 0;

    uint64_t liveA = 0;
    uint64_t liveB = 0;
    uint64_t liveStaging = 0;

    uint64_t peakA = 0;
    uint64_t peakB = 0;
    uint64_t peakStaging = 0;

    uint64_t peakAssetSimultaneous = 0;
    uint64_t aAtSimultaneousPeak = 0;
    uint64_t bAtSimultaneousPeak = 0;
    uint64_t stagingAtSimultaneousPeak = 0;
    uint64_t eventIndex = 0;
    uint64_t peakEventIndex = 0;

    void Configure(MemoryDomainId a, MemoryDomainId b, MemoryDomainId staging) noexcept {
        domainA = a;
        domainB = b;
        domainStaging = staging;
        liveTotal = peakTotal = 0;
        liveA = liveB = liveStaging = 0;
        peakA = peakB = peakStaging = 0;
        peakAssetSimultaneous = 0;
        aAtSimultaneousPeak = bAtSimultaneousPeak = stagingAtSimultaneousPeak = 0;
        eventIndex = peakEventIndex = 0;
    }

    void OnAlloc(MemoryDomainId domain, uint64_t reservedBytes) noexcept {
        ++eventIndex;
        liveTotal += reservedBytes;
        if (liveTotal > peakTotal) {
            peakTotal = liveTotal;
        }
        if (domain == domainA) {
            liveA += reservedBytes;
            if (liveA > peakA) {
                peakA = liveA;
            }
        } else if (domain == domainB) {
            liveB += reservedBytes;
            if (liveB > peakB) {
                peakB = liveB;
            }
        } else if (domain == domainStaging) {
            liveStaging += reservedBytes;
            if (liveStaging > peakStaging) {
                peakStaging = liveStaging;
            }
        } else {
            return;
        }
        const uint64_t simultaneous = liveA + liveB + liveStaging;
        if (simultaneous > peakAssetSimultaneous) {
            peakAssetSimultaneous = simultaneous;
            aAtSimultaneousPeak = liveA;
            bAtSimultaneousPeak = liveB;
            stagingAtSimultaneousPeak = liveStaging;
            peakEventIndex = eventIndex;
        }
    }

    void OnFree(MemoryDomainId domain, uint64_t reservedBytes) noexcept {
        ++eventIndex;
        liveTotal = (liveTotal >= reservedBytes) ? (liveTotal - reservedBytes) : 0;
        if (domain == domainA) {
            liveA = (liveA >= reservedBytes) ? (liveA - reservedBytes) : 0;
        } else if (domain == domainB) {
            liveB = (liveB >= reservedBytes) ? (liveB - reservedBytes) : 0;
        } else if (domain == domainStaging) {
            liveStaging = (liveStaging >= reservedBytes) ? (liveStaging - reservedBytes) : 0;
        }
    }
};

// Domain-tagged, budget-enforcing, zero-STL allocator wired directly into
// nova::MemoryAccounting and nova::diag::MemoryTagRegistry.
class ScopedDomainBudgetAllocator final : public IAllocator {
public:
    ScopedDomainBudgetAllocator(MemoryAccounting& accounting, diag::MemoryTagRegistry& tagRegistry,
                                MemoryDomainId defaultDomain) noexcept
        : m_instanceId(NextAllocatorInstanceId()),
          m_accounting(accounting),
          m_tagRegistry(tagRegistry),
          m_activeDomain(defaultDomain) {
        for (size_t i = 0; i < MemoryAccounting::kMaxDomains; ++i) {
            m_domainTags[i] = diag::MemoryTag::Core;
        }
    }

    ~ScopedDomainBudgetAllocator() override = default;
    ScopedDomainBudgetAllocator(const ScopedDomainBudgetAllocator&) = delete;
    ScopedDomainBudgetAllocator& operator=(const ScopedDomainBudgetAllocator&) = delete;

    [[nodiscard]] uint64_t InstanceId() const noexcept override { return m_instanceId; }
    [[nodiscard]] AllocatorContext Context() noexcept { return MakeAllocatorContext(*this); }

    void BindDomainTag(MemoryDomainId domain, diag::MemoryTag tag) noexcept {
        if (domain < MemoryAccounting::kMaxDomains) {
            m_domainTags[domain] = tag;
        }
    }

    void SetActiveDomain(MemoryDomainId domain) noexcept { m_activeDomain = domain; }
    [[nodiscard]] MemoryDomainId ActiveDomain() const noexcept { return m_activeDomain; }
    void AttachOracle(SimultaneousPeakOracle* oracle) noexcept { m_oracle = oracle; }

    void SetDomainBudget(MemoryDomainId watchedDomain, uint64_t maxReservedBytes) noexcept {
        m_budgetEnabled = true;
        m_budgetDomain = watchedDomain;
        m_budgetBytes = maxReservedBytes;
    }

    void ClearBudget() noexcept {
        m_budgetEnabled = false;
        m_budgetDomain = kInvalidMemoryDomain;
        m_budgetBytes = UINT64_MAX;
    }

    [[nodiscard]] bool IsDescendantOrSame(MemoryDomainId leaf, MemoryDomainId ancestor) const noexcept {
        if (ancestor == kInvalidMemoryDomain) {
            return false;
        }
        for (MemoryDomainId cursor = leaf; cursor != kInvalidMemoryDomain; cursor = m_accounting.ParentOf(cursor)) {
            if (cursor == ancestor) {
                return true;
            }
        }
        return false;
    }

    [[nodiscard]] void* AllocateInDomain(MemoryDomainId domain, size_t sizeBytes, size_t alignment) noexcept {
        if (m_instanceId == 0 || domain >= m_accounting.DomainCount()) {
            return nullptr;
        }
        const diag::MemoryTag tag = m_domainTags[domain];
        if (!IsValidAlignment(alignment)) {
            ++m_invalidAllocFailures;
            (void)m_accounting.OnAllocateFailed(domain, static_cast<uint64_t>(sizeBytes), alignment,
                                                ErrorCode::InvalidAlignment);
            m_tagRegistry.RecordFailure(tag);
            return nullptr;
        }

        const size_t effectiveAlignment = alignment > alignof(BlockHeader) ? alignment : alignof(BlockHeader);
        const size_t reservedBytes = DomainBoundAllocator::ReservedSizeFor(sizeBytes, alignment);
        size_t total = 0;
        if (reservedBytes == 0 || !CheckAddSize(sizeof(BlockHeader), effectiveAlignment - 1u, total) ||
            !CheckAddSize(total, reservedBytes, total)) {
            ++m_invalidAllocFailures;
            (void)m_accounting.OnAllocateFailed(domain, static_cast<uint64_t>(sizeBytes), alignment,
                                                ErrorCode::SizeOverflow);
            m_tagRegistry.RecordFailure(tag);
            return nullptr;
        }

        if (m_budgetEnabled && IsDescendantOrSame(domain, m_budgetDomain)) {
            const uint64_t currentReserved = m_accounting.Stats(m_budgetDomain).reservedBytes;
            const uint64_t addBytes = static_cast<uint64_t>(reservedBytes);
            if (addBytes > m_budgetBytes || currentReserved > m_budgetBytes - addBytes) {
                ++m_budgetFailures;
                (void)m_accounting.OnAllocateFailed(domain, static_cast<uint64_t>(sizeBytes), alignment,
                                                    ErrorCode::OutOfMemory);
                m_tagRegistry.RecordFailure(tag);
                return nullptr;
            }
        }

        void* rawBase = malloc(total);
        if (rawBase == nullptr) {
            ++m_backendOomFailures;
            (void)m_accounting.OnAllocateFailed(domain, static_cast<uint64_t>(sizeBytes), alignment,
                                                ErrorCode::OutOfMemory);
            m_tagRegistry.RecordFailure(tag);
            return nullptr;
        }

        const uintptr_t start = reinterpret_cast<uintptr_t>(rawBase) + sizeof(BlockHeader);
        const uintptr_t aligned =
            (start + (effectiveAlignment - 1u)) & ~(static_cast<uintptr_t>(effectiveAlignment) - 1u);

        BlockHeader header{};
        header.magic = kMagic;
        header.ownerInstanceId = m_instanceId;
        header.domain = domain;
        header.requestedSize = sizeBytes;
        header.reservedSize = reservedBytes;
        header.requestedAlignment = alignment;
        header.rawBase = rawBase;
        memcpy(reinterpret_cast<void*>(aligned - sizeof(BlockHeader)), &header, sizeof(BlockHeader));

        if (!m_accounting.OnAllocate(domain, static_cast<uint64_t>(sizeBytes),
                                     static_cast<uint64_t>(reservedBytes))) {
            free(rawBase);
            (void)m_accounting.OnAllocateFailed(domain, static_cast<uint64_t>(sizeBytes), alignment,
                                                ErrorCode::Overflow);
            m_tagRegistry.RecordFailure(tag);
            return nullptr;
        }

        (void)m_tagRegistry.RecordAlloc(tag, static_cast<uint64_t>(reservedBytes));
        if (m_oracle != nullptr) {
            m_oracle->OnAlloc(domain, static_cast<uint64_t>(reservedBytes));
        }

        ++m_activeBlocks;
        ++m_domainActiveBlocks[domain];
        ++m_totalAllocations;
        return reinterpret_cast<void*>(aligned);
    }

    [[nodiscard]] void* Allocate(size_t sizeBytes, size_t alignment) noexcept override {
        return AllocateInDomain(m_activeDomain, sizeBytes, alignment);
    }

    [[nodiscard]] bool Deallocate(void* ptr, size_t sizeBytes, size_t alignment) noexcept override {
        if (ptr == nullptr || !IsValidAlignment(alignment)) {
            ++m_invalidFreeCount;
            return false;
        }
        BlockHeader header{};
        memcpy(&header, reinterpret_cast<const void*>(reinterpret_cast<uintptr_t>(ptr) - sizeof(BlockHeader)),
               sizeof(BlockHeader));
        if (header.magic != kMagic || header.ownerInstanceId != m_instanceId ||
            header.requestedSize != sizeBytes || header.requestedAlignment != alignment ||
            header.domain >= m_accounting.DomainCount()) {
            ++m_invalidFreeCount;
            return false;
        }
        if (!m_accounting.OnFree(header.domain, static_cast<uint64_t>(header.requestedSize),
                                 static_cast<uint64_t>(header.reservedSize), false)) {
            ++m_invalidFreeCount;
            return false;
        }
        (void)m_tagRegistry.RecordFree(m_domainTags[header.domain], static_cast<uint64_t>(header.reservedSize));
        if (m_oracle != nullptr) {
            m_oracle->OnFree(header.domain, static_cast<uint64_t>(header.reservedSize));
        }
        header.magic = 0;
        memcpy(reinterpret_cast<void*>(reinterpret_cast<uintptr_t>(ptr) - sizeof(BlockHeader)), &header,
               sizeof(BlockHeader));
        free(header.rawBase);
        --m_activeBlocks;
        --m_domainActiveBlocks[header.domain];
        ++m_totalDeallocations;
        return true;
    }

    [[nodiscard]] uint64_t ActiveBlocks() const noexcept { return m_activeBlocks; }
    [[nodiscard]] uint64_t ActiveBlocksForDomain(MemoryDomainId domain) const noexcept {
        return domain < MemoryAccounting::kMaxDomains ? m_domainActiveBlocks[domain] : 0;
    }
    [[nodiscard]] uint64_t TotalAllocations() const noexcept { return m_totalAllocations; }
    [[nodiscard]] uint64_t TotalDeallocations() const noexcept { return m_totalDeallocations; }
    [[nodiscard]] uint64_t InvalidFreeCount() const noexcept { return m_invalidFreeCount; }
    [[nodiscard]] uint64_t BudgetFailures() const noexcept { return m_budgetFailures; }

    [[nodiscard]] bool IsZeroLeakClean() const noexcept {
        const MemoryGlobalStats g = m_accounting.Global();
        const diag::MemoryGlobalSummary tg = m_tagRegistry.GlobalSummary();
        return m_activeBlocks == 0 && m_totalAllocations == m_totalDeallocations && m_invalidFreeCount == 0 &&
               g.activeBytes == 0 && g.reservedBytes == 0 && g.requestedBytes == 0 && g.pendingFreeBytes == 0 &&
               tg.cpuLiveBytes == 0 && tg.cpuPendingFenceBytes == 0 && m_tagRegistry.VerifyAllBalances();
    }

private:
    struct BlockHeader {
        uint64_t magic;
        uint64_t ownerInstanceId;
        MemoryDomainId domain;
        uint32_t padding;
        size_t requestedSize;
        size_t reservedSize;
        size_t requestedAlignment;
        void* rawBase;
    };
    static_assert(sizeof(BlockHeader) % alignof(BlockHeader) == 0);
    static constexpr uint64_t kMagic = UINT64_C(0x4E4F564142554432);

    uint64_t m_instanceId = 0;
    MemoryAccounting& m_accounting;
    diag::MemoryTagRegistry& m_tagRegistry;
    MemoryDomainId m_activeDomain = kInvalidMemoryDomain;
    SimultaneousPeakOracle* m_oracle = nullptr;
    diag::MemoryTag m_domainTags[MemoryAccounting::kMaxDomains]{};

    bool m_budgetEnabled = false;
    MemoryDomainId m_budgetDomain = kInvalidMemoryDomain;
    uint64_t m_budgetBytes = UINT64_MAX;

    uint64_t m_activeBlocks = 0;
    uint64_t m_domainActiveBlocks[MemoryAccounting::kMaxDomains]{};
    uint64_t m_totalAllocations = 0;
    uint64_t m_totalDeallocations = 0;
    uint64_t m_invalidFreeCount = 0;
    uint64_t m_invalidAllocFailures = 0;
    uint64_t m_budgetFailures = 0;
    uint64_t m_backendOomFailures = 0;
};

class DomainScope {
public:
    DomainScope(ScopedDomainBudgetAllocator& alloc, MemoryDomainId domain) noexcept
        : m_alloc(alloc), m_previous(alloc.ActiveDomain()) {
        m_alloc.SetActiveDomain(domain);
    }
    ~DomainScope() { m_alloc.SetActiveDomain(m_previous); }
    DomainScope(const DomainScope&) = delete;
    DomainScope& operator=(const DomainScope&) = delete;

private:
    ScopedDomainBudgetAllocator& m_alloc;
    MemoryDomainId m_previous = kInvalidMemoryDomain;
};

class FixedDomainView final : public IAllocator {
public:
    FixedDomainView(ScopedDomainBudgetAllocator& parent, MemoryDomainId domain) noexcept
        : m_parent(parent), m_domain(domain) {}

    ~FixedDomainView() override = default;
    FixedDomainView(const FixedDomainView&) = delete;
    FixedDomainView& operator=(const FixedDomainView&) = delete;

    [[nodiscard]] uint64_t InstanceId() const noexcept override { return m_parent.InstanceId(); }
    [[nodiscard]] AllocatorContext Context() noexcept { return MakeAllocatorContext(*this); }

    [[nodiscard]] void* Allocate(size_t sizeBytes, size_t alignment) noexcept override {
        return m_parent.AllocateInDomain(m_domain, sizeBytes, alignment);
    }

    [[nodiscard]] bool Deallocate(void* ptr, size_t sizeBytes, size_t alignment) noexcept override {
        return m_parent.Deallocate(ptr, sizeBytes, alignment);
    }

private:
    ScopedDomainBudgetAllocator& m_parent;
    MemoryDomainId m_domain = kInvalidMemoryDomain;
};

struct MemoryAttributionRig {
    MemoryAccounting accounting{};
    diag::MemoryTagRegistry tagRegistry{};
    SimultaneousPeakOracle oracle{};

    MemoryDomainId root = kInvalidMemoryDomain;
    MemoryDomainId core = kInvalidMemoryDomain;
    MemoryDomainId scene = kInvalidMemoryDomain;
    MemoryDomainId render = kInvalidMemoryDomain;
    MemoryDomainId ui = kInvalidMemoryDomain;
    MemoryDomainId asset = kInvalidMemoryDomain;
    MemoryDomainId bundleA = kInvalidMemoryDomain;
    MemoryDomainId bundleB = kInvalidMemoryDomain;
    MemoryDomainId staging = kInvalidMemoryDomain;

    ScopedDomainBudgetAllocator bundleAlloc;
    FixedDomainView coreAlloc;
    FixedDomainView sceneAlloc;
    FixedDomainView renderAlloc;
    FixedDomainView uiAlloc;
    FixedDomainView stagingAlloc;

    MemoryAttributionRig() noexcept
        : root(accounting.CreateDomain("Root")),
          core(accounting.CreateDomain("Core", root)),
          scene(accounting.CreateDomain("Scene", root)),
          render(accounting.CreateDomain("Render", root)),
          ui(accounting.CreateDomain("UI", root)),
          asset(accounting.CreateDomain("Asset", root)),
          bundleA(accounting.CreateDomain("BundleA", asset)),
          bundleB(accounting.CreateDomain("BundleB", asset)),
          staging(accounting.CreateDomain("Staging", asset)),
          bundleAlloc(accounting, tagRegistry, bundleA),
          coreAlloc(bundleAlloc, core),
          sceneAlloc(bundleAlloc, scene),
          renderAlloc(bundleAlloc, render),
          uiAlloc(bundleAlloc, ui),
          stagingAlloc(bundleAlloc, staging) {
        bundleAlloc.BindDomainTag(core, diag::MemoryTag::Core);
        bundleAlloc.BindDomainTag(scene, diag::MemoryTag::Scene);
        bundleAlloc.BindDomainTag(render, diag::MemoryTag::Render2D);
        bundleAlloc.BindDomainTag(ui, diag::MemoryTag::UI);
        bundleAlloc.BindDomainTag(asset, diag::MemoryTag::Asset);
        bundleAlloc.BindDomainTag(bundleA, diag::MemoryTag::Asset);
        bundleAlloc.BindDomainTag(bundleB, diag::MemoryTag::Asset);
        bundleAlloc.BindDomainTag(staging, diag::MemoryTag::TempFrame);
        oracle.Configure(bundleA, bundleB, staging);
        bundleAlloc.AttachOracle(&oracle);
    }

    [[nodiscard]] bool VerifyHierarchyInvariants() const noexcept {
        const MemoryDomainStats sRoot = accounting.Stats(root);
        const MemoryDomainStats sCore = accounting.Stats(core);
        const MemoryDomainStats sScene = accounting.Stats(scene);
        const MemoryDomainStats sRender = accounting.Stats(render);
        const MemoryDomainStats sUi = accounting.Stats(ui);
        const MemoryDomainStats sAsset = accounting.Stats(asset);
        const MemoryDomainStats sA = accounting.Stats(bundleA);
        const MemoryDomainStats sB = accounting.Stats(bundleB);
        const MemoryDomainStats sSt = accounting.Stats(staging);
        const MemoryGlobalStats g = accounting.Global();

        const bool assetExact = (sAsset.activeBytes == sA.activeBytes + sB.activeBytes + sSt.activeBytes) &&
                                (sAsset.reservedBytes == sA.reservedBytes + sB.reservedBytes + sSt.reservedBytes);
        const bool rootExact =
            (sRoot.activeBytes == sCore.activeBytes + sScene.activeBytes + sRender.activeBytes + sUi.activeBytes +
                                      sAsset.activeBytes) &&
            (sRoot.reservedBytes == sCore.reservedBytes + sScene.reservedBytes + sRender.reservedBytes +
                                        sUi.reservedBytes + sAsset.reservedBytes);
        const bool globalExact = (g.activeBytes == sRoot.activeBytes) && (g.reservedBytes == sRoot.reservedBytes) &&
                                 (g.activeBytes == oracle.liveTotal) && (g.peakActiveBytes == oracle.peakTotal);
        const bool oracleAssetExact = (sA.activeBytes == oracle.liveA) && (sB.activeBytes == oracle.liveB) &&
                                      (sSt.activeBytes == oracle.liveStaging) &&
                                      (sAsset.peakActiveBytes == oracle.peakAssetSimultaneous);
        const bool tagsBalanced = tagRegistry.VerifyAllBalances() &&
                                  (tagRegistry.GlobalSummary().cpuLiveBytes == g.activeBytes);
        return assetExact && rootExact && globalExact && oracleAssetExact && tagsBalanced;
    }
};

struct GpuTrackedSnapshot {
    uint64_t bufferBytes = 0;
    uint64_t textureBytes = 0;
    uint64_t totalLiveBytes = 0;
    uint64_t pendingFenceBytes = 0;
    uint64_t peakLiveBytes = 0;
    uint64_t liveBuffers = 0;
    uint64_t liveTextures = 0;
    uint64_t liveTotalResources = 0;
    uint64_t pendingDeferred = 0;
    uint64_t uploadRingCapacityBytes = 0;
    uint64_t uploadRingUsedBytes = 0;
};

// Non-intrusive RHI IDevice proxy that forwards every GPU call to the real
// WebGL2Device while recording exact live + pending-fence
// GPU buffer & texture bytes into both its own ledger and MemoryTagRegistry.
class TrackingDeviceProxy final : public rhi::IDevice {
public:
    static constexpr size_t kMaxTracked = 512u;

    TrackingDeviceProxy(rhi::DeviceBase& inner, diag::MemoryTagRegistry& tagRegistry) noexcept
        : m_inner(inner), m_tagRegistry(tagRegistry) {}

    ~TrackingDeviceProxy() override = default;
    TrackingDeviceProxy(const TrackingDeviceProxy&) = delete;
    TrackingDeviceProxy& operator=(const TrackingDeviceProxy&) = delete;

    [[nodiscard]] rhi::DeviceBase& Inner() noexcept { return m_inner; }
    [[nodiscard]] const rhi::DeviceBase& Inner() const noexcept { return m_inner; }

    [[nodiscard]] GpuTrackedSnapshot Snapshot() noexcept {
        ReconcileDeferredDestructions();
        GpuTrackedSnapshot s{};
        s.bufferBytes = m_bufferBytes;
        s.textureBytes = m_textureBytes;
        s.totalLiveBytes = m_bufferBytes + m_textureBytes;
        s.pendingFenceBytes = m_pendingFenceBytes;
        s.peakLiveBytes = m_peakLiveBytes;
        s.liveBuffers = m_inner.LiveBufferCount();
        s.liveTextures = m_inner.LiveTextureCount();
        s.liveTotalResources = m_inner.LiveBufferCount() + m_inner.LiveTextureCount() +
                               m_inner.LiveTextureViewCount() + m_inner.LiveSamplerCount() +
                               m_inner.LiveShaderCount() + m_inner.LiveBindGroupCount() +
                               m_inner.LiveBindGroupLayoutCount() + m_inner.LivePipelineLayoutCount() +
                               m_inner.LiveRenderPipelineCount() + m_inner.LiveFenceCount() +
                               m_inner.LiveSwapchainCount();
        s.pendingDeferred = m_inner.PendingDeferredCount();
        s.uploadRingCapacityBytes = m_inner.GetUploadRing().CapacityBytes();
        s.uploadRingUsedBytes = m_inner.GetUploadRing().UsedBytes();
        return s;
    }

    // IDevice forwarding
    [[nodiscard]] rhi::BackendType GetBackendType() const noexcept override { return m_inner.GetBackendType(); }
    [[nodiscard]] rhi::DeviceTier GetTier() const noexcept override { return m_inner.GetTier(); }
    [[nodiscard]] rhi::Feature GetFeatures() const noexcept override { return m_inner.GetFeatures(); }
    [[nodiscard]] const rhi::Limits& GetLimits() const noexcept override { return m_inner.GetLimits(); }
    [[nodiscard]] rhi::DeviceCaps GetCaps() const noexcept override { return m_inner.GetCaps(); }
    [[nodiscard]] rhi::FormatCapabilities GetFormatCapabilities(rhi::Format format) const noexcept override {
        return m_inner.GetFormatCapabilities(format);
    }
    [[nodiscard]] rhi::u32 GetEpoch() const noexcept override { return m_inner.GetEpoch(); }
    [[nodiscard]] bool IsLost() const noexcept override { return m_inner.IsLost(); }
    [[nodiscard]] ErrorCode LostReason() const noexcept override { return m_inner.LostReason(); }

    [[nodiscard]] Result<rhi::BufferHandle> CreateBuffer(const rhi::BufferDesc& desc) override {
        Result<rhi::BufferHandle> res = m_inner.CreateBuffer(desc);
        if (res.IsOk()) {
            uint64_t bytes = desc.size;
            Result<rhi::NormalizedBufferDesc> norm = m_inner.GetBufferDesc(res.Value());
            if (norm.IsOk()) {
                bytes = norm.Value().size;
            }
            TrackAlloc(rhi::ResourceKind::Buffer, res.Value().value, bytes);
        }
        return res;
    }

    [[nodiscard]] Result<rhi::TextureHandle> CreateTexture(const rhi::TextureDesc& desc) override {
        Result<rhi::TextureHandle> res = m_inner.CreateTexture(desc);
        if (res.IsOk()) {
            uint64_t bytes = ComputeTextureBytes(desc);
            Result<rhi::NormalizedTextureDesc> norm = m_inner.GetTextureDesc(res.Value());
            if (norm.IsOk()) {
                bytes = ComputeNormalizedTextureBytes(norm.Value());
            }
            TrackAlloc(rhi::ResourceKind::Texture, res.Value().value, bytes);
        }
        return res;
    }

    [[nodiscard]] Result<rhi::TextureViewHandle> CreateTextureView(rhi::TextureHandle texture,
                                                                   const rhi::TextureViewDesc& desc) override {
        return m_inner.CreateTextureView(texture, desc);
    }
    [[nodiscard]] Result<rhi::SamplerHandle> CreateSampler(const rhi::SamplerDesc& desc) override {
        return m_inner.CreateSampler(desc);
    }
    [[nodiscard]] Result<rhi::ShaderModuleHandle> CreateShaderModule(const rhi::ShaderModuleDesc& desc) override {
        return m_inner.CreateShaderModule(desc);
    }
    [[nodiscard]] Result<rhi::BindGroupLayoutHandle>
    CreateBindGroupLayout(const rhi::BindGroupLayoutDesc& desc) override {
        return m_inner.CreateBindGroupLayout(desc);
    }
    [[nodiscard]] Result<rhi::BindGroupHandle> CreateBindGroup(const rhi::BindGroupDesc& desc) override {
        return m_inner.CreateBindGroup(desc);
    }
    [[nodiscard]] Result<rhi::PipelineLayoutHandle>
    CreatePipelineLayout(const rhi::PipelineLayoutDesc& desc) override {
        return m_inner.CreatePipelineLayout(desc);
    }
    [[nodiscard]] Result<rhi::RenderPipelineHandle>
    CreateRenderPipeline(const rhi::RenderPipelineDesc& desc) override {
        return m_inner.CreateRenderPipeline(desc);
    }
    [[nodiscard]] Result<rhi::FenceHandle> CreateFence(rhi::u64 initialValue = 0) override {
        return m_inner.CreateFence(initialValue);
    }
    [[nodiscard]] Result<rhi::SwapchainHandle> CreateSwapchain(const rhi::SwapchainDesc& desc) override {
        return m_inner.CreateSwapchain(desc);
    }

    [[nodiscard]] Result<void> DestroyResource(rhi::ResourceKind kind, rhi::u64 handleRaw) override {
        const Result<void> res = m_inner.DestroyResource(kind, handleRaw);
        if (res.IsOk() && (kind == rhi::ResourceKind::Buffer || kind == rhi::ResourceKind::Texture)) {
            MarkPendingOrFree(kind, handleRaw);
        }
        return res;
    }
    [[nodiscard]] Result<void> DestroyBuffer(rhi::BufferHandle handle) override {
        const Result<void> res = m_inner.DestroyBuffer(handle);
        if (res.IsOk()) {
            MarkPendingOrFree(rhi::ResourceKind::Buffer, handle.value);
        }
        return res;
    }
    [[nodiscard]] Result<void> RetireTexture(rhi::TextureHandle texture, rhi::TextureViewHandle view) override {
        return TrackRetirement(texture, m_inner.RetireTexture(texture, view));
    }
    [[nodiscard]] Result<void> RetireOffscreenTexture(rhi::TextureHandle texture,
                                                       rhi::TextureViewHandle view) override {
        return TrackRetirement(texture, m_inner.RetireOffscreenTexture(texture, view));
    }
    [[nodiscard]] rhi::TextureRetirementStats TextureRetirements() const noexcept override {
        return m_inner.TextureRetirements();
    }
    [[nodiscard]] Result<void> DestroyTexture(rhi::TextureHandle handle) override {
        const Result<void> res = m_inner.DestroyTexture(handle);
        if (res.IsOk()) {
            MarkPendingOrFree(rhi::ResourceKind::Texture, handle.value);
        }
        return res;
    }
    [[nodiscard]] Result<void> DestroyTextureView(rhi::TextureViewHandle handle) override {
        return m_inner.DestroyTextureView(handle);
    }
    [[nodiscard]] Result<void> DestroySampler(rhi::SamplerHandle handle) override {
        return m_inner.DestroySampler(handle);
    }
    [[nodiscard]] Result<void> DestroyShaderModule(rhi::ShaderModuleHandle handle) override {
        return m_inner.DestroyShaderModule(handle);
    }
    [[nodiscard]] Result<void> DestroyBindGroupLayout(rhi::BindGroupLayoutHandle handle) override {
        return m_inner.DestroyBindGroupLayout(handle);
    }
    [[nodiscard]] Result<void> DestroyBindGroup(rhi::BindGroupHandle handle) override {
        return m_inner.DestroyBindGroup(handle);
    }
    [[nodiscard]] Result<void> DestroyPipelineLayout(rhi::PipelineLayoutHandle handle) override {
        return m_inner.DestroyPipelineLayout(handle);
    }
    [[nodiscard]] Result<void> DestroyRenderPipeline(rhi::RenderPipelineHandle handle) override {
        return m_inner.DestroyRenderPipeline(handle);
    }
    [[nodiscard]] Result<void> DestroyFence(rhi::FenceHandle handle) override { return m_inner.DestroyFence(handle); }
    [[nodiscard]] Result<void> DestroySwapchain(rhi::SwapchainHandle handle) override {
        return m_inner.DestroySwapchain(handle);
    }

    [[nodiscard]] Result<rhi::NormalizedBufferDesc> GetBufferDesc(rhi::BufferHandle handle) const override {
        return m_inner.GetBufferDesc(handle);
    }
    [[nodiscard]] Result<rhi::NormalizedTextureDesc> GetTextureDesc(rhi::TextureHandle handle) const override {
        return m_inner.GetTextureDesc(handle);
    }
    [[nodiscard]] Result<rhi::TextureHandle> GetTextureViewTexture(rhi::TextureViewHandle view) const override {
        return m_inner.GetTextureViewTexture(view);
    }
    [[nodiscard]] Result<rhi::NormalizedTextureViewDesc>
    GetTextureViewDesc(rhi::TextureViewHandle view) const override {
        return m_inner.GetTextureViewDesc(view);
    }
    [[nodiscard]] Result<rhi::ShaderStage> GetShaderStage(rhi::ShaderModuleHandle shader) const override {
        return m_inner.GetShaderStage(shader);
    }
    [[nodiscard]] Result<const rhi::RenderPipelineInfo*>
    GetRenderPipelineInfo(rhi::RenderPipelineHandle pipeline) const override {
        return m_inner.GetRenderPipelineInfo(pipeline);
    }
    [[nodiscard]] Result<rhi::BindGroupLayoutHandle>
    GetBindGroupLayoutHandle(rhi::BindGroupHandle group) const override {
        return m_inner.GetBindGroupLayoutHandle(group);
    }
    [[nodiscard]] Result<rhi::u32> GetBindGroupGroup(rhi::BindGroupHandle group) const override {
        return m_inner.GetBindGroupGroup(group);
    }
    [[nodiscard]] Result<const Array<rhi::NormalizedBindGroupEntry>*>
    GetBindGroupEntries(rhi::BindGroupHandle group) const override {
        return m_inner.GetBindGroupEntries(group);
    }
    [[nodiscard]] Result<rhi::u32> GetPipelineLayoutGroupCount(rhi::PipelineLayoutHandle layout) const override {
        return m_inner.GetPipelineLayoutGroupCount(layout);
    }
    [[nodiscard]] Result<rhi::BindGroupLayoutHandle>
    GetPipelineLayoutGroup(rhi::PipelineLayoutHandle layout, rhi::u32 groupIndex) const override {
        return m_inner.GetPipelineLayoutGroup(layout, groupIndex);
    }
    [[nodiscard]] Result<rhi::u64> GetFenceValue(rhi::FenceHandle fence) const override {
        return m_inner.GetFenceValue(fence);
    }

    [[nodiscard]] Result<void> WriteBuffer(rhi::BufferHandle buffer, rhi::u64 offset,
                                           Span<const rhi::u8> data) override {
        return m_inner.WriteBuffer(buffer, offset, data);
    }
    [[nodiscard]] Result<rhi::SubmissionToken> Submit(const rhi::CommandBuffer& commandBuffer) override {
        return m_inner.Submit(commandBuffer);
    }
    [[nodiscard]] bool IsComplete(rhi::SubmissionToken token) const noexcept override {
        return m_inner.IsComplete(token);
    }
    [[nodiscard]] Result<void> WaitIdle() override {
        Result<void> res = m_inner.WaitIdle();
        ReconcileDeferredDestructions();
        return res;
    }
    void Poll() noexcept override {
        m_inner.Poll();
        ReconcileDeferredDestructions();
    }
    void CollectGarbage() noexcept override {
        m_inner.CollectGarbage();
        ReconcileDeferredDestructions();
    }

    [[nodiscard]] Result<rhi::SwapchainImage> AcquireNextImage(rhi::SwapchainHandle swapchain) override {
        return m_inner.AcquireNextImage(swapchain);
    }
    [[nodiscard]] Result<void> Present(rhi::SwapchainHandle swapchain, const rhi::SwapchainImage& image,
                                       rhi::SubmissionToken token) override {
        return m_inner.Present(swapchain, image, token);
    }
    [[nodiscard]] Result<void> ReconfigureSwapchain(rhi::SwapchainHandle swapchain, rhi::u32 width,
                                                    rhi::u32 height) override {
        return m_inner.ReconfigureSwapchain(swapchain, width, height);
    }

    [[nodiscard]] rhi::UploadRing& GetUploadRing() noexcept override { return m_inner.GetUploadRing(); }
    [[nodiscard]] const rhi::UploadRing& GetUploadRing() const noexcept override { return m_inner.GetUploadRing(); }

private:
    struct TrackedEntry {
        bool occupied = false;
        bool pendingDestroy = false;
        bool awaitingTransfer = false;
        rhi::ResourceKind kind = rhi::ResourceKind::Buffer;
        uint64_t handleRaw = 0;
        uint64_t bytes = 0;
        uint64_t retireValue = 0;
    };

    static uint64_t BytesPerPixel(rhi::Format format) noexcept {
        const rhi::FormatInfo info = rhi::GetFormatInfo(format);
        return info.known && info.bytesPerBlock > 0u ? static_cast<uint64_t>(info.bytesPerBlock) : 4u;
    }

    static uint64_t ComputeTextureBytes(const rhi::TextureDesc& desc) noexcept {
        const uint64_t w = desc.extent.width > 0 ? desc.extent.width : 1u;
        const uint64_t h = desc.extent.height > 0 ? desc.extent.height : 1u;
        const uint64_t d = desc.extent.depth > 0 ? desc.extent.depth : 1u;
        return w * h * d * BytesPerPixel(desc.format);
    }

    static uint64_t ComputeNormalizedTextureBytes(const rhi::NormalizedTextureDesc& desc) noexcept {
        const uint64_t w = desc.extent.width > 0 ? desc.extent.width : 1u;
        const uint64_t h = desc.extent.height > 0 ? desc.extent.height : 1u;
        const uint64_t d = desc.arrayLayers > 0 ? desc.arrayLayers : 1u;
        return w * h * d * BytesPerPixel(desc.format);
    }

    void TrackAlloc(rhi::ResourceKind kind, uint64_t handleRaw, uint64_t bytes) noexcept {
        for (size_t i = 0; i < kMaxTracked; ++i) {
            if (!m_entries[i].occupied) {
                m_entries[i].occupied = true;
                m_entries[i].pendingDestroy = false;
                m_entries[i].kind = kind;
                m_entries[i].handleRaw = handleRaw;
                m_entries[i].bytes = bytes;
                m_entries[i].retireValue = 0;
                break;
            }
        }
        if (kind == rhi::ResourceKind::Buffer) {
            m_bufferBytes += bytes;
        } else {
            m_textureBytes += bytes;
        }
        const uint64_t live = m_bufferBytes + m_textureBytes;
        if (live > m_peakLiveBytes) {
            m_peakLiveBytes = live;
        }
        (void)m_tagRegistry.RecordAlloc(diag::MemoryTag::RHI_GPU_Est, bytes);
    }

    [[nodiscard]] Result<void> TrackRetirement(rhi::TextureHandle texture, Result<void> result) noexcept {
        if (result.IsOk()) {
            for (auto& entry : m_entries) {
                if (entry.occupied && entry.kind == rhi::ResourceKind::Texture && entry.handleRaw == texture.value) {
                    entry.awaitingTransfer = true;
                    break;
                }
            }
            ReconcileDeferredDestructions();
        }
        return result;
    }

    void MarkPendingOrFree(rhi::ResourceKind kind, uint64_t handleRaw) noexcept {
        const uint64_t retireVal = m_inner.LastSubmittedToken().value;
        const uint64_t completedVal = m_inner.CompletedSubmissionValue();
        for (size_t i = 0; i < kMaxTracked; ++i) {
            TrackedEntry& e = m_entries[i];
            if (e.occupied && !e.pendingDestroy && e.kind == kind && e.handleRaw == handleRaw) {
                if (m_inner.PendingDeferredCount() == 0 && retireVal <= completedVal) {
                    FinalizeEntry(e, false);
                } else {
                    e.pendingDestroy = true;
                    e.retireValue = retireVal;
                    m_pendingFenceBytes += e.bytes;
                    (void)m_tagRegistry.MarkPendingFence(diag::MemoryTag::RHI_GPU_Est, e.bytes);
                }
                return;
            }
        }
    }

    void FinalizeEntry(TrackedEntry& e, bool wasPending) noexcept {
        if (e.kind == rhi::ResourceKind::Buffer) {
            m_bufferBytes = (m_bufferBytes >= e.bytes) ? (m_bufferBytes - e.bytes) : 0;
        } else {
            m_textureBytes = (m_textureBytes >= e.bytes) ? (m_textureBytes - e.bytes) : 0;
        }
        if (wasPending) {
            m_pendingFenceBytes = (m_pendingFenceBytes >= e.bytes) ? (m_pendingFenceBytes - e.bytes) : 0;
            (void)m_tagRegistry.OnFenceCompleted(diag::MemoryTag::RHI_GPU_Est, e.bytes);
        } else {
            (void)m_tagRegistry.RecordFree(diag::MemoryTag::RHI_GPU_Est, e.bytes);
        }
        e = TrackedEntry{};
    }

    void ReconcileDeferredDestructions() noexcept {
        const bool allDrained = (m_inner.PendingDeferredCount() == 0);
        const uint64_t completedVal = m_inner.CompletedSubmissionValue();
        for (size_t i = 0; i < kMaxTracked; ++i) {
            TrackedEntry& e = m_entries[i];
            if (e.occupied && e.awaitingTransfer && m_inner.GetTextureDesc(rhi::TextureHandle(e.handleRaw)).IsErr()) {
                e.awaitingTransfer = false;
                MarkPendingOrFree(e.kind, e.handleRaw);
            }
            if (e.occupied && e.pendingDestroy && (allDrained || e.retireValue <= completedVal)) {
                FinalizeEntry(e, true);
            }
        }
    }

    rhi::DeviceBase& m_inner;
    diag::MemoryTagRegistry& m_tagRegistry;
    TrackedEntry m_entries[kMaxTracked]{};
    uint64_t m_bufferBytes = 0;
    uint64_t m_textureBytes = 0;
    uint64_t m_pendingFenceBytes = 0;
    uint64_t m_peakLiveBytes = 0;
};

} // namespace nova::bud02

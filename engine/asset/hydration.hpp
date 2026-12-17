#pragma once
#include "asset_manager.hpp"
#include "device/device.hpp"

namespace nova::asset {
struct VisualRequest {
    Request<Texture> request{};
    rhi::TextureHandle visual{};
};
struct UploadTicket {
    LoadTicket cpu{};
    rhi::SubmissionToken gpu{};
    bool operator==(const UploadTicket&) const = default;
};
struct HydrationBudget {
    uint64_t frameUploadBytes = UINT64_MAX;
    uint64_t gpuResidencyBytes = UINT64_MAX;
};
struct HydrationStats {
    uint64_t placeholderBytes = 0;
    uint64_t displayedGpuBytes = 0;
    uint64_t pendingGpuBytes = 0;
    uint64_t currentGpuBytes = 0;
    uint64_t peakGpuBytes = 0;
    uint64_t frameUploadedBytes = 0;
    uint64_t deferredCount = 0;
    uint64_t budgetShortfallBytes = 0;
};

// One logical texture binding. The render owner serializes RequestTexture,
// Upload, Finish and Rebuild with CPU publication. Neither Scene nor gameplay
// data participates in a visual swap. The allocator, manager and current device
// outlive the binding. Rebuild while the previous device object is still alive.
class Hydration {
public:
    Hydration(AllocatorContext allocator, AssetManager& assets) : m_allocator(allocator), m_assets(assets) {}
    ~Hydration();
    Hydration(const Hydration&) = delete;
    Hydration& operator=(const Hydration&) = delete;
    [[nodiscard]] Result<void> Rebuild(rhi::IDevice& device);
    [[nodiscard]] Result<VisualRequest> RequestTexture(AssetKey key, Content content);
    [[nodiscard]] Result<void> Cancel();
    // Retry Upload on OutOfCapacity. Upload is idempotent while submitted.
    [[nodiscard]] Result<UploadTicket> Upload();
    [[nodiscard]] Result<void> Finish(UploadTicket ticket);
    rhi::TextureHandle Visual() const;
    void SetBudget(HydrationBudget budget) noexcept {
        m_budget = budget;
    }
    HydrationBudget Budget() const noexcept {
        return m_budget;
    }
    void BeginFrame() noexcept {
        m_frameUploadedBytes = 0;
        m_lastShortfallBytes = 0;
    }
    HydrationStats Stats() const noexcept;
    uint64_t DeferredCount() const {
        return m_deferred;
    }
    bool NeedsUpload() const {
        return m_queued;
    }

private:
    struct Transfer {
        rhi::TextureHandle texture{};
        rhi::SubmissionToken token{};
    };
    Result<Transfer> Copy(rhi::IDevice& device, uint32_t width, uint32_t height, Span<const uint8_t> pixels);
    void Drop(rhi::TextureHandle& texture);
    void DropPending();
    void ReleaseDevice();
    bool IsAcceptableCpu(LoadTicket ticket) const;
    AllocatorContext m_allocator;
    AssetManager& m_assets;
    rhi::IDevice* m_device = nullptr;
    uint32_t m_epoch = 0;
    Request<Texture> m_request{};
    rhi::TextureHandle m_placeholder{};
    rhi::TextureHandle m_visual{};
    rhi::TextureHandle m_pending{};
    UploadTicket m_ticket{};
    LoadTicket m_displayed{};
    LoadTicket m_committedCpu{};
    Shared<uint8_t> m_pin;
    ReadLease m_cpu;
    HydrationBudget m_budget{};
    uint64_t m_placeholderBytes = 0;
    uint64_t m_displayedGpuBytes = 0;
    uint64_t m_pendingGpuBytes = 0;
    uint64_t m_peakGpuBytes = 0;
    uint64_t m_frameUploadedBytes = 0;
    uint64_t m_lastShortfallBytes = 0;
    uint64_t m_deferred = 0;
    bool m_queued = false;
};
} // namespace nova::asset

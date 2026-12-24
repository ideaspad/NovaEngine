#pragma once

#include "texture_hydrator.hpp"

namespace nova::asset {

// Single-texture convenience facade backed directly by TextureHydrator.
// Kept header-only so nova_asset core has zero RHI link dependency, while
// preserving source compatibility for consumers migrating to TextureHydrator.
class Hydration {
public:
    Hydration(AllocatorContext allocator, AssetManager& assets) noexcept : m_hydrator(allocator, assets) {}
    ~Hydration() = default;
    Hydration(const Hydration&) = delete;
    Hydration& operator=(const Hydration&) = delete;

    [[nodiscard]] Result<void> Rebuild(rhi::IDevice& device) {
        return m_hydrator.Rebuild(device);
    }

    [[nodiscard]] Result<VisualRequest> RequestTexture(AssetKey key, Content content, uint16_t pageIndex = 0u) {
        if (m_hasKey && (m_key != key || m_pageIndex != pageIndex)) {
            return Error{ErrorCode::InvalidArgument, "Hydration", "one asset per binding"};
        }
        auto res = m_hydrator.RequestTexture(key, content, pageIndex);
        if (res) {
            m_key = key;
            m_pageIndex = pageIndex;
            m_hasKey = true;
        }
        return res;
    }

    [[nodiscard]] Result<void> Cancel() {
        if (!m_hasKey) {
            return Error{ErrorCode::InvalidState, "Hydration", "no request"};
        }
        auto res = m_hydrator.Cancel(m_key, m_pageIndex);
        if (res) {
            m_key = {};
            m_pageIndex = 0u;
            m_hasKey = false;
        }
        return res;
    }

    [[nodiscard]] Result<UploadTicket> Upload() {
        if (!m_hasKey) {
            return m_hydrator.Placeholder().IsValid()
                       ? Result<UploadTicket>::Failure(Error{ErrorCode::InvalidState, "Hydration", "no queued texture"})
                       : Result<UploadTicket>::Failure(Error{ErrorCode::DeviceLost, "Hydration", "device epoch"});
        }
        return m_hydrator.Upload(m_key, m_pageIndex);
    }

    [[nodiscard]] Result<void> Finish(UploadTicket ticket) {
        return m_hydrator.Finish(ticket);
    }

    [[nodiscard]] Result<void> Finish(UploadTicket ticket, rhi::SubmissionToken retireAfterFence) {
        return m_hydrator.Finish(ticket, retireAfterFence);
    }

    void AcquireReaderLease() noexcept {
        m_hydrator.AcquireReaderLease();
    }

    void ReleaseReaderLease() noexcept {
        m_hydrator.ReleaseReaderLease();
    }

    [[nodiscard]] uint32_t ActiveReaderLeaseCount() const noexcept {
        return m_hydrator.ActiveReaderLeaseCount();
    }

    [[nodiscard]] Result<void> DrainRetired() noexcept {
        return m_hydrator.DrainRetired();
    }

    [[nodiscard]] rhi::TextureHandle Visual() const noexcept {
        return m_hasKey ? m_hydrator.Visual(m_key, m_pageIndex).texture : m_hydrator.Placeholder().texture;
    }

    [[nodiscard]] rhi::TextureViewHandle VisualView() const noexcept {
        return m_hasKey ? m_hydrator.Visual(m_key, m_pageIndex).view : m_hydrator.Placeholder().view;
    }

    void SetBudget(HydrationBudget budget) noexcept {
        m_hydrator.SetBudget(budget);
    }

    [[nodiscard]] HydrationBudget Budget() const noexcept {
        return m_hydrator.Budget();
    }

    void BeginFrame() noexcept {
        m_hydrator.BeginFrame();
    }

    [[nodiscard]] HydrationStats Stats() const noexcept {
        return m_hydrator.Stats();
    }

    [[nodiscard]] uint64_t DeferredCount() const noexcept {
        return m_hydrator.DeferredCount();
    }

    [[nodiscard]] bool NeedsUpload() const noexcept {
        return m_hasKey && m_hydrator.NeedsUpload(m_key, m_pageIndex);
    }

    [[nodiscard]] size_t PendingRetiredCount() const noexcept {
        return m_hydrator.PendingRetiredCount();
    }

    [[nodiscard]] uint64_t PendingRetiredBytes() const noexcept {
        return m_hydrator.PendingRetiredBytes();
    }

    [[nodiscard]] uint64_t DestroyErrorCount() const noexcept {
        return m_hydrator.DestroyErrorCount();
    }

    [[nodiscard]] ErrorCode LastDestroyError() const noexcept {
        return m_hydrator.LastDestroyError();
    }

private:
    TextureHydrator m_hydrator;
    AssetKey m_key{};
    uint16_t m_pageIndex = 0u;
    bool m_hasKey = false;
};

} // namespace nova::asset

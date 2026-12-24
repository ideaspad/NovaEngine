#pragma once

#include "asset_manager.hpp"
#include "commands/command_encoder.hpp"
#include "device/device.hpp"
#include "resources/upload_ring.hpp"

#include <string.h>

namespace nova::asset {

struct GpuTexturePair {
    rhi::TextureHandle texture{};
    rhi::TextureViewHandle view{};
    bool IsValid() const noexcept {
        return texture.IsValid() && view.IsValid();
    }
    bool operator==(const GpuTexturePair&) const = default;
};

struct TextureVisual {
    rhi::TextureHandle texture{};
    rhi::TextureViewHandle view{};
    uint16_t width = 0;
    uint16_t height = 0;
    AssetVersion version = 0;
    uint32_t deviceEpoch = 0;
    uint64_t visualEpoch = 0;
    bool isPlaceholder = true;
    bool IsValid() const noexcept {
        return texture.IsValid() && view.IsValid();
    }
};

struct VisualRequest {
    Request<Texture> request{};
    rhi::TextureHandle visual{};
    rhi::TextureViewHandle visualView{};
};

struct UploadTicket {
    LoadTicket cpu{};
    rhi::SubmissionToken gpu{};
    uint16_t pageIndex = 0;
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
    uint64_t destroyErrors = 0;
    uint32_t activeSlots = 0;
    uint32_t pendingUploadSlots = 0;
    ErrorCode lastDestroyError = ErrorCode::Ok;
};

#if defined(__clang__) || defined(__GNUC__)
#define NOVA_ASSET_NOINLINE __attribute__((noinline))
#elif defined(_MSC_VER)
#define NOVA_ASSET_NOINLINE __declspec(noinline)
#else
#define NOVA_ASSET_NOINLINE
#endif

namespace detail {
[[nodiscard]] NOVA_ASSET_NOINLINE inline Error HydrationError(ErrorCode code, const char* domain,
                                                              const char* msg) noexcept {
#if defined(NOVA_SHIPPING) && NOVA_SHIPPING
    (void)domain;
    (void)msg;
    return Error{code, "", ""};
#else
    return Error{code, domain, msg};
#endif
}

inline uint16_t ReadHydrationU16Le(const uint8_t* p) noexcept {
    return static_cast<uint16_t>(uint32_t(p[0]) | (uint32_t(p[1]) << 8u));
}

inline uint32_t ReadHydrationU32Le(const uint8_t* p) noexcept {
    return uint32_t(p[0]) | (uint32_t(p[1]) << 8u) | (uint32_t(p[2]) << 16u) | (uint32_t(p[3]) << 24u);
}

[[nodiscard]] NOVA_ASSET_NOINLINE inline Result<void> DecodeAtlasPixelSpan(Span<const uint8_t> bytes,
                                                                           uint16_t pageIndex, uint32_t& outWidth,
                                                                           uint32_t& outHeight,
                                                                           Span<const uint8_t>& outPixels) noexcept {
    constexpr uint32_t kMaxDimension = 4096u;
    if (memcmp(bytes.Data(), "NAT1", 4u) == 0) {
        if (pageIndex != 0u || bytes.Size() < 16u) {
            return HydrationError(ErrorCode::IncompatibleContent, "TextureHydrator", "nat1 header");
        }
        const uint32_t w = ReadHydrationU16Le(bytes.Data() + 4u);
        const uint32_t h = ReadHydrationU16Le(bytes.Data() + 6u);
        const uint32_t premul = ReadHydrationU32Le(bytes.Data() + 8u);
        const uint32_t count = ReadHydrationU32Le(bytes.Data() + 12u);
        if (!count || count > 4096u || premul > 1u || w < 3u || h < 3u || w > kMaxDimension || h > kMaxDimension) {
            return HydrationError(ErrorCode::IncompatibleContent, "TextureHydrator", "nat1 bounds");
        }
        const uint64_t pixelOffset = 16ull + uint64_t(count) * 16ull;
        const uint64_t pixelBytes = uint64_t(w) * uint64_t(h) * 4ull;
        if (pixelOffset > bytes.Size() || pixelBytes != bytes.Size() - pixelOffset) {
            return HydrationError(ErrorCode::IncompatibleContent, "TextureHydrator", "nat1 size");
        }
        outWidth = w;
        outHeight = h;
        outPixels = {bytes.Data() + size_t(pixelOffset), size_t(pixelBytes)};
        return {};
    }
    if (memcmp(bytes.Data(), "NAT2", 4u) == 0) {
        if (bytes.Size() < 20u) {
            return HydrationError(ErrorCode::IncompatibleContent, "TextureHydrator", "nat2 header");
        }
        const uint32_t flags = ReadHydrationU32Le(bytes.Data() + 4u);
        const uint32_t pageCount = ReadHydrationU32Le(bytes.Data() + 8u);
        const uint32_t tileCount = ReadHydrationU32Le(bytes.Data() + 12u);
        const uint32_t reserved = ReadHydrationU32Le(bytes.Data() + 16u);
        if ((flags & ~3u) != 0u || reserved != 0u || !pageCount || pageCount > 64u || pageIndex >= pageCount ||
            !tileCount || tileCount > 4096u) {
            return HydrationError(ErrorCode::IncompatibleContent, "TextureHydrator", "nat2 bounds");
        }
        const uint64_t descOff = 20ull + uint64_t(pageIndex) * 16ull;
        const uint64_t pixelStart = 20ull + uint64_t(pageCount) * 16ull + uint64_t(tileCount) * 20ull;
        if (pixelStart > bytes.Size()) {
            return HydrationError(ErrorCode::IncompatibleContent, "TextureHydrator", "nat2 page table");
        }
        const uint8_t* desc = bytes.Data() + size_t(descOff);
        const uint32_t w = ReadHydrationU16Le(desc + 0u);
        const uint32_t h = ReadHydrationU16Le(desc + 2u);
        const uint32_t pOff = ReadHydrationU32Le(desc + 4u);
        const uint32_t pBytes = ReadHydrationU32Le(desc + 8u);
        const uint32_t pRes = ReadHydrationU32Le(desc + 12u);
        const uint64_t expectedBytes = uint64_t(w) * uint64_t(h) * 4ull;
        if (pRes != 0u || w < 3u || h < 3u || w > kMaxDimension || h > kMaxDimension ||
            uint64_t(pBytes) != expectedBytes || uint64_t(pOff) < pixelStart || pOff > bytes.Size() ||
            expectedBytes > bytes.Size() - pOff) {
            return HydrationError(ErrorCode::IncompatibleContent, "TextureHydrator", "nat2 page bounds");
        }
        outWidth = w;
        outHeight = h;
        outPixels = {bytes.Data() + pOff, size_t(expectedBytes)};
        return {};
    }
    return HydrationError(ErrorCode::IncompatibleContent, "TextureHydrator", "unsupported texture format");
}

// Zero-copy pixel span view directly into ReadLease::Bytes() for NRG1, NAT1, and NAT2.
[[nodiscard]] NOVA_ASSET_NOINLINE inline Result<void> DecodeTexturePixelSpan(Span<const uint8_t> bytes,
                                                                             uint16_t pageIndex, uint32_t& outWidth,
                                                                             uint32_t& outHeight,
                                                                             Span<const uint8_t>& outPixels) noexcept {
    constexpr uint32_t kMaxDimension = 4096u;
    outWidth = 0u;
    outHeight = 0u;
    outPixels = {};
    if (!bytes.Data() || bytes.Size() < 8u) {
        return HydrationError(ErrorCode::IncompatibleContent, "TextureHydrator", "texture header");
    }
    if (memcmp(bytes.Data(), "NRG1", 4u) == 0) {
        if (pageIndex != 0u) {
            return HydrationError(ErrorCode::InvalidArgument, "TextureHydrator", "nrg1 page index");
        }
        const uint32_t w = ReadHydrationU16Le(bytes.Data() + 4u);
        const uint32_t h = ReadHydrationU16Le(bytes.Data() + 6u);
        const uint64_t pixelBytes = uint64_t(w) * uint64_t(h) * 4ull;
        if (!w || !h || w > kMaxDimension || h > kMaxDimension || pixelBytes != bytes.Size() - 8u) {
            return HydrationError(ErrorCode::IncompatibleContent, "TextureHydrator", "texture dimensions");
        }
        outWidth = w;
        outHeight = h;
        outPixels = {bytes.Data() + 8u, size_t(pixelBytes)};
        return {};
    }
    return DecodeAtlasPixelSpan(bytes, pageIndex, outWidth, outHeight, outPixels);
}
} // namespace detail

// Shared multi-texture GPU hydrator & sole owner of paired (Texture + TextureView).
// Header-only GPU bridge kept cleanly separated from nova_asset core (zero RHI link
// dependency on nova_asset). Enforces global per-frame upload & GPU residency budgets,
// zero-copy upload directly from ReadLease::Bytes() (NRG1/NAT1/NAT2), and strict
// view-before-texture retirement with zero silently swallowed destroy errors.
class TextureHydrator {
public:
    TextureHydrator(AllocatorContext allocator, AssetManager& assets) noexcept
        : m_allocator(allocator), m_assets(assets), m_slots(allocator), m_retiredPairs(allocator) {}

    NOVA_ASSET_NOINLINE ~TextureHydrator() {
        for (size_t i = 0u; i < m_slots.Size(); ++i) {
            Slot& slot = m_slots.Data()[i];
            if (slot.active && slot.request.subscription.reader) {
                (void)m_assets.Cancel(slot.request.subscription);
                slot.request.subscription.reader = 0u;
            }
        }
        ReleaseDeviceForShutdown();
    }

    TextureHydrator(const TextureHydrator&) = delete;
    TextureHydrator& operator=(const TextureHydrator&) = delete;

    [[nodiscard]] NOVA_ASSET_NOINLINE Result<void> Rebuild(rhi::IDevice& device) {
        if (device.IsLost()) {
            return Failure(ErrorCode::DeviceLost, "replacement lost");
        }
        if (m_device == &device && HasLiveDevice()) {
            return {};
        }
        if (HasLiveDevice()) {
            // Do not detach a healthy device while active reader leases hold live/retired textures.
            if (m_activeReaderLeases > 0u) {
                return Failure(ErrorCode::InvalidState, "active reader lease");
            }
            // Do not detach a healthy device that still owns any blocked retirement
            // (external TextureView/BindGroup, retired CPU ReadLease, or pending GPU fence).
            if (auto drained = DrainRetired(); !drained) {
                return drained;
            }
            if (!m_retiredPairs.IsEmpty()) {
                return Failure(ErrorCode::InvalidState, "pending retired texture");
            }
            // Do not detach a healthy device while any live slot's displayed visual is
            // still pinned by an external retired CPU ReadLease.
            if (HasLiveSlotRetiredCpuLease()) {
                return Failure(ErrorCode::InvalidState, "active retired cpu lease");
            }
        }
        if (m_budget.gpuResidencyBytes < 4u) {
            return Failure(ErrorCode::OutOfCapacity, "placeholder residency budget");
        }
        if (!ReserveRetirements()) {
            return Failure(ErrorCode::OutOfMemory, "placeholder retirement");
        }
        constexpr uint8_t kMagenta[4] = {255u, 0u, 255u, 255u};
        auto placeholder = Copy(device, 1u, 1u, {kMagenta, 4u});
        if (!placeholder) {
            return placeholder.GetError();
        }
        if (auto released = ReleaseDeviceForRebuild(); !released) {
            (void)DestroyPairOn(device, placeholder.Value().pair);
            return released;
        }
        m_device = &device;
        m_epoch = device.GetEpoch();
        m_placeholder = placeholder.Value().pair;
        m_placeholderBytes = 4u;
        if (m_placeholderBytes > m_peakGpuBytes) {
            m_peakGpuBytes = m_placeholderBytes;
        }
        for (size_t i = 0u; i < m_slots.Size(); ++i) {
            Slot& slot = m_slots.Data()[i];
            if (slot.active && slot.request.handle.IsValid()) {
                slot.queued = true;
            }
        }
        ++m_visualEpoch;
        return {};
    }

    [[nodiscard]] NOVA_ASSET_NOINLINE Result<VisualRequest> RequestTexture(AssetKey key, Content content,
                                                                           uint16_t pageIndex = 0u) {
        if (!HasLiveDevice()) {
            return Failure(ErrorCode::DeviceLost, "attach device first");
        }
        auto slotIdxRes = FindOrCreateSlot(key, pageIndex);
        if (!slotIdxRes) {
            return slotIdxRes.GetError();
        }
        const uint32_t slotIdx = slotIdxRes.Value();
        auto request = m_assets.Load<Texture>(key, content);
        if (!request) {
            ReleaseSlotIfEmpty(slotIdx);
            return request.GetError();
        }
        auto pin = m_assets.PinTextureSlot(request.Value().handle);
        if (!pin) {
            if (request.Value().subscription.reader) {
                (void)m_assets.Cancel(request.Value().subscription);
            }
            ReleaseSlotIfEmpty(slotIdx);
            return pin.GetError();
        }
        Slot& slot = m_slots.Data()[slotIdx];
        slot.pin = std::move(pin.Value());
        if (slot.request.subscription.reader) {
            (void)m_assets.Cancel(slot.request.subscription);
        }
        if (slot.request.subscription.ticket != request.Value().subscription.ticket) {
            DropSlotPending(slot);
        }
        slot.request = request.Value();
        slot.queued = !slot.visual.texture || slot.displayed != slot.request.subscription.ticket ||
                      bool(slot.pending.texture);
        const TextureVisual current = BuildVisual(slot);
        return VisualRequest{slot.request, current.texture, current.view};
    }

    [[nodiscard]] NOVA_ASSET_NOINLINE Result<void> Cancel(AssetKey key, uint16_t pageIndex = 0u) {
        if (key.type != AssetType::Texture) {
            return Failure(ErrorCode::IncompatibleContent, "wrong cancellation type");
        }
        const uint32_t idx = FindSlotIndex(key.guid, key.variant, pageIndex);
        if (idx == kInvalidSlot) {
            return Failure(ErrorCode::InvalidState, "no request");
        }
        Slot& slot = m_slots.Data()[idx];
        if (!slot.active || !slot.request.handle.IsValid()) {
            return Failure(ErrorCode::InvalidState, "no request");
        }
        if (slot.request.subscription.reader) {
            (void)m_assets.Cancel(slot.request.subscription);
        }
        (void)DetectSupersededSlotExternalCpuLease(slot);
        DropSlotPending(slot);
        DropSlotVisual(slot);
        slot.queued = false;
        slot.request = {};
        slot.cpu = {};
        slot.pin = {};
        slot.displayed = {};
        slot.committedCpu = {};
        slot.displayedExternalCpuLease = false;
        slot.width = 0u;
        slot.height = 0u;
        slot.active = false;
        slot.nextFree = m_firstFreeSlot;
        m_firstFreeSlot = idx;
        --m_activeSlotCount;
        ++m_visualEpoch;
        (void)DrainRetired();
        return {};
    }

    // Retry Upload on OutOfCapacity. Upload is idempotent while submitted.
    [[nodiscard]] NOVA_ASSET_NOINLINE Result<UploadTicket> Upload(AssetKey key, uint16_t pageIndex = 0u) {
        if (key.type != AssetType::Texture) {
            return Failure(ErrorCode::IncompatibleContent, "wrong upload type");
        }
        if (!HasLiveDevice()) {
            return Failure(ErrorCode::DeviceLost, "device epoch");
        }
        (void)DrainRetired();
        const uint32_t idx = FindSlotIndex(key.guid, key.variant, pageIndex);
        if (idx == kInvalidSlot) {
            return Failure(ErrorCode::InvalidState, "no queued texture");
        }
        Slot& slot = m_slots.Data()[idx];
        if (!slot.active || !slot.queued) {
            return Failure(ErrorCode::InvalidState, "no queued texture");
        }
        if (slot.pending.texture) {
            // Another reader can supersede this upload without calling RequestTexture here.
            if (!IsAcceptableCpu(slot, slot.ticket.cpu)) {
                DropSlotPending(slot);
                return Failure(ErrorCode::StaleLease, "upload superseded");
            }
            return slot.ticket;
        }
        auto lease = m_assets.Acquire(slot.request.handle);
        if (!lease) {
            return lease.GetError();
        }
        const LoadTicket ticket = lease.Value().Ticket();
        if (!IsAcceptableCpu(slot, ticket) || ticket.key != slot.request.subscription.ticket.key) {
            return Failure(ErrorCode::StaleLease, "version superseded");
        }
        uint32_t w = 0u;
        uint32_t h = 0u;
        Span<const uint8_t> pixels{};
        auto decoded = detail::DecodeTexturePixelSpan(lease.Value().Bytes(), slot.pageIndex, w, h, pixels);
        if (!decoded) {
            return decoded.GetError();
        }
        const uint64_t pixelBytes = uint64_t(pixels.Size());
        const uint64_t ringFree = m_device->GetUploadRing().FreeBytes();
        if (pixelBytes > ringFree) {
            m_lastShortfallBytes = pixelBytes - ringFree;
            ++m_deferred;
            return Failure(ErrorCode::OutOfCapacity, "ring full");
        }
        if (m_budget.frameUploadBytes != UINT64_MAX) {
            const uint64_t frameFree = m_frameUploadedBytes < m_budget.frameUploadBytes
                                           ? (m_budget.frameUploadBytes - m_frameUploadedBytes)
                                           : 0u;
            if (pixelBytes > frameFree) {
                m_lastShortfallBytes = pixelBytes - frameFree;
                ++m_deferred;
                return Failure(ErrorCode::OutOfCapacity, "frame upload budget");
            }
        }
        const uint64_t currentGpu = ResidentBytes();
        if (m_budget.gpuResidencyBytes != UINT64_MAX) {
            const uint64_t gpuFree =
                currentGpu < m_budget.gpuResidencyBytes ? (m_budget.gpuResidencyBytes - currentGpu) : 0u;
            if (pixelBytes > gpuFree) {
                m_lastShortfallBytes = pixelBytes - gpuFree;
                ++m_deferred;
                return Failure(ErrorCode::OutOfCapacity, "gpu residency budget");
            }
        }
        // Commit and cancellation must never allocate after the GPU transfer.
        if (!ReserveRetirements()) {
            return Failure(ErrorCode::OutOfMemory, "texture retirement");
        }
        auto transfer = Copy(*m_device, w, h, pixels);
        if (!transfer) {
            if (transfer.Code() == ErrorCode::OutOfCapacity) {
                ++m_deferred;
            }
            return transfer.GetError();
        }
        const bool droppingDisplayedCpu =
            slot.visual.IsValid() && bool(slot.cpu) && slot.cpu.Ticket() == slot.displayed &&
            slot.cpu.Ticket() != ticket;
        const uint64_t oldCpuBytes = droppingDisplayedCpu ? uint64_t(slot.cpu.Bytes().Size()) : 0u;
        const uint64_t retiredBefore =
            droppingDisplayedCpu && oldCpuBytes > 0u ? m_assets.InspectMemory().retiredLeaseBytes : 0u;
        slot.cpu = std::move(lease.Value());
        if (droppingDisplayedCpu && oldCpuBytes > 0u) {
            const uint64_t retiredAfter = m_assets.InspectMemory().retiredLeaseBytes;
            slot.displayedExternalCpuLease =
                retiredBefore < oldCpuBytes || retiredAfter != retiredBefore - oldCpuBytes;
        }
        m_lastShortfallBytes = 0u;
        slot.pending = transfer.Value().pair;
        slot.pendingBytes = pixelBytes;
        slot.pendingWidth = static_cast<uint16_t>(w);
        slot.pendingHeight = static_cast<uint16_t>(h);
        m_pendingGpuBytes += pixelBytes;
        m_frameUploadedBytes += pixelBytes;
        const uint64_t totalGpu = ResidentBytes();
        if (totalGpu > m_peakGpuBytes) {
            m_peakGpuBytes = totalGpu;
        }
        slot.ticket = {ticket, transfer.Value().token, slot.pageIndex};
        return slot.ticket;
    }

    [[nodiscard]] NOVA_ASSET_NOINLINE Result<void> Finish(UploadTicket ticket) {
        return Finish(ticket, rhi::SubmissionToken{});
    }

    [[nodiscard]] NOVA_ASSET_NOINLINE Result<void> Finish(UploadTicket ticket,
                                                          rhi::SubmissionToken retireAfterFence) {
        if (!HasLiveDevice() || ticket.gpu.epoch != m_epoch) {
            return Failure(ErrorCode::StaleLease, "upload identity");
        }
        const uint32_t idx = FindSlotIndex(ticket.cpu.key.guid, ticket.cpu.key.variant, ticket.pageIndex);
        if (idx == kInvalidSlot) {
            return Failure(ErrorCode::StaleLease, "upload identity");
        }
        Slot& slot = m_slots.Data()[idx];
        if (!slot.active || !slot.pending.texture || ticket != slot.ticket) {
            return Failure(ErrorCode::StaleLease, "upload identity");
        }
        if (!IsAcceptableCpu(slot, ticket.cpu)) {
            // Reject stale upload and release pending GPU pair WITHOUT refunding frame upload budget.
            DropSlotPending(slot);
            return Failure(ErrorCode::StaleLease, "upload superseded");
        }
        if (!m_device->IsComplete(ticket.gpu)) {
            return Failure(ErrorCode::InvalidState, "upload pending");
        }
        GpuTexturePair oldVisual = slot.visual;
        const uint64_t oldDisplayedBytes = slot.displayedBytes;
        const bool oldWaitForCpuLease = slot.displayedExternalCpuLease;
        slot.visual = slot.pending;
        slot.width = slot.pendingWidth;
        slot.height = slot.pendingHeight;
        slot.displayed = ticket.cpu;
        slot.committedCpu = ticket.cpu;
        slot.displayedBytes = slot.pendingBytes;
        slot.displayedExternalCpuLease = false;
        m_displayedGpuBytes = m_displayedGpuBytes - oldDisplayedBytes + slot.pendingBytes;
        m_pendingGpuBytes -= slot.pendingBytes;
        slot.pending = {};
        slot.pendingBytes = 0u;
        slot.pendingWidth = 0u;
        slot.pendingHeight = 0u;
        slot.ticket = {};
        slot.queued = false;
        ++m_visualEpoch;
        slot.visualEpoch = m_visualEpoch;
        RetirePair(oldVisual, oldDisplayedBytes, retireAfterFence, oldWaitForCpuLease);
        (void)DrainRetired();
        return {};
    }

    // Explicit reader-lease gate: while any reader lease is active, retired GPU
    // (TextureView + Texture) pairs stay alive and accounted in PendingRetiredCount/Bytes
    // until all reader leases release AND their GPU fence completes.
    void AcquireReaderLease() noexcept {
        if (m_activeReaderLeases < UINT32_MAX) {
            ++m_activeReaderLeases;
        }
    }

    void ReleaseReaderLease() noexcept {
        if (m_activeReaderLeases > 0u) {
            --m_activeReaderLeases;
            if (m_activeReaderLeases == 0u) {
                (void)DrainRetired();
            }
        }
    }

    [[nodiscard]] uint32_t ActiveReaderLeaseCount() const noexcept {
        return m_activeReaderLeases;
    }

    // Retries destruction of any GPU (TextureView + Texture) pairs that were deferred
    // by an active reader lease, pending GPU fence, live bind group, or external view.
    // Never destroys a pair while held by a reader lease or incomplete fence, and never
    // swallows RHI destroy errors.
    [[nodiscard]] NOVA_ASSET_NOINLINE Result<void> DrainRetired() noexcept {
        if (m_retiredPairs.IsEmpty()) {
            return {};
        }
        if (!IsAttachedDeviceLive()) {
            m_retiredPairs.Clear();
            m_retiredGpuBytes = 0u;
            return {};
        }
        const bool retiredCpuLeaseActive = HasActiveRetiredCpuLease();
        Result<void> lastErr = Result<void>::Success();
        size_t writeIdx = 0u;
        for (size_t i = 0u; i < m_retiredPairs.Size(); ++i) {
            RetiredPair item = m_retiredPairs.Data()[i];
            if (item.waitForCpuLease && !retiredCpuLeaseActive) {
                item.waitForCpuLease = false;
            }
            if (item.fence.IsValid() && !IsFencePending(item.fence)) {
                item.fence = {};
            }
            const bool blockedByReader =
                m_activeReaderLeases > 0u || (item.waitForCpuLease && retiredCpuLeaseActive);
            const bool blockedByFence = IsFencePending(item.fence);
            if (blockedByReader || blockedByFence) {
                m_retiredPairs.Data()[writeIdx++] = item;
                continue;
            }
            Result<void> res = TryDestroyPairNow(item.pair);
            if (!res) {
                lastErr = res;
                m_retiredPairs.Data()[writeIdx++] = item;
            } else {
                m_retiredGpuBytes -= item.bytes;
            }
        }
        while (m_retiredPairs.Size() > writeIdx) {
            m_retiredPairs.PopBack();
        }
        return lastErr;
    }

    [[nodiscard]] TextureVisual Visual(AssetKey key, uint16_t pageIndex = 0u) const noexcept {
        if (key.type != AssetType::Texture || !HasLiveDevice()) {
            return {};
        }
        const uint32_t idx = FindSlotIndex(key.guid, key.variant, pageIndex);
        if (idx == kInvalidSlot) {
            return Placeholder();
        }
        return BuildVisual(m_slots.Data()[idx]);
    }

    [[nodiscard]] TextureVisual Placeholder() const noexcept {
        if (!HasLiveDevice()) {
            return {};
        }
        return TextureVisual{m_placeholder.texture, m_placeholder.view, 1u, 1u, 0u, m_epoch, m_visualEpoch, true};
    }

    void SetBudget(HydrationBudget budget) noexcept {
        m_budget = budget;
    }

    [[nodiscard]] HydrationBudget Budget() const noexcept {
        return m_budget;
    }

    void BeginFrame() noexcept {
        m_frameUploadedBytes = 0u;
        m_lastShortfallBytes = 0u;
        (void)DrainRetired();
    }

    [[nodiscard]] HydrationStats Stats() const noexcept {
        uint32_t pendingSlots = 0u;
        for (size_t i = 0u; i < m_slots.Size(); ++i) {
            if (m_slots.Data()[i].active && m_slots.Data()[i].queued) {
                ++pendingSlots;
            }
        }
        const uint64_t current = ResidentBytes();
        return {m_placeholderBytes, m_displayedGpuBytes, m_pendingGpuBytes, current,
                m_peakGpuBytes,     m_frameUploadedBytes, m_deferred,       m_lastShortfallBytes,
                m_destroyErrors,    m_activeSlotCount,    pendingSlots,     m_lastDestroyError};
    }

    [[nodiscard]] uint64_t DeferredCount() const noexcept {
        return m_deferred;
    }

    [[nodiscard]] bool NeedsUpload(AssetKey key, uint16_t pageIndex = 0u) const noexcept {
        const uint32_t idx = FindSlotIndex(key.guid, key.variant, pageIndex);
        return key.type == AssetType::Texture && idx != kInvalidSlot && m_slots.Data()[idx].active &&
               m_slots.Data()[idx].queued;
    }

    [[nodiscard]] bool AnyNeedsUpload() const noexcept {
        for (size_t i = 0u; i < m_slots.Size(); ++i) {
            if (m_slots.Data()[i].active && m_slots.Data()[i].queued) {
                return true;
            }
        }
        return false;
    }

    [[nodiscard]] uint64_t VisualEpoch() const noexcept {
        return m_visualEpoch;
    }

    [[nodiscard]] size_t PendingRetiredCount() const noexcept {
        return m_retiredPairs.Size();
    }

    [[nodiscard]] uint64_t PendingRetiredBytes() const noexcept {
        return m_retiredGpuBytes;
    }

    [[nodiscard]] uint64_t DestroyErrorCount() const noexcept {
        return m_destroyErrors;
    }

    [[nodiscard]] ErrorCode LastDestroyError() const noexcept {
        return m_lastDestroyError;
    }

private:
    static constexpr uint32_t kInvalidSlot = UINT32_MAX;

    struct Slot {
        AssetKey key{};
        uint16_t pageIndex = 0u;
        Request<Texture> request{};
        GpuTexturePair visual{};
        GpuTexturePair pending{};
        UploadTicket ticket{};
        LoadTicket displayed{};
        LoadTicket committedCpu{};
        Shared<uint8_t> pin;
        ReadLease cpu;
        uint64_t displayedBytes = 0u;
        uint64_t pendingBytes = 0u;
        uint64_t visualEpoch = 0u;
        uint16_t width = 0u;
        uint16_t height = 0u;
        uint16_t pendingWidth = 0u;
        uint16_t pendingHeight = 0u;
        bool queued = false;
        bool active = false;
        bool displayedExternalCpuLease = false;
        uint32_t nextFree = kInvalidSlot;

        NOVA_ASSET_NOINLINE void Reset() noexcept {
            pin = {};
            cpu = {};
            key = {};
            pageIndex = 0u;
            request = {};
            visual = {};
            pending = {};
            ticket = {};
            displayed = {};
            committedCpu = {};
            displayedBytes = 0u;
            pendingBytes = 0u;
            visualEpoch = 0u;
            width = 0u;
            height = 0u;
            pendingWidth = 0u;
            pendingHeight = 0u;
            queued = false;
            active = false;
            displayedExternalCpuLease = false;
            nextFree = kInvalidSlot;
        }
    };

    struct Transfer {
        GpuTexturePair pair{};
        rhi::SubmissionToken token{};
    };

    struct RetiredPair {
        GpuTexturePair pair{};
        uint64_t bytes = 0u;
        rhi::SubmissionToken fence{};
        bool waitForCpuLease = false;
    };

    uint64_t ResidentBytes() const noexcept {
        return m_placeholderBytes + m_displayedGpuBytes + m_pendingGpuBytes + m_retiredGpuBytes;
    }

    NOVA_ASSET_NOINLINE bool ReserveRetirements() {
        // One placeholder and at most one displayed + one submitted pair per slot.
        const uint64_t needed = uint64_t(m_activeSlotCount) * 2u + 1u + m_retiredPairs.Size();
        if (needed <= m_retiredPairs.Capacity()) {
            return true;
        }
        const uint64_t grown = uint64_t(m_retiredPairs.Capacity()) * 2u;
        const uint64_t capacity = grown > needed ? grown : needed;
        return capacity <= SIZE_MAX / sizeof(RetiredPair) && m_retiredPairs.Reserve(size_t(capacity));
    }

    static Error Failure(ErrorCode code, const char* msg) noexcept {
        return detail::HydrationError(code, "Hydration", msg);
    }

    uint32_t FindSlotIndex(AssetGUID guid, uint32_t variant, uint16_t pageIndex) const noexcept {
        const Slot* data = m_slots.Data();
        const size_t n = m_slots.Size();
        for (size_t i = 0u; i < n; ++i) {
            if (data[i].active && data[i].key.guid == guid && data[i].key.variant == variant &&
                data[i].pageIndex == pageIndex) {
                return uint32_t(i);
            }
        }
        return kInvalidSlot;
    }

    bool IsAttachedDeviceLive() const noexcept {
        return m_device && !m_device->IsLost() && m_epoch == m_device->GetEpoch();
    }

    bool HasLiveDevice() const noexcept {
        return IsAttachedDeviceLive() && m_placeholder.IsValid();
    }

    TextureVisual BuildVisual(const Slot& slot) const noexcept {
        if (!HasLiveDevice()) {
            return {};
        }
        if (slot.active && slot.visual.IsValid()) {
            return TextureVisual{slot.visual.texture, slot.visual.view, slot.width, slot.height,
                                 slot.displayed.version, m_epoch, slot.visualEpoch, false};
        }
        return Placeholder();
    }

    bool IsAcceptableCpu(const Slot& slot, LoadTicket ticket) const {
        if (m_assets.IsCurrent(ticket)) {
            return true;
        }
        // After device loss, allow restoring the already-committed visual from live CPU
        // bytes even if a subsequent reload failed, while rejecting superseded uploads.
        return !slot.visual.texture && slot.committedCpu.sequence && ticket == slot.committedCpu &&
               m_assets.IsPublishedLive(ticket);
    }

    NOVA_ASSET_NOINLINE Result<uint32_t> FindOrCreateSlot(AssetKey key, uint16_t pageIndex) {
        const uint32_t existing = FindSlotIndex(key.guid, key.variant, pageIndex);
        if (existing != kInvalidSlot) {
            return existing;
        }
        uint32_t idx = kInvalidSlot;
        bool reused = false;
        if (m_firstFreeSlot != kInvalidSlot) {
            idx = m_firstFreeSlot;
            reused = true;
        } else {
            const size_t sz = m_slots.Size();
            if (sz == m_slots.Capacity()) {
                const size_t nextCap = sz ? sz * 2u : 4u;
                if (!m_slots.Reserve(nextCap)) {
                    return Failure(ErrorCode::OutOfMemory, "hydrator slot");
                }
            }
            if (!m_slots.TryEmplaceBack()) {
                return Failure(ErrorCode::OutOfMemory, "hydrator slot");
            }
            idx = uint32_t(sz);
        }
        if (reused) {
            m_firstFreeSlot = m_slots.Data()[idx].nextFree;
        }
        Slot& slot = m_slots.Data()[idx];
        slot.Reset();
        slot.key = key;
        slot.pageIndex = pageIndex;
        slot.active = true;
        ++m_activeSlotCount;
        return idx;
    }

    NOVA_ASSET_NOINLINE void ReleaseSlotIfEmpty(uint32_t idx) noexcept {
        Slot& slot = m_slots.Data()[idx];
        if (!slot.active || slot.request.handle.IsValid() || slot.visual.texture || slot.pending.texture) {
            return;
        }
        slot.Reset();
        slot.nextFree = m_firstFreeSlot;
        m_firstFreeSlot = idx;
        --m_activeSlotCount;
    }

    NOVA_ASSET_NOINLINE Result<void> DestroyPairOn(rhi::IDevice& device, GpuTexturePair& pair) noexcept {
        Result<void> firstErr = Result<void>::Success();
        const bool canDestroy = !device.IsLost();
        if (pair.view) {
            if (canDestroy) {
                auto res = device.DestroyTextureView(pair.view);
                if (!res) {
                    ++m_destroyErrors;
                    m_lastDestroyError = res.Code();
                    firstErr = res;
                } else {
                    pair.view = {};
                }
            } else {
                pair.view = {};
            }
        }
        if (!pair.view && pair.texture) {
            if (canDestroy) {
                auto res = device.DestroyTexture(pair.texture);
                if (!res) {
                    ++m_destroyErrors;
                    m_lastDestroyError = res.Code();
                    if (firstErr.IsOk()) {
                        firstErr = res;
                    }
                } else {
                    pair.texture = {};
                }
            } else {
                pair.texture = {};
            }
        }
        return firstErr;
    }

    Result<void> TryDestroyPairNow(GpuTexturePair& pair) noexcept {
        if (!m_device || m_device->GetEpoch() != m_epoch) {
            pair = {};
            return {};
        }
        return DestroyPairOn(*m_device, pair);
    }

    bool HasActiveRetiredCpuLease() const noexcept {
        return m_assets.InspectMemory().retiredLeaseBytes > 0u;
    }

    bool IsFencePending(rhi::SubmissionToken token) const noexcept {
        return token.IsValid() && IsAttachedDeviceLive() && token.epoch == m_epoch && !m_device->IsComplete(token);
    }

    NOVA_ASSET_NOINLINE bool DetectSupersededSlotExternalCpuLease(Slot& slot) noexcept {
        if (!slot.visual.IsValid() || !bool(slot.cpu) || slot.cpu.Ticket() != slot.displayed ||
            !slot.request.handle.IsValid()) {
            return false;
        }
        auto current = m_assets.Acquire(slot.request.handle);
        if (!current || current.Value().Ticket() == slot.cpu.Ticket()) {
            return false;
        }
        const uint64_t oldCpuBytes = uint64_t(slot.cpu.Bytes().Size());
        if (oldCpuBytes == 0u) {
            slot.cpu = {};
            return false;
        }
        const uint64_t retiredBefore = m_assets.InspectMemory().retiredLeaseBytes;
        slot.cpu = {};
        const uint64_t retiredAfter = m_assets.InspectMemory().retiredLeaseBytes;
        if (retiredBefore < oldCpuBytes || retiredAfter != retiredBefore - oldCpuBytes) {
            slot.displayedExternalCpuLease = true;
            return true;
        }
        return false;
    }

    NOVA_ASSET_NOINLINE bool HasLiveSlotRetiredCpuLease() noexcept {
        const bool retiredCpuLeaseActive = HasActiveRetiredCpuLease();
        for (size_t i = 0u; i < m_slots.Size(); ++i) {
            Slot& slot = m_slots.Data()[i];
            if (!slot.active || !slot.visual.IsValid()) {
                continue;
            }
            if (slot.displayedExternalCpuLease) {
                if (retiredCpuLeaseActive) {
                    return true;
                }
                slot.displayedExternalCpuLease = false;
            }
            if (DetectSupersededSlotExternalCpuLease(slot)) {
                return true;
            }
        }
        return false;
    }

    bool CanDestroyRetired(const RetiredPair& item) const noexcept {
        if (m_activeReaderLeases > 0u) {
            return false;
        }
        if (item.waitForCpuLease && HasActiveRetiredCpuLease()) {
            return false;
        }
        if (IsFencePending(item.fence)) {
            return false;
        }
        return true;
    }

    NOVA_ASSET_NOINLINE void RetirePair(GpuTexturePair& pair, uint64_t bytes,
                                        rhi::SubmissionToken fence = {},
                                        bool waitForCpuLease = false) noexcept {
        if (!pair.texture && !pair.view) {
            return;
        }
        if (!IsAttachedDeviceLive()) {
            pair = {};
            return;
        }
        RetiredPair item{pair, bytes, fence, waitForCpuLease};
        if (!CanDestroyRetired(item)) {
            // Keep the GPU pair live while an active reader lease, live retired CPU
            // lease, or incomplete GPU fence still references it.
            (void)m_retiredPairs.TryPushBack(item);
            m_retiredGpuBytes += bytes;
            pair = {};
            return;
        }
        const auto destroyed = TryDestroyPairNow(pair);
        if (!destroyed) {
            item.pair = pair;
            (void)m_retiredPairs.TryPushBack(item);
            m_retiredGpuBytes += bytes;
            pair = {};
        }
    }

    NOVA_ASSET_NOINLINE void DropSlotPending(Slot& slot) noexcept {
        RetirePair(slot.pending, slot.pendingBytes, slot.ticket.gpu, false);
        m_pendingGpuBytes -= slot.pendingBytes;
        slot.pendingBytes = 0u;
        slot.pendingWidth = 0u;
        slot.pendingHeight = 0u;
        slot.ticket = {};
    }

    NOVA_ASSET_NOINLINE void DropSlotVisual(Slot& slot) noexcept {
        RetirePair(slot.visual, slot.displayedBytes, rhi::SubmissionToken{}, slot.displayedExternalCpuLease);
        m_displayedGpuBytes -= slot.displayedBytes;
        slot.displayedBytes = 0u;
        slot.width = 0u;
        slot.height = 0u;
        slot.displayed = {};
        slot.displayedExternalCpuLease = false;
    }

    NOVA_ASSET_NOINLINE Result<void> ReleasePairForRebuild(GpuTexturePair& pair) noexcept {
        if (!pair.texture && !pair.view) {
            return {};
        }
        if (!IsAttachedDeviceLive()) {
            pair = {};
            return {};
        }
        if (pair.texture.IsValid()) {
            // Transfer ownership to the healthy device so any active external TextureView
            // or BindGroup keeps the GPU resource alive until released, with zero leaks.
            auto transferred = m_device->RetireTexture(pair.texture, pair.view);
            if (transferred.IsOk()) {
                pair = {};
                return {};
            }
            if (m_device->IsLost()) {
                pair = {};
                return {};
            }
        }
        return TryDestroyPairNow(pair);
    }

    NOVA_ASSET_NOINLINE void ReleasePairForShutdown(GpuTexturePair& pair) noexcept {
        if (!pair.texture && !pair.view) {
            return;
        }
        if (!IsAttachedDeviceLive()) {
            pair = {};
            return;
        }
        Result<void> res = TryDestroyPairNow(pair);
        if (!res && IsAttachedDeviceLive() && pair.texture.IsValid()) {
            (void)m_device->RetireTexture(pair.texture, pair.view);
        }
        pair = {};
    }

    NOVA_ASSET_NOINLINE Result<void> ReleaseDeviceForRebuild() noexcept {
        if (!IsAttachedDeviceLive()) {
            for (size_t i = 0u; i < m_slots.Size(); ++i) {
                Slot& slot = m_slots.Data()[i];
                if (!slot.active) {
                    continue;
                }
                slot.pending = {};
                slot.pendingBytes = 0u;
                slot.pendingWidth = 0u;
                slot.pendingHeight = 0u;
                slot.ticket = {};
                slot.visual = {};
                slot.displayedBytes = 0u;
                slot.width = 0u;
                slot.height = 0u;
                slot.displayed = {};
                slot.displayedExternalCpuLease = false;
                slot.queued = slot.request.handle.IsValid();
            }
            m_retiredPairs.Clear();
            m_retiredGpuBytes = 0u;
            m_placeholder = {};
            m_placeholderBytes = 0u;
            m_displayedGpuBytes = 0u;
            m_pendingGpuBytes = 0u;
            m_device = nullptr;
            return {};
        }
        Result<void> firstErr = Result<void>::Success();
        for (size_t i = 0u; i < m_slots.Size(); ++i) {
            Slot& slot = m_slots.Data()[i];
            if (!slot.active) {
                continue;
            }
            if (slot.pending.texture || slot.pending.view) {
                Result<void> res = ReleasePairForRebuild(slot.pending);
                if (!res) {
                    if (firstErr.IsOk()) {
                        firstErr = res;
                    }
                    (void)m_retiredPairs.TryPushBack(RetiredPair{slot.pending, slot.pendingBytes, slot.ticket.gpu, false});
                    m_retiredGpuBytes += slot.pendingBytes;
                    slot.pending = {};
                }
                m_pendingGpuBytes -= slot.pendingBytes;
                slot.pendingBytes = 0u;
                slot.pendingWidth = 0u;
                slot.pendingHeight = 0u;
                slot.ticket = {};
            }
            if (slot.visual.texture || slot.visual.view) {
                Result<void> res = ReleasePairForRebuild(slot.visual);
                if (!res) {
                    if (firstErr.IsOk()) {
                        firstErr = res;
                    }
                    (void)m_retiredPairs.TryPushBack(
                        RetiredPair{slot.visual, slot.displayedBytes, rhi::SubmissionToken{}, slot.displayedExternalCpuLease});
                    m_retiredGpuBytes += slot.displayedBytes;
                    slot.visual = {};
                }
                m_displayedGpuBytes -= slot.displayedBytes;
                slot.displayedBytes = 0u;
                slot.width = 0u;
                slot.height = 0u;
                slot.displayed = {};
                slot.displayedExternalCpuLease = false;
            }
            slot.queued = slot.request.handle.IsValid();
        }
        if (!firstErr) {
            return firstErr;
        }
        if (auto released = ReleasePairForRebuild(m_placeholder); !released) {
            return released;
        }
        m_retiredPairs.Clear();
        m_retiredGpuBytes = 0u;
        m_displayedGpuBytes = 0u;
        m_pendingGpuBytes = 0u;
        m_placeholderBytes = 0u;
        m_device = nullptr;
        return {};
    }

    NOVA_ASSET_NOINLINE void ReleaseDeviceForShutdown() noexcept {
        for (size_t i = 0u; i < m_slots.Size(); ++i) {
            Slot& slot = m_slots.Data()[i];
            if (!slot.active) {
                continue;
            }
            ReleasePairForShutdown(slot.pending);
            slot.pendingBytes = 0u;
            slot.pendingWidth = 0u;
            slot.pendingHeight = 0u;
            slot.ticket = {};
            ReleasePairForShutdown(slot.visual);
            slot.displayedBytes = 0u;
            slot.width = 0u;
            slot.height = 0u;
            slot.displayed = {};
            slot.displayedExternalCpuLease = false;
            slot.queued = slot.request.handle.IsValid();
        }
        for (size_t i = 0u; i < m_retiredPairs.Size(); ++i) {
            ReleasePairForShutdown(m_retiredPairs.Data()[i].pair);
        }
        ReleasePairForShutdown(m_placeholder);
        m_retiredPairs.Clear();
        m_retiredGpuBytes = 0u;
        m_displayedGpuBytes = 0u;
        m_pendingGpuBytes = 0u;
        m_placeholderBytes = 0u;
        m_device = nullptr;
    }

    NOVA_ASSET_NOINLINE Result<rhi::SubmissionToken> SubmitCopy(rhi::IDevice& device, rhi::BufferHandle buffer,
                                                                rhi::TextureHandle target, uint32_t width,
                                                                uint32_t height, Span<const uint8_t> pixels) {
        rhi::CommandEncoder encoder;
        auto init = encoder.Initialize(device, m_allocator);
        if (!init) {
            return init.GetError();
        }
        rhi::BufferTextureCopy copy{};
        copy.buffer = buffer;
        copy.texture = target;
        copy.extent = {width, height, 1u};
        copy.bytesPerRow = width * 4u;
        copy.rowsPerImage = height;
        auto encoded = encoder.CopyBufferToTexture(copy);
        if (!encoded) {
            return encoded.GetError();
        }
        auto commands = encoder.Finish();
        if (!commands) {
            return commands.GetError();
        }
        // DeviceBase owns the ring reservation and its retirement token.
        auto write = device.WriteBuffer(buffer, 0u, pixels);
        if (!write) {
            return write.GetError();
        }
        auto submitted = device.Submit(commands.Value());
        if (!submitted && !device.IsLost()) {
            // Retire the upload ring reservation with an empty command stream after a rejected copy.
            rhi::CommandEncoder drain;
            if (drain.Initialize(device, m_allocator)) {
                auto empty = drain.Finish();
                if (empty) {
                    (void)device.Submit(empty.Value());
                }
            }
        }
        return submitted;
    }

    NOVA_ASSET_NOINLINE Result<Transfer> Copy(rhi::IDevice& device, uint32_t width, uint32_t height,
                                              Span<const uint8_t> pixels) {
        if (pixels.Size() > device.GetUploadRing().FreeBytes()) {
            return Failure(ErrorCode::OutOfCapacity, "ring full");
        }
        rhi::TextureDesc tex{};
        tex.format = rhi::Format::RGBA8Unorm;
        tex.extent = {width, height, 1u};
        tex.mipLevels = 1u;
        tex.usage = rhi::TextureUsage::CopyDst | rhi::TextureUsage::Sampled;
        auto target = device.CreateTexture(tex);
        if (!target) {
            return target.GetError();
        }
        rhi::TextureViewDesc viewDesc{};
        viewDesc.viewType = rhi::TextureViewType::D2;
        auto view = device.CreateTextureView(target.Value(), viewDesc);
        if (!view) {
            auto dt = device.DestroyTexture(target.Value());
            if (!dt) {
                ++m_destroyErrors;
                m_lastDestroyError = dt.Code();
            }
            return view.GetError();
        }
        rhi::BufferDesc staging{};
        staging.size = pixels.Size();
        staging.usage = rhi::BufferUsage::CopySrc | rhi::BufferUsage::MapWrite;
        auto buffer = device.CreateBuffer(staging);
        if (!buffer) {
            GpuTexturePair cleanup{target.Value(), view.Value()};
            (void)DestroyPairOn(device, cleanup);
            return buffer.GetError();
        }
        auto token = SubmitCopy(device, buffer.Value(), target.Value(), width, height, pixels);
        auto db = device.DestroyBuffer(buffer.Value());
        if (!db && !device.IsLost()) {
            ++m_destroyErrors;
            m_lastDestroyError = db.Code();
        }
        if (!token) {
            GpuTexturePair cleanup{target.Value(), view.Value()};
            (void)DestroyPairOn(device, cleanup);
            return token.GetError();
        }
        return Transfer{GpuTexturePair{target.Value(), view.Value()}, token.Value()};
    }

    AllocatorContext m_allocator;
    AssetManager& m_assets;
    rhi::IDevice* m_device = nullptr;
    uint32_t m_epoch = 0u;
    GpuTexturePair m_placeholder{};
    Array<Slot> m_slots;
    Array<RetiredPair> m_retiredPairs;
    uint64_t m_retiredGpuBytes = 0u;
    uint32_t m_activeReaderLeases = 0u;
    uint32_t m_firstFreeSlot = kInvalidSlot;
    uint32_t m_activeSlotCount = 0u;
    HydrationBudget m_budget{};
    uint64_t m_placeholderBytes = 0u;
    uint64_t m_displayedGpuBytes = 0u;
    uint64_t m_pendingGpuBytes = 0u;
    uint64_t m_peakGpuBytes = 0u;
    uint64_t m_frameUploadedBytes = 0u;
    uint64_t m_lastShortfallBytes = 0u;
    uint64_t m_deferred = 0u;
    uint64_t m_destroyErrors = 0u;
    uint64_t m_visualEpoch = 0u;
    ErrorCode m_lastDestroyError = ErrorCode::Ok;
};

} // namespace nova::asset

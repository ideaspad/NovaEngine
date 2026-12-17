#include "hydration.hpp"

#include "commands/command_encoder.hpp"
#include "resources/upload_ring.hpp"

namespace nova::asset {
namespace {
Error Failure(ErrorCode code, const char* msg) {
    return {code, "Hydration", msg};
}
} // namespace
Hydration::~Hydration() {
    if (m_request.subscription.reader) {
        (void)m_assets.Cancel(m_request.subscription);
    }
    ReleaseDevice();
}
void Hydration::Drop(rhi::TextureHandle& texture) {
    if (texture && m_device && !m_device->IsLost() && m_device->GetEpoch() == m_epoch) {
        (void)m_device->DestroyTexture(texture);
    }
    texture = {};
}
void Hydration::DropPending() {
    Drop(m_pending);
    m_pendingGpuBytes = 0;
    m_ticket = {};
}
void Hydration::ReleaseDevice() {
    DropPending();
    Drop(m_visual);
    Drop(m_placeholder);
    m_displayedGpuBytes = 0;
    m_placeholderBytes = 0;
    m_displayed = {};
    m_device = nullptr;
}
bool Hydration::IsAcceptableCpu(LoadTicket ticket) const {
    if (m_assets.IsCurrent(ticket)) {
        return true;
    }
    // After device loss, allow restoring the already-committed visual from live CPU
    // bytes even if a subsequent reload failed, while rejecting superseded uploads.
    return !m_visual && m_committedCpu.sequence && ticket == m_committedCpu && m_assets.IsPublishedLive(ticket);
}
HydrationStats Hydration::Stats() const noexcept {
    const uint64_t current = m_placeholderBytes + m_displayedGpuBytes + m_pendingGpuBytes;
    return {m_placeholderBytes, m_displayedGpuBytes,  m_pendingGpuBytes, current,
            m_peakGpuBytes,     m_frameUploadedBytes, m_deferred,        m_lastShortfallBytes};
}
rhi::TextureHandle Hydration::Visual() const {
    if (!m_device || m_device->IsLost() || m_epoch != m_device->GetEpoch()) {
        return {};
    }
    return m_visual ? m_visual : m_placeholder;
}
Result<Hydration::Transfer> Hydration::Copy(rhi::IDevice& device, uint32_t width, uint32_t height,
                                            Span<const uint8_t> pixels) {
    if (pixels.Size() > device.GetUploadRing().FreeBytes()) {
        return Failure(ErrorCode::OutOfCapacity, "ring full");
    }
    rhi::TextureDesc tex{};
    tex.format = rhi::Format::RGBA8Unorm;
    tex.extent = {width, height, 1};
    tex.mipLevels = 1;
    tex.usage = rhi::TextureUsage::CopyDst | rhi::TextureUsage::Sampled;
    auto target = device.CreateTexture(tex);
    if (!target) {
        return target.GetError();
    }
    rhi::BufferDesc staging{};
    staging.size = pixels.Size();
    staging.usage = rhi::BufferUsage::CopySrc | rhi::BufferUsage::MapWrite;
    auto buffer = device.CreateBuffer(staging);
    if (!buffer) {
        (void)device.DestroyTexture(target.Value());
        return buffer.GetError();
    }
    auto submit = [this, &device, width, height, pixels, &buffer, &target]() -> Result<rhi::SubmissionToken> {
        rhi::CommandEncoder encoder;
        auto init = encoder.Initialize(device, m_allocator);
        if (!init) {
            return init.GetError();
        }
        rhi::BufferTextureCopy copy{};
        copy.buffer = buffer.Value();
        copy.texture = target.Value();
        copy.extent = {width, height, 1};
        copy.bytesPerRow = width * 4;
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
        auto write = device.WriteBuffer(buffer.Value(), 0, pixels);
        if (!write) {
            return write.GetError();
        }
        auto submitted = device.Submit(commands.Value());
        if (!submitted && !device.IsLost()) {
            // The reservation is attached to the next successful submission.
            // Retire it with an empty command stream after a rejected copy.
            rhi::CommandEncoder drain;
            if (drain.Initialize(device, m_allocator)) {
                auto empty = drain.Finish();
                if (empty) {
                    (void)device.Submit(empty.Value());
                }
            }
        }
        return submitted;
    };
    auto token = submit();
    (void)device.DestroyBuffer(buffer.Value());
    if (!token) {
        (void)device.DestroyTexture(target.Value());
        return token.GetError();
    }
    return Transfer{target.Value(), token.Value()};
}
Result<void> Hydration::Rebuild(rhi::IDevice& device) {
    if (device.IsLost()) {
        return Failure(ErrorCode::DeviceLost, "replacement lost");
    }
    if (m_device == &device && m_epoch == device.GetEpoch()) {
        return {};
    }
    constexpr uint8_t magenta[] = {255, 0, 255, 255};
    auto placeholder = Copy(device, 1, 1, {magenta, 4});
    if (!placeholder) {
        return placeholder.GetError();
    }
    ReleaseDevice();
    m_device = &device;
    m_epoch = device.GetEpoch();
    m_placeholder = placeholder.Value().texture;
    m_placeholderBytes = 4;
    if (m_placeholderBytes > m_peakGpuBytes) {
        m_peakGpuBytes = m_placeholderBytes;
    }
    m_queued = m_request.handle.IsValid();
    return {};
}
Result<VisualRequest> Hydration::RequestTexture(AssetKey key, Content content) {
    if (!Visual()) {
        return Failure(ErrorCode::DeviceLost, "attach device first");
    }
    if (m_request.handle.IsValid() && m_request.subscription.ticket.key != key) {
        return Failure(ErrorCode::InvalidArgument, "one asset per binding");
    }
    auto request = m_assets.Load<Texture>(key, content);
    if (!request) {
        return request.GetError();
    }
    auto pin = m_assets.Pin(request.Value().handle);
    if (!pin) {
        return pin.GetError();
    }
    m_pin = std::move(pin.Value());
    if (m_request.subscription.reader) {
        (void)m_assets.Cancel(m_request.subscription);
    }
    if (m_request.subscription.ticket != request.Value().subscription.ticket) {
        DropPending();
    }
    m_request = request.Value();
    m_queued = !m_visual || m_displayed != m_request.subscription.ticket || bool(m_pending);
    return VisualRequest{m_request, Visual()};
}
Result<void> Hydration::Cancel() {
    if (!m_request.handle.IsValid()) {
        return Failure(ErrorCode::InvalidState, "no request");
    }
    if (m_request.subscription.reader) {
        (void)m_assets.Cancel(m_request.subscription);
    }
    DropPending();
    m_queued = false;
    m_request = {};
    m_cpu = {};
    m_pin = {};
    m_displayed = {};
    m_committedCpu = {};
    Drop(m_visual);
    m_displayedGpuBytes = 0;
    return {};
}
Result<UploadTicket> Hydration::Upload() {
    if (!Visual()) {
        return Failure(ErrorCode::DeviceLost, "device epoch");
    }
    if (!m_queued) {
        return Failure(ErrorCode::InvalidState, "no queued texture");
    }
    if (m_pending) {
        // Another binding can supersede this upload without calling RequestTexture here.
        if (!IsAcceptableCpu(m_ticket.cpu)) {
            DropPending();
            return Failure(ErrorCode::StaleLease, "upload superseded");
        }
        return m_ticket;
    }
    auto lease = m_assets.Acquire(m_request.handle);
    if (!lease) {
        return lease.GetError();
    }
    auto ticket = lease.Value().Ticket();
    if (!IsAcceptableCpu(ticket) || ticket.key != m_request.subscription.ticket.key) {
        return Failure(ErrorCode::StaleLease, "version superseded");
    }
    m_cpu = std::move(lease.Value());
    auto bytes = m_cpu.Bytes();
    if (bytes.Size() < 8) {
        return Failure(ErrorCode::IncompatibleContent, "texture header");
    }
    const uint32_t w = bytes[4] + 256u * bytes[5];
    const uint32_t h = bytes[6] + 256u * bytes[7];
    const uint64_t pixelBytes = uint64_t(w) * uint64_t(h) * 4u;
    if (!w || !h || pixelBytes != bytes.Size() - 8) {
        return Failure(ErrorCode::IncompatibleContent, "texture dimensions");
    }
    const uint64_t ringFree = m_device->GetUploadRing().FreeBytes();
    if (pixelBytes > ringFree) {
        m_lastShortfallBytes = pixelBytes - ringFree;
        ++m_deferred;
        return Failure(ErrorCode::OutOfCapacity, "ring full");
    }
    if (m_budget.frameUploadBytes != UINT64_MAX) {
        const uint64_t frameFree =
            m_frameUploadedBytes < m_budget.frameUploadBytes ? (m_budget.frameUploadBytes - m_frameUploadedBytes) : 0u;
        if (pixelBytes > frameFree) {
            m_lastShortfallBytes = pixelBytes - frameFree;
            ++m_deferred;
            return Failure(ErrorCode::OutOfCapacity, "frame upload budget");
        }
    }
    const uint64_t currentGpu = m_placeholderBytes + m_displayedGpuBytes + m_pendingGpuBytes;
    if (m_budget.gpuResidencyBytes != UINT64_MAX) {
        const uint64_t gpuFree =
            currentGpu < m_budget.gpuResidencyBytes ? (m_budget.gpuResidencyBytes - currentGpu) : 0u;
        if (pixelBytes > gpuFree) {
            m_lastShortfallBytes = pixelBytes - gpuFree;
            ++m_deferred;
            return Failure(ErrorCode::OutOfCapacity, "gpu residency budget");
        }
    }
    auto transfer = Copy(*m_device, w, h, {bytes.Data() + 8, bytes.Size() - 8});
    if (!transfer) {
        if (transfer.Code() == ErrorCode::OutOfCapacity) {
            ++m_deferred;
        }
        return transfer.GetError();
    }
    m_lastShortfallBytes = 0;
    m_pending = transfer.Value().texture;
    m_pendingGpuBytes = pixelBytes;
    m_frameUploadedBytes += pixelBytes;
    const uint64_t totalGpu = m_placeholderBytes + m_displayedGpuBytes + m_pendingGpuBytes;
    if (totalGpu > m_peakGpuBytes) {
        m_peakGpuBytes = totalGpu;
    }
    m_ticket = {ticket, transfer.Value().token};
    return m_ticket;
}
Result<void> Hydration::Finish(UploadTicket t) {
    if (!Visual() || !m_pending || t.gpu.epoch != m_epoch || t != m_ticket) {
        return Failure(ErrorCode::StaleLease, "upload identity");
    }
    if (!IsAcceptableCpu(t.cpu)) {
        DropPending();
        return Failure(ErrorCode::StaleLease, "upload superseded");
    }
    if (!m_device->IsComplete(t.gpu)) {
        return Failure(ErrorCode::InvalidState, "upload pending");
    }
    Drop(m_visual);
    m_displayed = t.cpu;
    m_committedCpu = t.cpu;
    m_visual = m_pending;
    m_displayedGpuBytes = m_pendingGpuBytes;
    m_pending = {};
    m_pendingGpuBytes = 0;
    m_ticket = {};
    m_queued = false;
    return {};
}
} // namespace nova::asset

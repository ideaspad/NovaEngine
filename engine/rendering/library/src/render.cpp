#include "graphics_internal.hpp"

namespace nova::graphics::detail {
namespace {
constexpr size_t kBatchBytes = rhi::CommandRecordStride(sizeof(rhi::CommandSetBindGroupPayload)) +
                               rhi::CommandRecordStride(sizeof(rhi::CommandSetScissorPayload)) +
                               rhi::CommandRecordStride(sizeof(rhi::CommandDrawPayload));
constexpr size_t kPassBytes = rhi::CommandRecordStride(sizeof(rhi::CommandBeginRenderPassPayload)) +
                              rhi::CommandRecordStride(sizeof(rhi::CommandSetPipelinePayload)) +
                              rhi::CommandRecordStride(sizeof(rhi::CommandSetViewportPayload)) +
                              rhi::CommandRecordStride(sizeof(rhi::CommandSetVertexBufferPayload)) +
                              rhi::CommandRecordStride(sizeof(rhi::CommandEndRenderPassPayload));

bool SameBatch(const Quad& a, const Quad& b) noexcept {
    return a.run == b.run && a.texture == b.texture && a.clip.x == b.clip.x && a.clip.y == b.clip.y &&
           a.clip.width == b.clip.width && a.clip.height == b.clip.height;
}

Transient* ReserveSlot(Display& display) noexcept {
    auto& slots = display.transient;
    for (Transient& slot : slots) {
        if (!slot.buffer.IsValid() && !slot.quarantined) {
            return &slot;
        }
    }
    const size_t used = slots.Size();
    const size_t limit = display.limits.images;
    if (used >= limit) {
        return nullptr;
    }
    if (used == slots.Capacity()) {
        const size_t capacity = used >= limit / 2 ? limit : used * 2 + 1;
        if (!slots.Reserve(capacity)) {
            return nullptr;
        }
    }
    return slots.TryEmplaceBack() ? &slots[used] : nullptr;
}

Status BufferStatus(ErrorCode code) noexcept {
    switch (code) {
        case ErrorCode::Ok:
            return Status::Ok;
        case ErrorCode::OutOfCapacity:
        case ErrorCode::OutOfMemory:
            return Status::Capacity;
        case ErrorCode::DeviceLost:
        case ErrorCode::SurfaceLost:
            return Status::Unavailable;
        default:
            return Status::Failed;
    }
}

Status UploadVertices(Display& display, Packet& packet, const Transient& slot) noexcept {
    auto& data = packet.vertices;
#if defined(NOVA_GRAPHICS_METAL) || defined(NOVA_GRAPHICS_DIRECT)
    const bool capture = slot.bytes > data.Size() * sizeof(QuadVertices);
    if (capture) {
        // Include the capture copy in the same direct write. Never keep it for Redraw.
        const float width = static_cast<float>(display.surface.width);
        const float height = static_cast<float>(display.surface.height);
#if defined(NOVA_GRAPHICS_DIRECT)
        // At client pixel x the unshifted coordinate is (x + 0.5) * divisor.
        // Centre it on the first texel of the cell before the shader floors it.
        const float offset = (1.f - static_cast<float>(display.backend.clientDivisor)) * 0.5f;
#endif
        constexpr uint32_t corners[kVertices]{0, 1, 2, 2, 1, 3};
        QuadVertices copy{};
        for (uint32_t i = 0; i < kVertices; ++i) {
            const uint32_t index = corners[i];
            const bool right = (index & 1u) != 0;
            const bool bottom = (index & 2u) != 0;
            copy.data[i] = {right ? 1.f : -1.f, bottom ? -1.f : 1.f, right ? width : 0.f,
                            bottom ? height : 0.f, {1, 1, 1, 1}, {0, 0, width - 1, height - 1}};
#if defined(NOVA_GRAPHICS_DIRECT)
            copy.data[i].u += offset;
            copy.data[i].v += offset;
#endif
        }
        if (!data.TryPushBack(copy)) {
            return Status::Capacity;
        }
    }
#endif
    const size_t bytes = data.Size() * sizeof(QuadVertices);
    const Span<const uint8_t> span(reinterpret_cast<const uint8_t*>(data.Data()), bytes);
    const auto status = BufferStatus(display.backend.gpu->WriteBuffer(slot.buffer, 0, span).Code());
#if defined(NOVA_GRAPHICS_METAL) || defined(NOVA_GRAPHICS_DIRECT)
    if (capture) {
        data.PopBack();
    }
#endif
    return status;
}

bool DrawRuns(const Display& display, const Packet& packet, rhi::CommandEncoder& encoder,
              rhi::BufferHandle buffer) noexcept {
    const float width = static_cast<float>(display.surface.width);
    const float height = static_cast<float>(display.surface.height);
    if (encoder.SetPipeline(display.pipeline.raster).IsErr() ||
        encoder.SetViewport({0, 0, width, height, 0, 1}).IsErr() || encoder.SetVertexBuffer(0, buffer).IsErr()) {
        return false;
    }
    // Only adjacent records can coalesce. Reordering would change alpha blending.
    uint32_t first = 0;
    while (first < packet.quads.Size()) {
        const Quad& quad = packet.quads[first];
        uint32_t end = first + 1;
        while (end < packet.quads.Size() && SameBatch(quad, packet.quads[end])) {
            ++end;
        }
        const Rect& clip = quad.clip;
        const rhi::Rect2D area{static_cast<int32_t>(clip.x), static_cast<int32_t>(clip.y), clip.width, clip.height};
        if (encoder.SetScissor(area).IsErr() || encoder.SetBindGroup(0, display.images[quad.texture].group).IsErr() ||
            encoder.Draw((end - first) * kVertices, 1, first * kVertices).IsErr()) {
            return false;
        }
        first = end;
    }
    return true;
}

Status Encode(Display& display, Packet& packet, Transient* slot, uint32_t batches, bool capture,
              rhi::SwapchainImage& target, rhi::CommandBuffer& commands) noexcept {
    const size_t vertexCount = (packet.quads.Size() + capture) * kVertices;
    rhi::CommandEncoderDescriptor desc{};
    desc.arenaCapacityBytes = kPassBytes + batches * kBatchBytes;
    desc.commandLimit = 5 + 3 * batches;
#if defined(NOVA_GRAPHICS_METAL) || defined(NOVA_GRAPHICS_DIRECT)
    if (capture) {
        desc.arenaCapacityBytes += kPassBytes + kBatchBytes;
        desc.commandLimit += 8;
    }
#endif
    rhi::CommandEncoder encoder;
    if (encoder.Initialize(*display.backend.gpu, display.heap.Context(), desc).IsErr()) {
        return Status::Capacity;
    }
    if (slot) {
        rhi::BufferDesc vertices{};
        vertices.usage = rhi::BufferUsage::Vertex | rhi::BufferUsage::CopyDst;
        vertices.memory = rhi::MemoryType::CPUToGPU;
        vertices.size = vertexCount * sizeof(Vertex);
        const auto buffer = display.backend.gpu->CreateBuffer(vertices);
        if (buffer.IsErr()) {
            return BufferStatus(buffer.Code());
        }
        *slot = {buffer.Value(), vertices.size};
        // Include short-lived allocations even if target acquisition or encoding fails.
        Stats& stats = display.stats;
        stats.vertexBytes += vertices.size;
        if (stats.vertexBytes > stats.peakVertexBytes) {
            stats.peakVertexBytes = stats.vertexBytes;
        }
    }
    // The backend keeps an acquired but unpresented target for retry or shutdown.
    const Status acquired = AcquireTarget(display.backend, target);
    if (acquired != Status::Ok) {
        return acquired;
    }
    rhi::RenderPassColorAttachment color{};
    color.view = target.view;
#if defined(NOVA_GRAPHICS_METAL) || defined(NOVA_GRAPHICS_DIRECT)
    if (capture) {
        color.view = display.backend.capture.view;
    }
#endif
    color.clearValue = {0, 0, 0, 1};
    rhi::RenderPassDesc pass{};
    pass.colorAttachments = Span<const rhi::RenderPassColorAttachment>(&color, 1);
    if (encoder.BeginRenderPass(pass).IsErr() || (batches && !DrawRuns(display, packet, encoder, slot->buffer)) ||
        encoder.EndRenderPass().IsErr()) {
        return Status::Failed;
    }
#if defined(NOVA_GRAPHICS_METAL) || defined(NOVA_GRAPHICS_DIRECT)
    if (capture) {
        // One submission. End the offscreen pass before sampling its stored
        // RGBA8 color into the drawable without blending.
        const auto& source = display.backend.capture;
        auto width = display.surface.width;
        auto height = display.surface.height;
#if defined(NOVA_GRAPHICS_DIRECT)
        width /= display.backend.clientDivisor;
        height /= display.backend.clientDivisor;
#endif
        const auto first = static_cast<uint32_t>(vertexCount - kVertices);
        color.view = target.view;
        if (encoder.BeginRenderPass(pass).IsErr() || encoder.SetPipeline(source.copy).IsErr() ||
            encoder.SetViewport({0, 0, static_cast<float>(width), static_cast<float>(height), 0, 1}).IsErr() ||
            encoder.SetVertexBuffer(0, slot->buffer).IsErr() || encoder.SetScissor({0, 0, width, height}).IsErr() ||
            encoder.SetBindGroup(0, source.group).IsErr() || encoder.Draw(kVertices, 1, first).IsErr() ||
            encoder.EndRenderPass().IsErr()) {
            return Status::Failed;
        }
    }
#endif
    if (encoder.FinishInto(commands).IsErr()) {
        return Status::Failed;
    }
    // A direct write can reserve upload storage until the next submission.
    // Only consume it once the target and the entire command buffer are valid.
    return slot ? UploadVertices(display, packet, *slot) : Status::Ok;
}
} // namespace

Status Render(Display& display, Packet& packet, Pixels pixels, Receipt& receipt) noexcept {
    const auto& quads = packet.quads;
    if (quads.Size() != packet.vertices.Size()) {
        return Status::Invalid;
    }
    if (quads.Size() > display.limits.records || quads.Size() > UINT32_MAX / kVertices ||
        quads.Size() > SIZE_MAX / (sizeof(Vertex) * kVertices) ||
        quads.Size() > (SIZE_MAX - kPassBytes) / kBatchBytes) {
        return Status::Capacity;
    }
    uint32_t batches = 0;
    for (size_t i = 0; i < quads.Size(); ++i) {
        const Quad& quad = quads[i];
        if (quad.texture >= display.images.Size() || display.images[quad.texture].pool != Pool::Current ||
            display.images[quad.texture].quarantined) {
            return Status::Stale;
        }
        if (!i || !SameBatch(quads[i - 1], quad)) {
            ++batches;
        }
    }
#if defined(NOVA_GRAPHICS_METAL) || defined(NOVA_GRAPHICS_DIRECT)
#if defined(NOVA_GRAPHICS_DIRECT)
    const bool capture = display.backend.clientDivisor > 1;
#else
    const bool capture = pixels.rgba != nullptr;
#endif
    if (capture) {
        if (quads.Size() >= UINT32_MAX / kVertices || quads.Size() >= SIZE_MAX / (sizeof(Vertex) * kVertices) ||
            quads.Size() >= (SIZE_MAX - 2 * kPassBytes) / kBatchBytes) {
            return Status::Capacity;
        }
        const Status prepared = PrepareCopyTarget(display);
        if (prepared != Status::Ok) {
            return prepared;
        }
    }
#else
    constexpr bool capture = false;
#endif
    Transient* slot = batches || capture ? ReserveSlot(display) : nullptr;
    if ((batches || capture) && !slot) {
        return Status::Capacity;
    }
    rhi::SwapchainImage target{};
    rhi::CommandBuffer commands;
    auto& gpu = *display.backend.gpu;
    const Status encoded = Encode(display, packet, slot, batches, capture, target, commands);
    if (encoded != Status::Ok) {
        // No submission. A failed destroy stays in the table for the owner poll.
        if (slot && slot->buffer.IsValid() && gpu.DestroyBuffer(slot->buffer).IsOk()) {
            display.stats.vertexBytes -= slot->bytes;
            *slot = {};
        }
        return encoded;
    }
    const auto submitted = gpu.Submit(commands);
    if (submitted.IsErr() || !submitted.Value().MatchesEpoch(gpu.GetEpoch())) {
        // The driver may have consumed some commands. Earlier upload tickets
        // cannot establish completion of this submission.
        if (slot) {
            slot->quarantined = true;
        }
        for (const Quad& quad : quads) {
            display.images[quad.texture].quarantined = true;
        }
        display.stats.state = State::Quarantined;
        return Status::Failed;
    }
    const rhi::SubmissionToken ticket = submitted.Value();
    if (slot) {
        slot->token = ticket;
    }
    for (const Quad& quad : quads) {
        display.images[quad.texture].last = ticket;
    }
    ++display.stats.submitted;
    receipt.drawCalls = batches;
    receipt.token = {display.runtime, display.stats.device, ticket.epoch, ticket.value};
#if defined(NOVA_GRAPHICS_METAL)
    receipt.readback = capture ? ReadPixels(display.backend, target, pixels, ticket) : Status::Unavailable;
#else
    receipt.readback = pixels.rgba || pixels.bytes ? ReadPixels(display.backend, target, pixels) : Status::Unavailable;
#endif
    receipt.present = PresentTarget(display.backend, target, ticket);
    if (receipt.present == Status::Ok) {
        ++display.stats.presented;
    }
    return Status::Ok;
}
} // namespace nova::graphics::detail

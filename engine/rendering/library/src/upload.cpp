#include "graphics_internal.hpp"

namespace nova::graphics::detail {
namespace {

rr::Result Failure(Display& display, const Image& image, ErrorCode error) noexcept {
    const bool capacity = error == ErrorCode::OutOfMemory || error == ErrorCode::OutOfCapacity;
    display.stats.lastError = capacity ? Status::Capacity : Status::Failed;
    return {display.stats.lastError, capacity ? rr::Fault::Memory : rr::Fault::Block, rr::File::None, image.guid};
}

rr::Result Quarantine(Display& display, Image& image) noexcept {
    image.quarantined = true;
    display.stats.state = State::Quarantined;
    return Failure(display, image, ErrorCode::InternalError);
}

// Roll back only before Submit. If the device refuses destruction, the
// remaining handles stay attached to this slot until device teardown.
rr::Result Rollback(Display& display, Image& image, ErrorCode error) noexcept {
    rhi::IDevice& gpu = *display.backend.gpu;
    if (image.staging) {
        if (gpu.DestroyBuffer(image.staging).IsErr()) {
            return Quarantine(display, image);
        }
        image.staging = {};
    }
    if (image.group) {
        if (gpu.DestroyBindGroup(image.group).IsErr()) {
            return Quarantine(display, image);
        }
        image.group = {};
    }
    if (image.view) {
        if (gpu.DestroyTextureView(image.view).IsErr()) {
            return Quarantine(display, image);
        }
        image.view = {};
    }
    if (image.texture) {
        if (gpu.DestroyTexture(image.texture).IsErr()) {
            return Quarantine(display, image);
        }
        image.texture = {};
    }
    return Failure(display, image, error);
}

ErrorCode Allocate(Display& display, Image& image, rhi::Extent3D extent) noexcept {
    rhi::IDevice& gpu = *display.backend.gpu;
    rhi::TextureDesc desc{};
    desc.format = rhi::Format::RGBA8Unorm;
    desc.extent = extent;
    desc.mipLevels = 1;
    desc.usage = rhi::TextureUsage::Sampled | rhi::TextureUsage::CopyDst;
    const auto texture = gpu.CreateTexture(desc);
    if (texture.IsErr()) {
        return texture.Code();
    }
    image.texture = texture.Value();
    const auto view = gpu.CreateTextureView(image.texture, {});
    if (view.IsErr()) {
        return view.Code();
    }
    image.view = view.Value();
    const Pipeline& pipeline = display.pipeline;
    const rhi::BindGroupEntry entries[] = {{0, rhi::BindGroupResource::FromTextureView(image.view)},
                                           {1, rhi::BindGroupResource::FromSampler(pipeline.sampler)}};
    const size_t count = pipeline.sampler ? 2 : 1;
    const auto group = gpu.CreateBindGroup({{}, pipeline.layout, {entries, count}});
    if (group.IsErr()) {
        return group.Code();
    }
    image.group = group.Value();
    const auto staging = gpu.CreateBuffer(
        {{}, rhi::BufferUsage::CopySrc | rhi::BufferUsage::CopyDst, rhi::MemoryType::CPUToGPU, image.bytes});
    if (staging.IsErr()) {
        return staging.Code();
    }
    image.staging = staging.Value();
    return ErrorCode::Ok;
}

ErrorCode Encode(Display& display, const Image& image, const rr::View& view, rhi::CommandBuffer& commands) noexcept {
    rhi::IDevice& gpu = *display.backend.gpu;
    rhi::CommandEncoder encoder;
    constexpr size_t bytes = rhi::CommandRecordStride(sizeof(rhi::CommandCopyBufferToTexturePayload));
    const auto initialized = encoder.Initialize(gpu, display.heap.Context(), {{}, bytes, 1});
    if (initialized.IsErr()) {
        return initialized.Code();
    }
    rhi::BufferTextureCopy copy{};
    copy.buffer = image.staging;
    copy.texture = image.texture;
    copy.bytesPerRow = view.width * 4;
    copy.rowsPerImage = view.height;
    copy.extent = {view.width, view.height, 1};
#if defined(NOVA_GRAPHICS_TESTS)
    if (display.rejectUpload && --display.rejectUpload == 0) {
        // A zero pitch is valid for a single row. Use a positive short row.
        --copy.bytesPerRow;
    }
#endif
    const auto encoded = encoder.CopyBufferToTexture(copy);
    if (encoded.IsErr()) {
        return encoded.Code();
    }
    const auto finished = encoder.FinishInto(commands);
    if (finished.IsErr()) {
        return finished.Code();
    }
    // Write only after the copy has passed validation. Failed encoding
    // cannot consume staging ring space awaiting a future submission.
    return gpu.WriteBuffer(image.staging, 0, {view.pixels, static_cast<size_t>(image.bytes)}).Code();
}

} // namespace

rr::Result Upload(Display& display, Image& image, const rd::TextureImage& source) noexcept {
    // A slice changes sampling only. The immutable source provides the
    // complete, tightly packed RGBA8 image starting at pixels.
    const rr::View& view = source.view;
    if (image.texture || image.view || image.group || image.staging || image.quarantined || !display.backend.gpu ||
        !view.pixels || !view.width || !view.height || view.width > UINT32_MAX / 4 ||
        image.bytes != uint64_t(view.width) * 4 * view.height || image.bytes > view.bytes) {
        return Failure(display, image, ErrorCode::InvalidArgument);
    }
    const ErrorCode allocated = Allocate(display, image, {view.width, view.height, 1});
    if (allocated != ErrorCode::Ok) {
        return Rollback(display, image, allocated);
    }
    rhi::CommandBuffer commands;
    const ErrorCode encoded = Encode(display, image, view, commands);
    if (encoded != ErrorCode::Ok) {
        return Rollback(display, image, encoded);
    }
    rhi::IDevice& gpu = *display.backend.gpu;
    const auto submitted = gpu.Submit(commands);
    if (submitted.IsErr() || !submitted.Value().MatchesEpoch(gpu.GetEpoch())) {
        // Submit can fail after native work started. Never recycle an
        // unproven buffer, texture or binding on the same device.
        return Quarantine(display, image);
    }
    image.upload = image.last = submitted.Value();
    Stats& stats = display.stats;
    if (stats.uploads != UINT64_MAX) {
        ++stats.uploads;
    }
    stats.uploaded = image.bytes > UINT64_MAX - stats.uploaded ? UINT64_MAX : stats.uploaded + image.bytes;
    return {};
}

} // namespace nova::graphics::detail

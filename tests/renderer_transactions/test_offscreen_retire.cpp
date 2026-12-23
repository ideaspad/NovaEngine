#include "backends/null/null_device.hpp"
#include "memory/allocator.hpp"
#include "renderer_2d.hpp"
#include "rhi.hpp"

#include <stdio.h>

namespace {
using namespace nova;
using namespace nova::rhi;
using namespace nova::runtime2d;

#define EXPECT(x)                                                        \
    do {                                                                 \
        if (!(x)) {                                                      \
            fprintf(stderr, "FAIL line %d %s\n", __LINE__, #x);         \
            return false;                                                \
        }                                                                \
    } while (0)

bool Run(AllocatorContext a, bool stopEarly, bool transfer = false) {
    DeviceDesc desc{};
    desc.backend = BackendType::Null;
    desc.uploadRingBytes = 8u * 1024u * 1024u;
    auto dev = NullDevice::Create(a, desc);
    EXPECT(dev);
    auto& d = *dev.Value();
    Renderer2D renderer;
    Renderer2DConfig config{};
    config.device = &d;
    config.allocator = a;
    config.width = config.height = 32;
    EXPECT(renderer.Initialize(config));
    render::Graphics2D graphics;
    render::Batcher2D batcher;
    EXPECT(graphics.Initialize(a, 16u, 16u, 16u));
    EXPECT(batcher.Initialize(a, 16u, 16u, 16u));
    renderer.ConfigureGraphics(graphics);
    TextureDesc td{};
    td.extent = {32u, 32u, 1u};
    td.format = Format::RGBA8Unorm;
    td.usage = TextureUsage::ColorAttachment | TextureUsage::Sampled;
    auto target = d.CreateTexture(td);
    EXPECT(target);
    const uint8_t pixel[]{4u, 5u, 6u, 255u};
    EXPECT(renderer.RegisterProjectTextureRGBA8(1u, 1u, 1u, {pixel, 4u}, false));
    const TextureHandle project = renderer.ResolveProjectTexture(1u);
    const auto record = [&](TextureHandle output, TextureHandle sample, bool discard) {
        graphics.BeginFrame();
        const Rect2 rect(Vec2(0, 0), Vec2(1, 1));
        const auto image = graphics.DrawImage(sample, rect, rect, 0, 0, 0xffffffffu);
        if (!image) return image;
        const auto rendered = renderer.PrepareOffscreenTarget(output, 32u, 32u, Mat3::Identity(),
                                                             {0, 0, 32u, 32u}, {}, graphics, batcher);
        if (discard) renderer.DiscardPreparedOffscreenTargets();
        return rendered;
    };
    const auto prepare = [&](TextureHandle sample) { return record(target.Value(), sample, true); };

    // Four attachments, no external sampling cache. Invalidation must release
    // only the chosen view and leave a prepared prefix pinned until discarded.
    TextureHandle worldTargets[4]{};
    const auto beforeResize = d.TextureRetirements();
    EXPECT(renderer.Resize(48u, 48u));
    EXPECT(d.TextureRetirements().reclaimedTextures == beforeResize.reclaimedTextures + 1u);
    EXPECT(d.TextureRetirements().reclaimedViews == beforeResize.reclaimedViews + 1u);
    const auto initialViews = d.LiveTextureViewCount();
    const auto initialRetired = d.TextureRetirements().reclaimedTextures;
    for (auto& h : worldTargets) {
        const auto t = d.CreateTexture(td);
        EXPECT(t);
        h = t.Value();
        EXPECT(record(h, project, true));
    }
    EXPECT(renderer.ExternalViewStats().activeCount == 0u);
    EXPECT(d.LiveTextureViewCount() == initialViews + 4u);
    EXPECT(record(worldTargets[1], project, false));
    renderer.InvalidateExternalTextureView(worldTargets[1]);
    EXPECT(d.DestroyTexture(worldTargets[1]).Code() == ErrorCode::InvalidState);
    renderer.DiscardPreparedOffscreenTargets();
    for (uint32_t i = 0u; i < 4u; ++i) {
        renderer.InvalidateExternalTextureView(worldTargets[i]);
        EXPECT(d.DestroyTexture(worldTargets[i]));
        EXPECT(d.LiveTextureViewCount() == initialViews + 3u - i);
    }
    EXPECT(d.TextureRetirements().reclaimedTextures == initialRetired);

    // Keep the project texture as the oldest of 64 distinct offscreen bind groups.
    // Discarding the prefix retains the cache without submitting a draw.
    EXPECT(prepare(project));
    TextureHandle extra[64]{};
    td.usage = TextureUsage::Sampled;
    for (size_t i = 0; i < 64u; ++i) {
        // In the transfer case, one texture has independent sampling and attachment views.
        td.usage = (transfer && i == 0u) ? TextureUsage::Sampled | TextureUsage::ColorAttachment
                                         : TextureUsage::Sampled;
        const auto t = d.CreateTexture(td);
        EXPECT(t);
        extra[i] = t.Value();
        if (transfer && i == 0u) EXPECT(record(extra[i], project, true));
        if (i < 63u) EXPECT(prepare(extra[i]));
    }
    const auto liveGroups = d.LiveBindGroupCount();
    EXPECT(liveGroups >= 64u);
    // Occupy all deferred-deletion slots behind a single incomplete token.
    BufferDesc bd{};
    bd.size = 32u;
    bd.usage = BufferUsage::CopySrc | BufferUsage::CopyDst;
    BufferHandle fill[256]{};
    for (auto& h : fill) {
        const auto b = d.CreateBuffer(bd);
        EXPECT(b);
        h = b.Value();
    }
    CommandEncoder encoder;
    CommandEncoderDescriptor ec{};
    ec.arenaCapacityBytes = 8192u;
    EXPECT(encoder.Initialize(d, a, ec));
    EXPECT(encoder.CopyBufferToBuffer(fill[0], 0, fill[1], 0, 16));
    const auto command = encoder.Finish();
    EXPECT(command);
    const auto submission = d.Submit(command.Value());
    EXPECT(submission);
    for (auto h : fill) EXPECT(d.DestroyBuffer(h));
    EXPECT(d.PendingDeferredCount() == 256u);

    // LRU eviction must fail explicitly without dropping a live handle.
    for (size_t i = 0; i < 3; ++i) {
        EXPECT(prepare(extra[63]).Code() == ErrorCode::OutOfCapacity);
        EXPECT(d.LiveBindGroupCount() == liveGroups);
    }
    // Removing the project entry retires its group. Further failed retries
    // must keep its owned view and the parent live, without forcing WaitIdle.
    EXPECT(renderer.UnregisterProjectTexture(1u));
    for (size_t i = 0; i < 3; ++i) {
        EXPECT(prepare(extra[63]).Code() == ErrorCode::OutOfCapacity);
        EXPECT(d.LiveBindGroupCount() == liveGroups);
        EXPECT(d.TextureRetirements().pendingViews == 1u);
        EXPECT(d.TextureRetirements().pendingTextures == 1u);
        EXPECT(d.GetTextureDesc(project));
    }
    // A full queue rejects attachment invalidation. The parent and its
    // original slot remain available to their owners for an explicit retry.
    const auto heldViews = d.LiveTextureViewCount();
    for (size_t i = 0; i < 3; ++i) {
        renderer.InvalidateExternalTextureView(target.Value());
        EXPECT(d.DestroyTexture(target.Value()).Code() == ErrorCode::InvalidState);
        EXPECT(d.LiveTextureViewCount() == heldViews);
        EXPECT(d.GetTextureDesc(target.Value()));
    }

    if (transfer) {
        renderer.InvalidateExternalTextureView(extra[0]);
        EXPECT(d.RetireOffscreenTexture(extra[0]));
        EXPECT(d.RetireOffscreenTexture(extra[0]).Code() == ErrorCode::InvalidState);
        EXPECT(d.TextureRetirements().pendingTextures == 2u);
    }
    EXPECT(!d.IsComplete(submission.Value()));
    if (!stopEarly) {
        d.CompleteAllSubmissions();
        const auto beforeRetry = d.LiveTextureViewCount();
        renderer.InvalidateExternalTextureView(target.Value());
        EXPECT(d.LiveTextureViewCount() + 1u == beforeRetry);
        EXPECT(d.GetTextureDesc(target.Value()));
        EXPECT(prepare(extra[63]));
        d.CollectGarbage();
        if (transfer) {
            EXPECT(!d.GetTextureDesc(extra[0]));
            EXPECT(!d.TextureRetirements().pendingTextures);
            const auto replacement = d.CreateTexture(td);
            EXPECT(replacement);
            extra[0] = replacement.Value();
            EXPECT(prepare(extra[0]));
        }
        EXPECT(d.LiveBindGroupCount() == liveGroups);
        EXPECT(d.TextureRetirements().pendingViews == 0u);
        EXPECT(!d.GetTextureDesc(project));
    }
    // Shutdown must drain the same cache even before another frame is prepared.
    renderer.Shutdown();
    renderer.Shutdown();
    EXPECT(d.WaitIdle());
    EXPECT(d.LiveBindGroupCount() == 0u);
    EXPECT(!d.TextureRetirements().pendingTextures && !d.TextureRetirements().pendingViews);
    EXPECT(!d.GetTextureDesc(project));
    for (auto h : extra) EXPECT(d.DestroyTexture(h));
    EXPECT(d.DestroyTexture(target.Value()));
    EXPECT(d.WaitIdle());
    EXPECT(d.Stats().liveResources == 0u && d.PendingDeferredCount() == 0u);
    return true;
}

#undef EXPECT
} // namespace

int main() {
    nova::HeapAllocator heap;
    if (!Run(heap.Context(), false) || !Run(heap.Context(), true)) return 1;
    if (!Run(heap.Context(), false, true)) return 1;
    if (heap.ActiveCount() || heap.ActiveBytes()) return 2;
    puts("PASS offscreen 64 groups, 256 full, 3 eviction refusals, 3 retry refusals, recovery, shutdown, zero leaks");
    return 0;
}

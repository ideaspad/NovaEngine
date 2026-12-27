#include "suite.hpp"

#include <string.h>

namespace check {
namespace {
struct Tile {
    r::Key key;
    uint32_t x;
    uint32_t width;
    uint32_t height;
    uint32_t rgba[6];
    uint32_t changedIndex;
    uint32_t replacement;
};

// Independent source texels, row-major and prior to straight alpha blending.
// Both slices start on row 1. Local id zero is a slice, not the entire image.
constexpr Tile kTiles[] = {
    {kBlade, 1, 3, 2, {0xf3290dff, 0x1b539580, 0x91dd2140, 0x2311df01, 0x7f034f00, 0x29bfadfe}, 0, 0x0de965ff},
    {{kBlade.guid, 0, 1, r::Kind::Texture},
     4,
     2,
     3,
     {0x478561ff, 0xfb2fcb20, 0xa137d5c0, 0x2fd56dff, 0xa951097f, 0x13cfc500},
     3,
     0xd75d2fff},
};

uint32_t Texel(const Tile& tile, uint32_t x, uint32_t y, bool changed) noexcept {
    const uint32_t i = y * tile.width + x;
    return changed && i == tile.changedIndex ? tile.replacement : tile.rgba[i];
}

bool OverBlack(uint32_t actual, uint32_t source) noexcept {
    const uint32_t alpha = source & 255u;
    if (alpha == 0 || alpha == 255) {
        return actual == (alpha ? source : kBlack);
    }
    // Blending over opaque black preserves alpha. Allow one UNORM step for
    // rounding the RGB products on different hardware.
    if ((actual & 255u) != 255u) {
        return false;
    }
    for (uint32_t shift = 8; shift <= 24; shift += 8) {
        const uint32_t expected = (((source >> shift) & 255u) * alpha + 127u) / 255u;
        const uint32_t channel = (actual >> shift) & 255u;
        if (channel > expected + 1 || channel + 1 < expected) {
            return false;
        }
    }
    return true;
}

bool Sample(const Suite& s, uint32_t x, uint32_t y, uint32_t source) noexcept {
    const uint32_t actual = s.Pixel(x, y);
    if (OverBlack(actual, source)) {
        return true;
    }
    fprintf(stderr, "atlas pixel=(%u,%u) source=%08x over black actual=%08x\n", x, y, source, actual);
    return false;
}

bool Pixels(const Suite& s, bool changed) noexcept {
    for (uint32_t i = 0; i < 2; ++i) {
        const Tile& tile = kTiles[i];
        for (uint32_t y = 0; y < 16; ++y) {
            const uint32_t row = (2 * y + 1) * tile.height / 32;
            const uint32_t column = (2 * y + 1) * tile.width / 32;
            for (uint32_t x = 0; x < 16; ++x) {
                const uint32_t u = (2 * x + 1) * tile.width / 32;
                NOVA_CHECK(Sample(s, i * 16 + x, y, Texel(tile, u, row, changed)));
            }
            // The leftmost covered center lies exactly on the mirrored edge.
            // Its interpolated coordinate is the exclusive end of the slice.
            const uint32_t edge = 32 + i * 16;
            NOVA_CHECK(Sample(s, edge, y, Texel(tile, tile.width - 1, row, changed)));
            NOVA_CHECK(Sample(s, edge, 16 + y, Texel(tile, column, tile.height - 1, changed)));
            NOVA_CHECK(Sample(s, edge + 15, y, Texel(tile, 0, row, changed)));
            NOVA_CHECK(Sample(s, edge + 15, 16 + y, Texel(tile, column, 0, changed)));
        }
    }
    NOVA_CHECK(Sample(s, 0, 16, kBlack) && Sample(s, 31, 31, kBlack));
    return true;
}

bool Submit(Suite& s) noexcept {
    w::DirectDraw rows[6]{};
    g::BatchItem items[6]{};
    for (uint32_t i = 0; i < 2; ++i) {
        const Tile& tile = kTiles[i];
        r::Lease& lease = s.leases[i];
        NOVA_CHECK(r::AcquireBatch(s.Assets(), s.batches[i], lease).status == Status::Ok);
        NOVA_CHECK(lease.key == tile.key && lease.version == s.current.version);
        r::View image{};
        NOVA_CHECK(r::Read(s.Assets(), lease, image).status == Status::Ok);
        NOVA_CHECK(image.pixels && image.width == 7 && image.height == 5 && image.x == tile.x && image.y == 1);
        NOVA_CHECK(image.sliceWidth == tile.width && image.sliceHeight == tile.height);
        w::Binding binding{};
        binding.key = {tile.key.guid, tile.key.localId, tile.key.hasLocalId, tile.key.variant};
        binding.version.runtime = lease.version.runtime;
        binding.version.mount = lease.version.mount;
        binding.version.device = lease.version.device;
        memcpy(binding.version.revision, lease.version.revision.bytes, sizeof(binding.version.revision));
        binding.lease = lease.serial;
        const float left = static_cast<float>(i * 16);
        rows[i] = {{16, 0, left, 0, 16, 0}, binding};
        rows[2 + i] = {{-16, 0, left + 48.5f, 0, 16, 0}, binding};
        // Rotate the texture so its bottom edge also maps to a left edge.
        // This tests the vertical bound without relying on horizontal fill rules.
        rows[4 + i] = {{0, -16, left + 48.5f, 16, 0, 16}, binding};
        for (uint32_t item = i; item < 6; item += 2) {
            items[item] = {0, 0, item, s.batches[i]};
        }
    }
    const w::DrawSpan span{{}, {}, rows, 6};
    const w::DrawView view{1, 1, 1, 0, &span, 1, 2};
    return s.Draw(&view, 1, {nullptr, 0, items, 6});
}

bool DrawAtlas(Suite& s) noexcept {
    const bool submitted = Submit(s);
    bool released = true;
    for (uint32_t i = 0; i < 2; ++i) {
        if (s.leases[i].serial && r::Release(s.Assets(), s.leases[i]).status != Status::Ok) {
            released = false;
        }
    }
    return submitted && released;
}

bool Capture(Suite& s, uint32_t index) noexcept {
    NOVA_CHECK(s.Frame(2, true, DrawAtlas));
    const g::Receipt& drawn = s.receipt;
    NOVA_CHECK(drawn.frame == s.frame && drawn.submission == s.submissions && drawn.records == 6 && !drawn.redrawn);
    NOVA_CHECK(drawn.readback == Status::Ok && drawn.present == Status::Ok && drawn.width == kWidth &&
               drawn.height == kHeight);
    NOVA_CHECK(drawn.mount.version == s.current.version && drawn.mount.delivery == s.inputs[index].delivery);
    NOVA_CHECK(Pixels(s, index == 1));
    for (uint32_t i = 0; i < 2; ++i) {
        nova::FrameToken first{};
        NOVA_CHECK(g::First(s.Screen(), s.batches[i], kTiles[i].key, first) == Status::Ok && first == s.frame);
        NOVA_CHECK(g::First(s.Screen(), s.batches[i], kTiles[1 - i].key, first) == Status::Unavailable);
    }
    return true;
}
} // namespace

bool Atlas(Suite& s) noexcept {
    if (s.stage == 0) {
        NOVA_CHECK(s.count == 2);
        for (uint32_t i = 0; i < 2; ++i) {
            NOVA_CHECK(r::Track(s.Assets(), {kTiles[i].key}, s.batches[i]).status == Status::Ok);
        }
        NOVA_CHECK(Capture(s, 0));
        s.saved = s.receipt;
        s.values[0] = s.Pixel(2, 4);
        s.values[1] = s.Pixel(28, 8);
        s.values[2] = s.Pixel(48, 8);
        NOVA_CHECK(s.Queue(1));
        s.stage = 1;
        return true;
    }
    NOVA_CHECK(s.current.version == s.saved.mount.version);
    if (s.revision.phase != r::Phase::Ready) {
        NOVA_CHECK(s.revision.result.status == Status::Pending);
        return true;
    }
    NOVA_CHECK(Capture(s, 1));
    NOVA_CHECK(s.Refresh() && s.revision.phase == r::Phase::Published && s.revision.effective == s.frame);
    NOVA_CHECK(s.revision.before == s.saved.mount.version && s.revision.after == s.current.version);
    NOVA_CHECK(s.revision.after.mount > s.revision.before.mount &&
               s.revision.after.revision != s.revision.before.revision);
    NOVA_CHECK(s.revision.bindings == 2 && !s.revision.placeholders);
    for (uint32_t i = 0; i < 2; ++i) {
        NOVA_CHECK(r::Untrack(s.Assets(), s.batches[i]).status == Status::Ok);
    }
    printf("atlas submissions=%llu records=%u/%u A=%08x,%08x,%08x B=%08x,%08x,%08x\n",
           static_cast<unsigned long long>(s.submissions), s.saved.records, s.receipt.records,
           static_cast<unsigned>(s.values[0]), static_cast<unsigned>(s.values[1]), static_cast<unsigned>(s.values[2]),
           s.Pixel(2, 4), s.Pixel(28, 8), s.Pixel(48, 8));
    return s.Done();
}
} // namespace check

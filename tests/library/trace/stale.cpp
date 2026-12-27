#include <nova/trace.hpp>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

namespace {
using nova::Status;
namespace g = nova::graphics;
namespace r = nova::resources;
namespace t = nova::trace;
namespace w = nova::world;
using t::Capture;
using t::Readback;

void Require(bool pass, int line, const char* check) noexcept {
    if (!pass) {
        fprintf(stderr, "stale.cpp:%d failed %s\n", line, check);
        exit(1);
    }
}
#define NOVA_CHECK(...) Require((__VA_ARGS__), __LINE__, #__VA_ARGS__)

constexpr nova::RuntimeToken kRuntime{4, 2};
constexpr uint32_t kWidth = 64;
constexpr uint32_t kHeight = 32;
constexpr uint32_t kBytes = kWidth * kHeight * 4;

// CPU inputs model the two adjacent tiles from the LBRES-03 loss case.
struct Image {
    uint8_t rgba[kBytes + 1]{}; // Keep an extra byte for the oversized callback.
    explicit Image(bool red) noexcept {
        for (uint32_t y = 0; y < kHeight; ++y) {
            for (uint32_t x = 0; x < kWidth; ++x) {
                const uint32_t at = (y * kWidth + x) * 4;
                if (x < 32 && y < 16) {
                    rgba[at + (red ? 0 : 1)] = 255;
                }
                rgba[at + 3] = 255;
            }
        }
    }
};

g::Receipt Submission(uint64_t frame, r::Target platform = r::Target::Windows) noexcept {
    g::Receipt receipt{};
    receipt.frame = {kRuntime, frame};
    receipt.mount.target = platform;
    receipt.mount.profile = r::Profile::Development;
    receipt.mount.version.runtime = kRuntime;
    receipt.mount.version.mount = 1;
    receipt.mount.version.revision.bytes[0] = 1;
    receipt.mount.buildId.bytes[0] = 2;
    receipt.mount.delivery.bytes[0] = 3;
    receipt.mount.sourceMap.bytes[0] = 4;
    receipt.submission = 1;
    receipt.target = 1;
    receipt.targetGeneration = 1;
    receipt.token = {kRuntime, 1, 1, frame + 1};
    receipt.width = kWidth;
    receipt.height = kHeight;
    receipt.readback = Status::Ok;
    receipt.present = Status::Ok;
    return receipt;
}

t::History* Open() noexcept {
    t::History* history = nullptr;
    NOVA_CHECK(t::Open(kRuntime, {3, 1, kBytes}, history) == Status::Ok && history);
    return history;
}

Status Save(t::History& history, const g::Receipt& receipt, Capture capture, g::Pixels pixels,
            t::Frame& saved) noexcept {
    const w::DrawPartition partition{1, receipt.target, receipt.targetGeneration};
    w::DrawFrame draw{};
    draw.frame = receipt.frame;
    draw.submission = receipt.submission;
    draw.version.runtime = receipt.mount.version.runtime;
    draw.version.mount = receipt.mount.version.mount;
    memcpy(draw.version.revision, receipt.mount.version.revision.bytes, sizeof(draw.version.revision));
    memcpy(draw.buildId, receipt.mount.buildId.bytes, sizeof(draw.buildId));
    draw.views = &partition;
    draw.viewCount = 1;
    g::Output output{};
    output.readback = pixels;
    return t::Save(history, {capture}, draw, output, receipt, saved);
}

void Expect(t::History& history, const t::Key& key, Readback state, const Image* image = nullptr) noexcept {
    t::View view{};
    NOVA_CHECK(t::Find(history, key, view) == Status::Ok && view.frame.key == key);
    NOVA_CHECK(view.frame.width == kWidth && view.frame.height == kHeight && view.frame.readback == state);
    if (image) {
        NOVA_CHECK(state == Readback::Ready && view.bytes == kBytes && view.pixels && view.pixels != image->rgba);
        NOVA_CHECK(memcmp(view.pixels, image->rgba, kBytes) == 0);
    } else {
        NOVA_CHECK(state != Readback::Ready && !view.pixels && view.bytes == 0);
    }
}

t::Key Defer(t::History& history, const g::Receipt& receipt, Image& image) noexcept {
    t::Frame saved{};
    NOVA_CHECK(Save(history, receipt, Capture::Delay, {image.rgba, kBytes}, saved) == Status::Ok);
    NOVA_CHECK(saved.key.frame == receipt.frame && saved.key.token == receipt.token &&
               saved.readback == Readback::Pending);
    NOVA_CHECK(saved.key.target == receipt.target && saved.key.targetGeneration == receipt.targetGeneration);
    NOVA_CHECK(saved.key.submission == receipt.submission && saved.platform == receipt.mount.target);
    Expect(history, saved.key, Readback::Pending);
    return saved.key;
}

void Deliver(t::History& history, const t::Key& key, const Image& image) noexcept {
    NOVA_CHECK(t::Complete(history, key, Readback::Ready, image.rgba, kBytes) == Status::Ok);
    Expect(history, key, Readback::Ready, &image);
}

void Missing(t::History& history, const t::Key& key, const Image& image) noexcept {
    t::View view{};
    NOVA_CHECK(t::Find(history, key, view) == Status::Stale);
    NOVA_CHECK(t::Complete(history, key, Readback::Ready, image.rgba, kBytes) == Status::Stale);
}

void Malformed(Image& red, Image& green) noexcept {
    t::History* h = Open();
    const t::Key key = Defer(*h, Submission(1), green);
    t::Key bad = key;
    const auto mismatch = [h, &bad, &red, &key](auto& field) noexcept {
        ++field;
        Missing(*h, bad, red);
        Expect(*h, key, Readback::Pending);
        --field;
    };
    mismatch(bad.frame.runtime.id);
    mismatch(bad.frame.runtime.generation);
    mismatch(bad.frame.frameId);
    mismatch(bad.submission);
    mismatch(bad.target);
    mismatch(bad.targetGeneration);
    mismatch(bad.token.runtime.id);
    mismatch(bad.token.runtime.generation);
    mismatch(bad.token.device);
    mismatch(bad.token.epoch);
    mismatch(bad.token.value);
    mismatch(bad.mount);
    mismatch(bad.buildId.bytes[31]);
    mismatch(bad.revision.bytes[31]);
    mismatch(bad.delivery.bytes[31]);
    mismatch(bad.sourceMap.bytes[31]);
    NOVA_CHECK(bad == key);

    const auto reject = [h, &key](Readback state, const uint8_t* pixels, uint64_t bytes) noexcept {
        NOVA_CHECK(t::Complete(*h, key, state, pixels, bytes) == Status::Invalid);
        Expect(*h, key, Readback::Pending);
    };
    reject(Readback::Ready, nullptr, kBytes);
    reject(Readback::Ready, red.rgba, 0);
    reject(Readback::Ready, red.rgba, kBytes - 1);
    reject(Readback::Ready, red.rgba, kBytes + 1);
    reject(Readback::Ready, red.rgba, UINT64_MAX);
    reject(Readback::Pending, nullptr, 0);
    reject(Readback::NotRequested, nullptr, 0);
    reject(static_cast<Readback>(UINT32_MAX), nullptr, 0);
    reject(Readback::Timeout, nullptr, 1);
    reject(Readback::Lost, red.rgba, 0);
    reject(Readback::Failed, red.rgba, kBytes);
    Deliver(*h, key, green);
    NOVA_CHECK(t::Complete(*h, key, Readback::Ready, red.rgba, kBytes) == Status::Conflict);
    Expect(*h, key, Readback::Ready, &green);
    t::Close(h);
}

void DeviceLoss(r::Target platform, uint64_t newEpoch, Image& red, Image& green) noexcept {
    t::History* h = Open();
    const t::Key old = Defer(*h, Submission(1, platform), red);
    t::Lost(*h, 1);
    Expect(*h, old, Readback::Lost);

    // Redraw reuses the old submission. It must not create a new history slot.
    g::Receipt redraw = Submission(1, platform);
    redraw.token = {kRuntime, 2, newEpoch, old.token.value};
    redraw.redrawn = true;
    t::Frame out{};
    NOVA_CHECK(Save(*h, redraw, Capture::Pixels, {red.rgba, kBytes}, out) == Status::Invalid);
    t::Key rebound = old;
    rebound.token = redraw.token;
    Missing(*h, rebound, red);

    g::Receipt next = Submission(2, platform);
    next.token = {kRuntime, 2, newEpoch, 4};
    next.mount.version.mount = 2;
    next.mount.version.revision.bytes[0] = 5;
    next.mount.delivery.bytes[0] = 6;
    next.mount.sourceMap.bytes[0] = 7;
    const t::Key current = Defer(*h, next, green);
    t::Lost(*h, 1);
    Expect(*h, current, Readback::Pending);
    Deliver(*h, current, green);
    NOVA_CHECK(t::Complete(*h, old, Readback::Ready, red.rgba, kBytes) == Status::Conflict);
    Expect(*h, old, Readback::Lost);
    Expect(*h, current, Readback::Ready, &green);

    // The host recycles the same target id. A new canvas generation is part of the key.
    ++next.frame.frameId;
    ++next.targetGeneration;
    ++next.token.value;
    const t::Key canvas = Defer(*h, next, red);
    t::Key staleCanvas = canvas;
    staleCanvas.targetGeneration = current.targetGeneration;
    Missing(*h, staleCanvas, green);
    Deliver(*h, canvas, red);
    Expect(*h, current, Readback::Ready, &green);
    t::Lost(*h, 2);
    Expect(*h, current, Readback::Ready, &green);
    Expect(*h, canvas, Readback::Ready, &red);
    t::Close(h);
}

void FailedReads(Image& red, Image& green) noexcept {
    t::History* h = Open();
    g::Receipt receipt = Submission(1);
    receipt.readback = Status::Failed;
    t::Frame out{};
    NOVA_CHECK(Save(*h, receipt, Capture::Delay, {}, out) == Status::Ok);
    NOVA_CHECK(out.readback == Readback::Failed && out.present == Status::Ok);
    Expect(*h, out.key, Readback::Failed);
    NOVA_CHECK(t::Complete(*h, out.key, Readback::Ready, red.rgba, kBytes) == Status::Conflict);

    const Readback errors[] = {Readback::Timeout, Readback::Failed, Readback::Lost};
    uint64_t frame = 2;
    for (const Readback error : errors) {
        const t::Key key = Defer(*h, Submission(frame++), red);
        NOVA_CHECK(t::Complete(*h, key, error, nullptr, 0) == Status::Ok);
        NOVA_CHECK(t::Complete(*h, key, Readback::Ready, red.rgba, kBytes) == Status::Conflict);
        Expect(*h, key, error);
    }

    receipt = Submission(frame);
    receipt.present = Status::Failed;
    NOVA_CHECK(Save(*h, receipt, Capture::Pixels, {nullptr, kBytes}, out) == Status::Invalid);
    NOVA_CHECK(Save(*h, receipt, Capture::Delay, {red.rgba, kBytes - 1}, out) == Status::Invalid);
    NOVA_CHECK(Save(*h, receipt, Capture::Pixels, {green.rgba, kBytes}, out) == Status::Ok);
    NOVA_CHECK(out.readback == Readback::Ready && out.present == Status::Failed);
    Expect(*h, out.key, Readback::Ready, &green);
    NOVA_CHECK(t::Complete(*h, out.key, Readback::Ready, red.rgba, kBytes) == Status::Conflict);
    Expect(*h, out.key, Readback::Ready, &green);

    // One device loss settles every outstanding read, including multiple submits in a frame.
    g::Receipt pending = Submission(frame + 1);
    const t::Key first = Defer(*h, pending, red);
    ++pending.submission;
    ++pending.token.value;
    const t::Key second = Defer(*h, pending, green);
    t::Lost(*h, pending.token.device);
    Expect(*h, first, Readback::Lost);
    Expect(*h, second, Readback::Lost);
    Expect(*h, out.key, Readback::Ready, &green);
    t::Close(h);
}

void Reordering(Image& red, Image& green) noexcept {
    t::History* h = Open();
    const t::Key evicted = Defer(*h, Submission(1), red);
    const t::Key late = Defer(*h, Submission(2), red);
    const t::Key third = Defer(*h, Submission(3), green);
    Deliver(*h, third, green);
    Deliver(*h, late, red);
    Expect(*h, third, Readback::Ready, &green);
    const t::Key pending = Defer(*h, Submission(4), green);
    Missing(*h, evicted, red);
    t::Frame replay{};
    NOVA_CHECK(Save(*h, Submission(1), Capture::Delay, {red.rgba, kBytes}, replay) == Status::Stale);
    Expect(*h, late, Readback::Ready, &red);
    Expect(*h, pending, Readback::Pending);
    t::Close(h);
    NOVA_CHECK(!h);

    // Each attachment gets its own history. Here the same runtime keeps submitting.
    h = Open();
    Missing(*h, late, red);
    const t::Key fresh = Defer(*h, Submission(5), red);
    Missing(*h, pending, green);
    Deliver(*h, fresh, red);
    Missing(*h, pending, green);
    Expect(*h, fresh, Readback::Ready, &red);
    t::Close(h);
}
} // namespace

int main() {
    Image red(true);
    Image green(false);
    Malformed(red, green);
    DeviceLoss(r::Target::Windows, 2, red, green);
    DeviceLoss(r::Target::Web, 3, red, green);
    FailedReads(red, green);
    Reordering(red, green);
    puts("delayed=ok lost=ok canvas=ok badKey=ok malformed=ok failed=ok expired=ok reconnect=ok");
    puts("stale=ok");
    return 0;
}

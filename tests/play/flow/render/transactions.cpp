// Exercise the real PNG-to-slot transaction and receipt mapping with a CPU
// substitute for DirectPreview. No graphics calls or UI outcomes are inferred.
#include "png.hpp"

#include <nova/direct_preview.hpp>

#include <fcntl.h>
#include <io.h>
#include <stdio.h>

namespace model {
using namespace nova::preview;
constexpr uint32_t kMax = 64 * 1024 * 1024;
uint8_t batch[kMax]{};
bool held[128]{};
Texture shown[16]{};
uint32_t serial = 0;
uint32_t alive = 0;
uint32_t failAt = 0;
bool failRetire = false;
bool draining = true;
Status present = Status::Ok;
Status readback = Status::Ok;

uint32_t Render(NovaSurfaceReceipt& receipt) noexcept {
    uint32_t rows[16 * 10]{};
    uint8_t target[4]{};
    for (uint32_t i = 0; i < 16; ++i) {
        rows[10 * i + 8] = i;
    }
    return ViewDraw(rows, 16, target, sizeof(target), &receipt);
}

bool Using(uint32_t first) noexcept {
    NovaSurfaceReceipt receipt{};
    if (Render(receipt) || !receipt.presented || alive != 16) {
        return false;
    }
    for (uint32_t i = 0; i < 16; ++i) {
        if (shown[i] != first + i) {
            return false;
        }
    }
    return true;
}
} // namespace model

namespace nova::preview {
using namespace model;

Status OpenWithCapacity(void*, uint32_t, uint32_t, uint32_t limit, Display& display) noexcept {
    if (limit != 32 || display) {
        return Status::Invalid;
    }
    display = 1;
    return Status::Ok;
}

Status Stage(Display display, const Image& image, Texture& texture) noexcept {
    if (display != 1 || !image.rgba || !image.bytes || texture || serial >= 127 || alive >= 32) {
        return Status::Invalid;
    }
    if (failAt == serial + 1) {
        return Status::Capacity;
    }
    texture = ++serial;
    held[texture] = true;
    ++alive;
    return Status::Ok;
}

Status Release(Display display, Texture texture) noexcept {
    if (display != 1 || !texture || texture > serial || !held[texture] || failRetire) {
        return Status::Stale;
    }
    held[texture] = false;
    --alive;
    return Status::Ok;
}

Status Draw(Display display, uint64_t sequence, const Quad* quads, uint32_t count, Pixels, Receipt& receipt) noexcept {
    if (display != 1 || count != 16 || !sequence) {
        return Status::Invalid;
    }
    for (uint32_t i = 0; i < count; ++i) {
        const Texture texture = quads[i].texture;
        if (!texture || texture > serial || !held[texture]) {
            return Status::Stale;
        }
        shown[i] = texture;
    }
    receipt = {sequence, 2, 3, sequence, 1, 2, 16, 16, readback, present};
    return Status::Ok;
}

Status Close(Display display) noexcept {
    if (display != 1) {
        return Status::Stale;
    }
    if (draining) {
        draining = false;
        return Status::Busy;
    }
    alive = 0;
    return Status::Ok;
}
} // namespace nova::preview

int main() {
    using namespace model;
    if (_setmode(_fileno(stdin), _O_BINARY) == -1) {
        return 1;
    }
    const uint32_t size = static_cast<uint32_t>(fread(batch, 1, kMax, stdin));
    if (!size || fgetc(stdin) != EOF || ferror(stdin)) {
        return 2;
    }
    surface::owner = {GetCurrentThreadId(), nullptr, 1, 1, true};
    NovaSurfaceReceipt receipt{};
    uint8_t keep[64]{};
    if (surface::Start(nullptr, {}, {}, 1) || ViewImages(keep, sizeof(keep)) != 2704 || alive ||
        Render(receipt) != 207 || ViewImages(batch, size) || !Using(1)) {
        return 3;
    }
    batch[size - 1] ^= 1;
    if (ViewImages(batch, size) != 2704 || serial != 31 || !Using(1)) {
        return 4;
    }
    batch[size - 1] ^= 1;
    failAt = serial + 16;
    if (ViewImages(batch, size) != 2706 || serial != 46 || !Using(1)) {
        return 5;
    }
    failAt = 0;
    if (ViewImages(batch, size) || !Using(47) || ViewImages(keep, sizeof(keep)) || !Using(47)) {
        return 6;
    }
    present = Status::Busy;
    if (Render(receipt) != 1701 || !receipt.submitted || !receipt.readback || receipt.presented) {
        return 7;
    }
    present = Status::Ok;
    readback = Status::Capacity;
    if (Render(receipt) != 1606 || !receipt.submitted || receipt.readback || !receipt.presented) {
        return 8;
    }
    readback = Status::Ok;
    // Keep the first fifteen slots and only refresh the last.
    surface::Source sources[16]{};
    if (surface::Parse(batch, size, sources, true) != surface::Code::Ok) {
        return 9;
    }
    const uint32_t bytes = sources[15].bytes;
    memmove(batch + 64, sources[15].data, bytes);
    memset(batch, 0, 60);
    memcpy(batch + 60, &bytes, 4);
    if (ViewImages(batch, bytes + 64) || Render(receipt) || serial != 63 || alive != 16 || shown[15] != 63) {
        return 10;
    }
    for (uint32_t i = 0; i < 15; ++i) {
        if (shown[i] != 47 + i) {
            return 11;
        }
    }
    failRetire = true;
    if (ViewImages(batch, bytes + 64) != 2809 || Render(receipt) != 207 || ViewClose() != 2401 ||
        !surface::owner.thread || ViewClose() || surface::owner.thread || alive || ViewClose()) {
        return 12;
    }
    return 0;
}

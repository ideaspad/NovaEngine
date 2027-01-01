#include "png.hpp"

#include <nova/direct_preview.hpp>

namespace surface {
namespace preview = nova::preview;
using preview::Status;
static_assert(kSlots * 2 <= preview::kMaxTextureCapacity);

struct Session {
    preview::Display display = 0;
    preview::Texture slots[kSlots]{};
    uint64_t sequence = 0;
};
static Session app{};

static Code Map(Status status) noexcept {
    switch (status) {
        case Status::Ok:
            return Code::Ok;
        case Status::Invalid:
            return Code::Invalid;
        case Status::Capacity:
            return Code::Capacity;
        case Status::Stale:
            return Code::Stale;
        case Status::Busy:
            return Code::Pending;
        case Status::Unavailable:
            return Code::Unavailable;
        default:
            return Code::Failed;
    }
}

uint32_t Start(const wchar_t*, const Digest&, const Digest&, uint64_t) noexcept {
    const Status status = preview::OpenWithCapacity(owner.window, owner.width, owner.height, kSlots * 2, app.display);
    return status == Status::Ok ? 0 : Error(Step::Display, Map(status));
}

uint32_t Stop() noexcept {
    if (app.display) {
        const Status closed = preview::Close(app.display);
        if (closed != Status::Ok) {
            return Error(Step::Cleanup, Map(closed));
        }
    }
    app = {};
    return 0;
}

static uint32_t UpdateImages(const uint8_t* batch, uint32_t bytes) noexcept {
    Source images[kSlots]{};
    const Code parsed = Parse(batch, bytes, images, !app.slots[0]);
    if (parsed != Code::Ok) {
        return Error(Step::Images, parsed);
    }
    // Upload changes on spare slots. Never tear down a live slot before
    // every replacement has been decoded and staged successfully.
    preview::Texture staged[kSlots]{};
    Code result = Code::Ok;
    for (uint32_t i = 0; i < kSlots; ++i) {
        if (!images[i].bytes) {
            continue;
        }
        Pixels pixels;
        result = DecodePng(images[i], pixels);
        if (result != Code::Ok) {
            break;
        }
        const preview::Image image{pixels.rgba, pixels.bytes, pixels.width, pixels.height,
                                   0, 0, pixels.width, pixels.height};
        result = Map(preview::Stage(app.display, image, staged[i]));
        if (result != Code::Ok) {
            break;
        }
    }
    bool retired = true;
    for (uint32_t i = 0; i < kSlots; ++i) {
        if (!staged[i]) {
            continue;
        }
        preview::Texture discard = staged[i];
        if (result == Code::Ok) {
            discard = app.slots[i];
            app.slots[i] = staged[i];
        }
        if (discard && preview::Release(app.display, discard) != Status::Ok) {
            retired = false;
        }
    }
    if (!retired) {
        owner.ready = false;
        return Error(Step::Retire, Code::Failed);
    }
    return result == Code::Ok ? 0 : Error(Step::Images, result);
}

uint32_t Draw(const uint32_t* rows, uint32_t count, uint8_t* rgba, uint64_t bytes, NovaSurfaceReceipt& receipt) noexcept {
    if (!app.slots[0] || app.sequence == UINT64_MAX) {
        return Error(Step::State, Code::Conflict);
    }
    preview::Quad quads[kSprites]{};
    for (uint32_t i = 0; i < count; ++i) {
        const uint32_t* row = rows + i * kWords;
        quads[i].texture = app.slots[row[8]];
        Apply(quads[i], row);
    }
    preview::Receipt accepted;
    const Status status = preview::Draw(app.display, ++app.sequence, quads, count, {rgba, bytes}, accepted);
    if (status != Status::Ok) {
        return Error(Step::Submit, Map(status));
    }
    receipt = {accepted.frame, accepted.device, accepted.epoch, accepted.completion, accepted.adapterVendor,
               accepted.adapterDevice, accepted.records, accepted.drawCalls, 1,
               accepted.readback == Status::Ok ? 1u : 0u, accepted.present == Status::Ok ? 1u : 0u};
    if (accepted.frame != app.sequence) {
        return Error(Step::Receipt, Code::Failed);
    }
    if (accepted.present != Status::Ok) {
        return Error(Step::Present, Map(accepted.present));
    }
    return accepted.readback == Status::Ok ? 0 : Error(Step::Readback, Map(accepted.readback));
}
} // namespace surface

extern "C" uint32_t __cdecl ViewImages(const uint8_t* batch, uint32_t bytes) noexcept {
    surface::Call call;
    const uint32_t checked = call.Check();
    return checked ? checked : surface::UpdateImages(batch, bytes);
}

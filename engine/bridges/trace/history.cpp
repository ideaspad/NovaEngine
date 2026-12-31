#include "src.hpp"

#include <new>
#include <string.h>

namespace nova::trace {

struct History {
    History() noexcept = default;
    History(const History&) = delete;
    History& operator=(const History&) = delete;
    ~History() noexcept {
        delete[] pixels;
        delete[] rows;
        delete[] frames;
    }

    RuntimeToken runtime{};
    Limits limits{};
    Frame* frames = nullptr;
    Record* rows = nullptr;
    uint8_t* pixels = nullptr;
    uint32_t count = 0;
    uint32_t next = 0;
};

namespace {
constexpr uint64_t kBudget = 256ull * 1024 * 1024;
constexpr uint32_t kFrameLimit = 64;

uint32_t Locate(const History& history, const Key& key) noexcept {
    for (uint32_t i = 0; i < history.count; ++i) {
        if (history.frames[i].key == key) {
            return i;
        }
    }
    return history.count;
}

Status Identify(const History& history, const world::DrawFrame& draw, const graphics::Receipt& receipt) noexcept {
    const auto& mount = receipt.mount;
    const auto& version = mount.version;
    const auto& token = receipt.token;
    if (!receipt.frame.frameId || !receipt.submission || !receipt.target || !receipt.targetGeneration ||
        !token.device || !token.epoch || !token.value || !receipt.width || !receipt.height || receipt.redrawn ||
        !version.mount || mount.buildId == resources::Digest{} || version.revision == resources::Digest{} ||
        mount.delivery == resources::Digest{} || mount.profile != resources::Profile::Development ||
        (mount.target != resources::Target::Windows && mount.target != resources::Target::Web &&
         mount.target != resources::Target::Android && mount.target != resources::Target::Ios) ||
        draw.recordCount != receipt.records) {
        return Status::Invalid;
    }
    if (receipt.frame.runtime != history.runtime || token.runtime != history.runtime ||
        version.runtime != history.runtime || draw.frame != receipt.frame || draw.submission != receipt.submission ||
        draw.version.runtime != history.runtime || draw.version.mount != version.mount ||
        draw.version.device != version.device || memcmp(draw.buildId, mount.buildId.bytes, sizeof(draw.buildId)) ||
        memcmp(draw.version.revision, version.revision.bytes, sizeof(draw.version.revision))) {
        return Status::Stale;
    }
    for (uint32_t i = 0; i < history.count; ++i) {
        const Key& key = history.frames[i].key;
        if (key.frame == receipt.frame && key.submission == receipt.submission) {
            return Status::Conflict;
        }
    }
    // DrawObserved is synchronous. A late image may complete an older key, but
    // replaying a submission must never recreate its evicted slot.
    if (history.count) {
        const uint32_t last = history.next ? history.next - 1 : history.count - 1;
        const Key& prior = history.frames[last].key;
        if (receipt.frame.frameId < prior.frame.frameId ||
            (receipt.frame == prior.frame && receipt.submission < prior.submission)) {
            return Status::Stale;
        }
    }
    return Status::Ok;
}

uint64_t ImageBytes(const Frame& frame) noexcept {
    return uint64_t{frame.width} * frame.height * 4;
}
} // namespace

Status Open(RuntimeToken runtime, const Limits& limits, History*& out) noexcept {
    if (out) {
        return Status::Conflict;
    }
    if (!runtime.id || !runtime.generation || !limits.frames || !limits.records || !limits.pixels) {
        return Status::Invalid;
    }
    const uint64_t perFrame = (kBudget - sizeof(History)) / limits.frames;
    const uint64_t metadata = sizeof(Frame) + uint64_t{limits.records} * sizeof(Record);
    if (limits.frames > kFrameLimit || metadata > perFrame || limits.pixels > perFrame - metadata) {
        return Status::Capacity;
    }
    auto* history = new (std::nothrow) History;
    if (!history) {
        return Status::Capacity;
    }
    history->runtime = runtime;
    history->limits = limits;
    history->frames = new (std::nothrow) Frame[limits.frames];
    history->rows = new (std::nothrow) Record[limits.frames * limits.records];
    history->pixels = new (std::nothrow) uint8_t[static_cast<size_t>(limits.frames * limits.pixels)];
    if (!history->frames || !history->rows || !history->pixels) {
        delete history;
        return Status::Capacity;
    }
    out = history;
    return Status::Ok;
}

void Close(History*& history) noexcept {
    delete history;
    history = nullptr;
}

Status Save(History& history, const Plan& plan, const world::DrawFrame& draw, const graphics::Output& output,
            const graphics::Receipt& receipt, Frame& out) noexcept {
    if (plan.capture == Capture::Off) {
        return Status::Unavailable;
    }
    if (plan.capture != Capture::Records && plan.capture != Capture::Pixels && plan.capture != Capture::Delay) {
        return Status::Invalid;
    }
    if (receipt.records > history.limits.records || draw.recordCount > history.limits.records) {
        return Status::Capacity;
    }
    const Status checked = Identify(history, draw, receipt);
    if (checked != Status::Ok) {
        return checked;
    }
    const auto& mount = receipt.mount;
    const Key key{receipt.frame,   mount.buildId,      mount.version.revision, mount.version.mount,      mount.delivery,
                  mount.sourceMap, receipt.submission, receipt.target,         receipt.targetGeneration, receipt.token};
    Frame frame{key, mount.target, receipt.width, receipt.height, receipt.records, receipt.present};
    if (plan.capture != Capture::Records) {
        if (receipt.readback == Status::Ok) {
            if (uint64_t{frame.width} * frame.height > history.limits.pixels / 4) {
                return Status::Capacity;
            }
            if (!output.readback.rgba || output.readback.bytes < ImageBytes(frame)) {
                return Status::Invalid;
            }
            frame.readback = plan.capture == Capture::Delay ? Readback::Pending : Readback::Ready;
        } else {
            frame.readback = Readback::Failed;
        }
    }
    // Copy validates the entire submission before writing. Do not evict the
    // previous frame, or advance the ring, on any rejected capture.
    const uint32_t slot = history.next;
    const Status copied =
        Copy(plan, draw, output, receipt, history.rows + slot * history.limits.records, history.limits.records);
    if (copied != Status::Ok) {
        return copied;
    }
    if (frame.readback == Readback::Ready) {
        memmove(history.pixels + slot * history.limits.pixels, output.readback.rgba,
                static_cast<size_t>(ImageBytes(frame)));
    }
    history.frames[slot] = frame;
    history.next = (slot + 1) % history.limits.frames;
    if (history.count < history.limits.frames) {
        ++history.count;
    }
    out = frame;
    return Status::Ok;
}

Status Find(const History& history, const Key& key, View& out) noexcept {
    const uint32_t slot = Locate(history, key);
    if (slot == history.count) {
        return Status::Stale;
    }
    const Frame& frame = history.frames[slot];
    View view{frame};
    if (frame.records) {
        view.rows = history.rows + slot * history.limits.records;
    }
    if (frame.readback == Readback::Ready) {
        view.pixels = history.pixels + slot * history.limits.pixels;
        view.bytes = ImageBytes(frame);
    }
    out = view;
    return Status::Ok;
}

Status Complete(History& history, const Key& key, Readback result, const uint8_t* pixels, uint64_t bytes) noexcept {
    const uint32_t slot = Locate(history, key);
    if (slot == history.count) {
        return Status::Stale;
    }
    Frame& frame = history.frames[slot];
    if (frame.readback != Readback::Pending) {
        return Status::Conflict;
    }
    if (result == Readback::Ready) {
        if (!pixels || bytes != ImageBytes(frame)) {
            return Status::Invalid;
        }
        memmove(history.pixels + slot * history.limits.pixels, pixels, static_cast<size_t>(bytes));
    } else if ((result != Readback::Failed && result != Readback::Lost && result != Readback::Timeout) || pixels ||
               bytes) {
        return Status::Invalid;
    }
    frame.readback = result;
    return Status::Ok;
}

void Lost(History& history, uint64_t device) noexcept {
    for (uint32_t i = 0; i < history.count; ++i) {
        Frame& frame = history.frames[i];
        if (frame.key.token.device == device && frame.readback == Readback::Pending) {
            frame.readback = Readback::Lost;
        }
    }
}
} // namespace nova::trace

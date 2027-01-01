#include "preview_internal.hpp"

#include <atomic>
#include <new>

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

namespace nova::preview {
namespace {
namespace gd = graphics::detail;
using detail::Result;
using detail::Session;
using detail::Slot;
using detail::Submission;

static_assert(sizeof(Quad) == 40 && sizeof(Image) == 40 && sizeof(Receipt) == 56 && sizeof(Stats) == 48);

thread_local Session* current = nullptr;
thread_local bool busy = false;

struct Guard {
    Guard() noexcept {
        busy = true;
    }
    ~Guard() {
        busy = false;
    }
};

// No data crosses owner threads. Relaxed allocation only prevents a handle
// from being recycled by another session in the same module.
uint64_t NextId() noexcept {
    static std::atomic<uint64_t> last{0};
    uint64_t value = last.load(std::memory_order_relaxed);
    while (value != UINT64_MAX) {
        if (last.compare_exchange_weak(value, value + 1, std::memory_order_relaxed)) {
            return value + 1;
        }
    }
    return 0;
}

Status Map(Result value) noexcept {
    switch (value) {
        case Result::Ok:
            return Status::Ok;
        case Result::Invalid:
            return Status::Invalid;
        case Result::Capacity:
            return Status::Capacity;
        case Result::Stale:
            return Status::Stale;
        case Result::Unavailable:
        case Result::Unsupported:
            return Status::Unavailable;
        default:
            return Status::Failed;
    }
}

Result Lifecycle(void* context, RuntimeToken runtime, nova::Stage stage) noexcept {
    auto& owner = *static_cast<Session*>(context);
    if (!owner.owns && stage != nova::Stage::Start) {
        return Result::Ok;
    }
    return resources::ResourceService(&owner.service, runtime, stage, owner.owns);
}

Status Start(Session& owner, void* window, uint32_t width, uint32_t height) noexcept {
    const RuntimeConfig config{&owner, Lifecycle};
    const Result created = CreateRuntime(kRuntimeVersion, sizeof(config), &config, owner.runtime);
    if (created != Result::Ok) {
        return Map(created);
    }
    if (nova::Start(owner.runtime) != Result::Ok || !owner.service.store) {
        return Status::Failed;
    }
    owner.config.surface = {window, nullptr, width, height, 1, owner.id};
    owner.device = new (std::nothrow) graphics::Display(*owner.service.store, owner.config);
    if (!owner.device) {
        return Status::Capacity;
    }
    graphics::Display& d = *owner.device;
    owner.config.display = &d;
    d.runtime = owner.runtime;
    d.stats.device = owner.id;
    if (!d.images.Reserve(owner.capacity + 1)) {
        return Status::Capacity;
    }
    for (uint32_t i = 0; i <= owner.capacity; ++i) {
        if (!d.images.TryEmplaceBack()) {
            return Status::Capacity;
        }
    }
#if defined(NOVA_DIRECT_PREVIEW_APPLICATION)
    // The application host supplies a full canvas even for a reduced visible client.
    d.backend.fixedIntegerClient = true;
#endif
    const Result opened = gd::OpenBackend(d.backend, d.heap.Context(), d.surface);
    if (opened != Result::Ok) {
        return Map(opened);
    }
    const Result pipeline = gd::CreatePipeline(d);
    if (pipeline != Result::Ok) {
        // No queue submissions before Open returns, even for the white brush.
        gd::CloseBackend(d.backend);
        return Map(pipeline);
    }
    d.stats.state = graphics::State::Ready;
    return Status::Ok;
}

bool Drained(graphics::Display& d) noexcept {
    gd::PollImages(d);
    if (d.stats.state == graphics::State::Lost) {
        return true;
    }
    if (d.stats.state != graphics::State::Quarantined) {
        if (d.stats.images || d.stats.pending) {
            return false;
        }
        const auto remaining = d.backend.gpu->TextureRetirements();
        if (remaining.pendingTextures || remaining.pendingViews) {
            return false;
        }
    }
    // The shutdown marker covers both the last present and unticketed work
    // left behind by a failed submission. Never reuse a quarantined slot.
    return d.backend.pollShutdown && d.backend.pollShutdown(d.backend);
}

Status Stop(Session& owner) noexcept {
    owner.closing = true;
    const auto start = GetTickCount64();
    if (owner.device) {
        auto& d = *owner.device;
        if (d.backend.gpu) {
            gd::RetireAll(d);
            while (!Drained(d)) {
                if (GetTickCount64() - start >= 30000) {
                    return Status::Busy;
                }
                Sleep(1);
            }
            if (d.stats.state == graphics::State::Ready) {
                gd::DestroyPipeline(d);
            }
            gd::CloseBackend(d.backend);
            gd::AbandonImages(d);
        }
        delete owner.device;
        owner.device = nullptr;
        owner.config.display = nullptr;
    }
    bool clean = true;
    if (owner.runtime.id) {
        if (RequestStop(owner.runtime) != Result::Ok) {
            return Status::Busy;
        }
        RuntimeInfo info{};
        for (;;) {
            const Result pumped = Pump(owner.runtime);
            if (QueryRuntime(owner.runtime, info) != Result::Ok) {
                return Status::Busy;
            }
            if (info.state == RuntimeState::Stopped) {
                clean = pumped == Result::Ok && info.cleanupError == Result::Ok;
                break;
            }
            if (GetTickCount64() - start >= 30000) {
                return Status::Busy;
            }
            Sleep(1);
        }
        if (nova::Release(owner.runtime) != Result::Ok) {
            return Status::Busy;
        }
    }
    clean = clean && !owner.owns && !owner.service.store;
    current = nullptr;
    delete &owner;
    return clean ? Status::Ok : Status::Failed;
}

Status Access(Display display) noexcept {
    if (busy) {
        return Status::Busy;
    }
    if (!current || current->id != display) {
        return Status::Stale;
    }
    if (current->closing) {
        return Status::Busy;
    }
    return Status::Ok;
}

Status Upload(Session& owner, uint32_t index, const Image& image, Texture id) noexcept {
    auto& d = *owner.device;
    auto& native = d.images[index];
    native.pool = gd::Pool::Preparing;
    native.guid = id;
    native.bytes = image.bytes;
    resources::detail::TextureImage input{};
    input.key = {id, 0, 0, resources::Kind::Texture};
    input.view.width = image.width;
    input.view.height = image.height;
    input.view.pixels = image.rgba;
    input.view.bytes = static_cast<uint32_t>(image.bytes);
    // Upload copies into the device-owned staging buffer synchronously. Only
    // dimensions and the slice are needed later to produce the texel bounds.
    const auto result = gd::Upload(d, native, input);
    if (result.status != Result::Ok) {
        if (!native.quarantined) {
            native = {};
        }
        return Map(result.status);
    }
    const auto start = GetTickCount64();
    for (;;) {
        gd::PollImages(d);
        if (d.stats.state != graphics::State::Ready) {
            return Status::Unavailable;
        }
        if (!native.staging.IsValid()) {
            native.pool = gd::Pool::Current;
            owner.slots[index] = {
                id, image.width, image.height, {image.x, image.y, image.sliceWidth, image.sliceHeight}};
            return Status::Ok;
        }
        if (GetTickCount64() - start >= 30000) {
            native.pool = gd::Pool::Retired;
            return Status::Busy;
        }
        Sleep(1);
    }
}

uint32_t Find(const Session& owner, Texture id) noexcept {
    if (id == kWhite) {
        return 0;
    }
    for (uint32_t i = 1; i <= owner.capacity; ++i) {
        if (owner.slots[i].id == id) {
            return i;
        }
    }
    return UINT32_MAX;
}

Status Prepare(Session& owner, const Quad* quads, uint32_t count, gd::Packet& packet) noexcept {
    auto& d = *owner.device;
    const graphics::Rect area{0, 0, d.surface.width, d.surface.height};
    // Preview builds its own packet. Reserve the final copy quad just as BuildPacket does.
    const uint32_t vertexGroups = count + (d.backend.clientDivisor > 1 ? 1u : 0u);
    if (!packet.quads.Reserve(count) || !packet.vertices.Reserve(vertexGroups)) {
        return Status::Capacity;
    }
    bool white = false;
    for (uint32_t i = 0; i < count; ++i) {
        const Quad& q = quads[i];
        const uint32_t index = Find(owner, q.texture);
        if (index == UINT32_MAX) {
            return Status::Stale;
        }
        white |= index == 0;
        if (!packet.quads.TryEmplaceBack() || !packet.vertices.TryEmplaceBack()) {
            return Status::Capacity;
        }
        packet.quads[i].texture = index;
        packet.quads[i].clip = area;
        const Slot& slot = owner.slots[index];
        const auto& slice = slot.slice;
        world::DrawRecord row{};
        row.transform = {q.m00, q.m01, q.m02, q.m10, q.m11, q.m12};
        row.style.rgba = q.rgba;
        row.image = {nullptr, 0, slot.width, slot.height, slot.width * 4, slice.x, slice.y, slice.width, slice.height};
        const Result prepared = gd::Vertices(d.surface, area, row, packet.vertices[i]);
        if (prepared != Result::Ok) {
            return Map(prepared);
        }
    }
    if (white && d.images[0].pool != gd::Pool::Current) {
        if (d.images[0].pool != gd::Pool::Free) {
            return Status::Busy;
        }
        const uint8_t pixel[] = {255, 255, 255, 255};
        return Upload(owner, 0, {pixel, sizeof(pixel), 1, 1, 0, 0, 1, 1}, kWhite);
    }
    return Status::Ok;
}

Result Submit(void* context, FrameToken frame) noexcept {
    auto& s = *static_cast<Submission*>(context);
    if (frame != s.packet.frame || ValidateFrame(s.device.runtime, frame) != Result::Ok) {
        return Result::Stale;
    }
    return gd::Render(s.device, s.packet, {s.pixels.rgba, s.pixels.bytes}, s.result);
}
} // namespace

Status Open(void* window, uint32_t width, uint32_t height, Display& display) noexcept {
    return OpenWithCapacity(window, width, height, kMaxTextures, display);
}

Status OpenWithCapacity(void* window, uint32_t width, uint32_t height, uint32_t textureCapacity,
                        Display& display) noexcept {
    if (busy || current) {
        return Status::Busy;
    }
    if (!textureCapacity || textureCapacity > kMaxTextureCapacity || display || !window || !width || !height ||
        uint64_t{width} * height > UINT32_MAX / 4 ||
        GetWindowThreadProcessId(static_cast<HWND>(window), nullptr) != GetCurrentThreadId()) {
        return Status::Invalid;
    }
    Guard guard;
    const uint64_t id = NextId();
    if (!id) {
        return Status::Capacity;
    }
    current = new (std::nothrow) Session{};
    if (!current) {
        return Status::Capacity;
    }
    current->id = id;
    current->capacity = textureCapacity;
    const Status status = Start(*current, window, width, height);
    if (status != Status::Ok) {
        const Status cleanup = Stop(*current);
        return cleanup == Status::Ok ? status : cleanup;
    }
    current->slots[0] = {kWhite, 1, 1, {0, 0, 1, 1}};
    display = id;
    return Status::Ok;
}

Status Stage(Display display, const Image& image, Texture& texture) noexcept {
    const Status checked = Access(display);
    if (checked != Status::Ok) {
        return checked;
    }
    Guard guard;
    auto& d = *current->device;
    if (texture || !image.rgba || !image.width || !image.height || image.width > UINT32_MAX / 4 ||
        image.bytes != uint64_t{image.width} * 4 * image.height || !image.sliceWidth || !image.sliceHeight ||
        image.x >= image.width || image.y >= image.height || image.sliceWidth > image.width - image.x ||
        image.sliceHeight > image.height - image.y) {
        return Status::Invalid;
    }
    gd::PollImages(d);
    if (d.stats.state != graphics::State::Ready) {
        return Status::Unavailable;
    }
    if (image.bytes > d.limits.staging || image.bytes > d.limits.textures ||
        d.stats.active + d.stats.retired > d.limits.textures - image.bytes ||
        d.stats.staging > d.limits.staging - image.bytes) {
        return Status::Capacity;
    }
    for (uint32_t index = 1; index <= current->capacity; ++index) {
        if (d.images[index].pool == gd::Pool::Free) {
            const auto id = NextId();
            if (!id) {
                return Status::Capacity;
            }
            const Status result = Upload(*current, index, image, id);
            if (result == Status::Ok) {
                texture = id;
            }
            return result;
        }
    }
    return Status::Capacity;
}

Status Release(Display display, Texture texture) noexcept {
    const Status checked = Access(display);
    if (checked != Status::Ok) {
        return checked;
    }
    Guard guard;
    if (texture == kWhite) {
        return Status::Invalid;
    }
    const uint32_t index = Find(*current, texture);
    if (index == UINT32_MAX) {
        return Status::Stale;
    }
    auto& d = *current->device;
    current->slots[index] = {};
    d.images[index].pool = gd::Pool::Retired;
    gd::PollImages(d);
    return Status::Ok;
}

Status Draw(Display display, uint64_t sequence, const Quad* quads, uint32_t count, Pixels pixels,
            Receipt& receipt) noexcept {
    const Status checked = Access(display);
    if (checked != Status::Ok) {
        return checked;
    }
    Guard guard;
    Session& owner = *current;
    if (!sequence || !quads || !count || (!pixels.rgba && pixels.bytes)) {
        return Status::Invalid;
    }
    if (sequence <= owner.lastSequence) {
        return Status::Stale;
    }
    if (count > kMaxQuads || owner.clock == UINT64_MAX) {
        return Status::Capacity;
    }
    auto& d = *owner.device;
    gd::PollImages(d);
    if (d.stats.state != graphics::State::Ready) {
        return Status::Unavailable;
    }
    gd::Packet packet(d.heap.Context());
    const Status prepared = Prepare(owner, quads, count, packet);
    if (prepared != Status::Ok) {
        return prepared;
    }
    const auto pumped = Pump(owner.runtime);
    if (pumped != Result::Ok) {
        return Map(pumped);
    }
    packet.submission = sequence;
    // This isolated runtime has no game tick. Supply monotonically increasing
    // presentation opportunities even on a retry after a rejected submission.
    const Result begun = BeginFrame(owner.runtime, {++owner.clock}, packet.frame);
    if (begun != Result::Ok) {
        return Map(begun);
    }
    Submission job{d, packet, pixels};
    const Result dispatched = DispatchFrame(owner.runtime, packet.frame, {&job, nullptr, Submit});
    FrameReport report{};
    const Result ended = EndFrame(owner.runtime, packet.frame, report);
    if (!report.submitted) {
        if (dispatched != Result::Ok) {
            return Map(dispatched);
        }
        return ended != Result::Ok ? Map(ended) : Status::Failed;
    }
    owner.lastSequence = sequence;
    const auto& rc = job.result;
    const Status present = rc.present == Result::Pending ? Status::Busy : Map(rc.present);
    receipt = {
        sequence, d.stats.device, rc.token.epoch,   rc.token.value, d.backend.adapterVendor, d.backend.adapterDevice,
        count,    rc.drawCalls,   Map(rc.readback), present};
    return Status::Ok;
}

Status Query(Display display, Stats& stats) noexcept {
    const Status checked = Access(display);
    if (checked != Status::Ok) {
        return checked;
    }
    Guard guard;
    auto& d = *current->device;
    gd::PollImages(d);
    Stats next{d.stats.device, d.stats.submitted, d.stats.presented, current->lastSequence};
    for (uint32_t i = 1; i <= current->capacity; ++i) {
        const auto& native = d.images[i];
        if (native.pool == gd::Pool::Current) {
            ++next.live;
        } else if (native.pool == gd::Pool::Retired) {
            ++next.retired;
        }
        next.textureBytes += native.bytes;
    }
    stats = next;
    return Status::Ok;
}

Status Close(Display display) noexcept {
    if (busy) {
        return Status::Busy;
    }
    if (!current || current->id != display) {
        return Status::Stale;
    }
    Guard guard;
    return Stop(*current);
}
} // namespace nova::preview

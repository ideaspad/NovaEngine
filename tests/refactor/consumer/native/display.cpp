#include "display.h"

#include "window.hpp"

#ifdef NOVA_PACK_ONLY
#include "io.hpp"
#include <nova/direct.hpp>
#else
#include "decode.hpp"
#include <nova/direct_preview.hpp>
#endif

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <new>
#include <stddef.h>

namespace {
static_assert(sizeof(CounterQuad) == 40 && offsetof(CounterQuad, rgba) == 32);
static_assert(sizeof(CounterReceipt) == 96 && offsetof(CounterReceipt, vendor) == 48 &&
              offsetof(CounterReceipt, beginQpc) == 80);
static_assert(sizeof(CounterInput) == 32 && offsetof(CounterInput, serial) == 16);

constexpr int32_t kWidth = 960;
constexpr int32_t kHeight = 540;
constexpr uint32_t kBytes = kWidth * kHeight * 4;
constexpr uint32_t kMaxQuads = 65536;
constexpr uint64_t kSword = 0xc300000000000012ull;
constexpr uint64_t kSlice = 7;

#ifdef NOVA_PACK_ONLY
namespace draw = nova::direct;
namespace res = nova::resources;
using nova::Status;
using Quad = draw::Sprite;
#else
namespace draw = nova::preview;
using draw::Status;
using Quad = draw::Quad;
static_assert(kMaxQuads == draw::kMaxQuads);
#endif

// Rotate buffers only on presentation. A failed candidate cannot overwrite
// the commands or texture used by a later capture of the visible view.
struct View {
    Quad* rows = nullptr;
    uint32_t capacity = 0;
    uint32_t count = 0;
    uint64_t texture = 0;

    View() = default;
    View(const View&) = delete;
    View& operator=(const View&) = delete;
    ~View() {
        delete[] rows;
    }

    bool Reserve(uint32_t size) noexcept {
        if (capacity >= size) {
            return true;
        }
        auto* next = new (std::nothrow) Quad[size];
        if (!next) {
            return false;
        }
        delete[] rows;
        rows = next;
        capacity = size;
        return true;
    }
};

struct Host {
    counter::Window window{};
    bool ready = false;
    View views[2]{};
    uint32_t shown = 0;
#ifdef NOVA_PACK_ONLY
    sample::Files files{};
    nova::RuntimeToken runtime{};
    res::ServiceConfig service{};
    bool owns = false;
    draw::Config config{};
    res::MountInfo mount{};
    Quad white{};
    Quad blade{};
    uint64_t clockNs = 0;
#else
    draw::Display display = 0;
    draw::Texture active = 0;
    draw::Texture candidate = 0;
    uint64_t sequence = 0;
#endif
};

// Native callbacks, including synchronous Win32 dispatch, cannot reenter
// the owner in the middle of a display operation.
thread_local Host* current = nullptr;
thread_local bool busy = false;

struct Guard {
    Guard() noexcept {
        busy = true;
    }
    ~Guard() {
        busy = false;
    }
};

bool Available() noexcept {
    return !busy && current && current->ready;
}

void Record(CounterReceipt& out, const draw::Receipt& rc, uint64_t texture) noexcept {
#ifdef NOVA_PACK_ONLY
    out.frame = rc.frame.frameId;
    out.mount = rc.version.mount;
#else
    out.frame = rc.frame;
#endif
    out.device = rc.device;
    out.epoch = rc.epoch;
    out.completion = rc.completion;
    out.texture = texture;
    out.vendor = rc.adapterVendor;
    out.adapter = rc.adapterDevice;
    out.records = rc.records;
    out.drawCalls = rc.drawCalls;
    out.submitted = 1;
    out.readback = rc.readback == Status::Ok;
    out.presented = rc.present == Status::Ok;
}

#ifdef NOVA_PACK_ONLY
constexpr res::Key kWhite{0x1720000000000001ull, 0, 0, res::Kind::Texture};
constexpr res::Key kBlade{kSword, kSlice, 1, res::Kind::Texture};

Status Lifecycle(void* context, nova::RuntimeToken runtime, nova::Stage stage) noexcept {
    auto& h = *static_cast<Host*>(context);
    if (!h.owns && stage != nova::Stage::Start) {
        return Status::Ok;
    }
    return res::ResourceService(&h.service, runtime, stage, h.owns);
}

bool Bind(Host& h, draw::Sprite& sprite, res::Key key, uint32_t side) noexcept {
    auto& store = *h.service.store;
    auto& lease = sprite.texture;
    res::View view{};
    return res::Track(store, {key}, sprite.batch).status == Status::Ok &&
           res::AcquireBatch(store, sprite.batch, lease).status == Status::Ok && lease.version == h.mount.version &&
           lease.key == key && res::Read(store, lease, view).status == Status::Ok && view.pixels &&
           view.width == side && view.height == side && !view.x && !view.y && view.sliceWidth == 1 &&
           view.sliceHeight == 1;
}

bool Start(Host& h, const res::MountInput& input, bool visible) noexcept {
    const nova::RuntimeConfig config{&h, Lifecycle};
    if (nova::CreateRuntime(nova::kRuntimeVersion, sizeof(config), &config, h.runtime) != Status::Ok ||
        nova::Start(h.runtime) != Status::Ok || !h.service.store) {
        return false;
    }
    auto& store = *h.service.store;
    if (res::Mount(store, input, h.mount).status != Status::Ok || h.mount.entries != 2 ||
        res::EnableChanges(store).status != Status::Ok || !h.window.Open(visible)) {
        return false;
    }
    h.config = {h.window.Handle(), kWidth, kHeight};
    return draw::Open(store, h.config) == Status::Ok && h.config.display && Bind(h, h.white, kWhite, 1) &&
           Bind(h, h.blade, kBlade, 2);
}

bool Unbind(res::Store& store, draw::Sprite& sprite) noexcept {
    if (sprite.texture.serial && res::Release(store, sprite.texture).status != Status::Ok) {
        return false;
    }
    return !sprite.batch.serial || res::Untrack(store, sprite.batch).status == Status::Ok;
}

bool Stop(Host& h) noexcept {
    h.ready = false;
    if (h.service.store && (!Unbind(*h.service.store, h.white) || !Unbind(*h.service.store, h.blade))) {
        return false;
    }
    bool clean = true;
    if (h.runtime != nova::RuntimeToken{}) {
        if (nova::RequestStop(h.runtime) != Status::Ok) {
            return false;
        }
        const auto start = GetTickCount64();
        nova::RuntimeInfo info{};
        for (;;) {
            const Status result = nova::Pump(h.runtime);
            if (nova::QueryRuntime(h.runtime, info) != Status::Ok) {
                return false;
            }
            if (info.state == nova::RuntimeState::Stopped) {
                clean = result == Status::Ok && info.cleanupError == Status::Ok;
                break;
            }
            if (GetTickCount64() - start >= 30000) {
                // A later Close can retry while all callback addresses remain valid.
                return false;
            }
            Sleep(1);
        }
        if (nova::Release(h.runtime) != Status::Ok) {
            return false;
        }
        clean = clean && nova::QueryRuntime(h.runtime, info) == Status::Stale;
        h.runtime = {};
    }
    if (h.owns || h.config.display || h.service.store || h.files.refs || !h.window.Close()) {
        return false;
    }
    clean = clean && h.files.retains == h.files.releases;
    delete current;
    current = nullptr;
    return clean;
}

struct Job {
    Host& host;
    const View& view;
    draw::Pixels pixels;
    nova::FrameToken token{};
    draw::Receipt receipt{};
};

Status Submit(void* context, nova::FrameToken token) noexcept {
    auto& job = *static_cast<Job*>(context);
    if (job.token != token) {
        return Status::Stale;
    }
    return draw::Draw(*job.host.config.display, token, job.view.rows, job.view.count, job.pixels, job.receipt);
}

bool Render(Host& h, const View& view, draw::Pixels pixels, CounterReceipt& out) noexcept {
    Job job{h, view, pixels};
    // No game callback or replay of UI input when the view needs another capture.
    h.clockNs += 1;
    if (nova::Pump(h.runtime) != Status::Ok || nova::BeginFrame(h.runtime, {h.clockNs}, job.token) != Status::Ok) {
        return false;
    }
    const auto dispatched = nova::DispatchFrame(h.runtime, job.token, {&job, nullptr, Submit});
    nova::FrameReport report{};
    const auto end = nova::EndFrame(h.runtime, job.token, report);
    if (report.submitted) {
        Record(out, job.receipt, view.texture);
    }
    return dispatched == Status::Ok && end == Status::Ok && report.firstError == Status::Ok && report.closed &&
           report.submitted && report.token == job.token && job.receipt.frame == job.token &&
           job.receipt.version == h.mount.version;
}
#else
bool Release(Host& h, draw::Texture& texture) noexcept {
    if (texture && draw::Release(h.display, texture) != Status::Ok) {
        return false;
    }
    texture = 0;
    return true;
}

bool Stop(Host& h) noexcept {
    h.ready = false;
    bool clean = true;
    if (h.display) {
        clean = Release(h, h.candidate);
        clean = Release(h, h.active) && clean;
        const ULONGLONG start = GetTickCount64();
        for (;;) {
            const Status result = draw::Close(h.display);
            if (result == Status::Ok) {
                break;
            }
            if (result != Status::Busy || GetTickCount64() - start >= 30000) {
                return false;
            }
            Sleep(1);
        }
        h.display = 0;
    }
    if (!h.window.Close()) {
        return false;
    }
    delete current;
    current = nullptr;
    return clean;
}

bool Render(Host& h, const View& view, draw::Pixels pixels, CounterReceipt& out, bool& occluded) noexcept {
    draw::Receipt receipt{};
    if (draw::Draw(h.display, h.sequence + 1, view.rows, view.count, pixels, receipt) != Status::Ok) {
        return false;
    }
    ++h.sequence;
    Record(out, receipt, view.texture);
    occluded = receipt.present == Status::Busy;
    return receipt.frame == h.sequence;
}
#endif

bool Valid(const CounterQuad& q) noexcept {
    return ((!q.guid && !q.slice) || (q.guid == kSword && q.slice == kSlice)) && q.width > 0 && q.height > 0 &&
           q.x >= 0 && q.y >= 0 && q.x <= kWidth - q.width && q.y <= kHeight - q.height;
}

bool Prepare(const Host& h, const CounterQuad* quads, uint32_t count, View& view) noexcept {
    if (!view.Reserve(count)) {
        return false;
    }
    view.count = count;
#ifdef NOVA_PACK_ONLY
    view.texture = h.blade.texture.serial;
#else
    view.texture = h.candidate ? h.candidate : h.active;
#endif
    for (uint32_t i = 0; i < count; ++i) {
        const auto& q = quads[i];
        auto& sprite = view.rows[i];
#ifdef NOVA_PACK_ONLY
        sprite = q.guid ? h.blade : h.white;
#else
        sprite.texture = q.guid ? view.texture : draw::kWhite;
#endif
        sprite.m00 = static_cast<float>(q.width);
        sprite.m11 = static_cast<float>(q.height);
        sprite.m02 = static_cast<float>(q.x);
        sprite.m12 = static_cast<float>(q.y);
        sprite.rgba = q.rgba;
    }
    return true;
}

uint32_t Draw(Host& h, const CounterQuad* quads, uint32_t count, bool redraw, draw::Pixels pixels,
              CounterReceipt& out) noexcept {
    View& view = h.views[redraw ? h.shown : 1 - h.shown];
    if (redraw) {
        if (quads || count || !view.count) {
            return 1;
        }
    } else {
        if (!quads || !count || count > kMaxQuads) {
            return 1;
        }
        for (uint32_t i = 0; i < count; ++i) {
            if (!Valid(quads[i])) {
                return 1;
            }
#ifndef NOVA_PACK_ONLY
            if (quads[i].guid && !h.active && !h.candidate) {
                return 1;
            }
#endif
        }
        if (!Prepare(h, quads, count, view)) {
            return 2;
        }
    }
#ifdef NOVA_PACK_ONLY
    bool ok = Render(h, view, pixels, out);
#else
    // A minimized window has no drawable target. Preserve the candidate and sequence.
    const HWND hwnd = static_cast<HWND>(h.window.Handle());
    if (!redraw && !pixels.rgba && !pixels.bytes && IsWindowVisible(hwnd) && IsIconic(hwnd)) {
        return 6;
    }
    bool occluded = false;
    bool ok = Render(h, view, pixels, out, occluded);
#endif
    // Presentation is authoritative even when collecting the pixels failed.
    if (!redraw && out.presented) {
        h.shown = 1 - h.shown;
#ifndef NOVA_PACK_ONLY
        if (h.candidate) {
            const auto old = h.active;
            h.active = h.candidate;
            h.candidate = old;
            ok = Release(h, h.candidate) && ok;
        }
#endif
    }
    if (!ok || !out.frame || !out.device || !out.epoch || !out.completion || !out.vendor || !out.adapter ||
        out.records != view.count || !out.drawCalls) {
        return 2;
    }
    if (!out.presented) {
#ifndef NOVA_PACK_ONLY
        if (occluded && (!pixels.rgba || out.readback)) {
            return 5;
        }
#endif
        return 4;
    }
    return pixels.rgba && !out.readback ? 3 : 0;
}

void Copy(const counter::Input& event, CounterInput& out) noexcept {
    out = {event.message, event.x, event.y, event.key, event.serial, event.injected};
}
} // namespace

uint32_t __cdecl CounterOpen(uint32_t visible, const char* content, const char* compatibility,
                             const char* delivery) noexcept {
    if (busy || current || visible > 1) {
        return 1;
    }
#ifndef NOVA_PACK_ONLY
    if (content || compatibility || delivery) {
        return 1;
    }
#endif
    Guard guard;
    current = new (std::nothrow) Host;
    if (!current) {
        return 2;
    }
    Host& h = *current;
#ifdef NOVA_PACK_ONLY
    const char* args[]{content, "windows", "shipping", "3", compatibility, delivery};
    res::MountInput input{};
    if (!sample::Parse(args, h.files, input)) {
        return Stop(h) ? 1 : 2;
    }
    h.ready = Start(h, input, visible != 0);
#else
    h.ready = h.window.Open(visible != 0) && draw::Open(h.window.Handle(), kWidth, kHeight, h.display) == Status::Ok &&
              h.display;
#endif
    if (!h.ready) {
        (void)Stop(h);
        return 2;
    }
    return 0;
}

uint32_t __cdecl CounterNext(CounterInput* out) noexcept {
    if (!out || !Available()) {
        return 1;
    }
    Guard guard;
    counter::Input event{};
    if (!current->window.Next(event)) {
        return 2;
    }
    Copy(event, *out);
    return 0;
}

uint32_t __cdecl CounterSend(uint32_t message, int32_t x, int32_t y, CounterInput* out) noexcept {
    if (!out || !Available()) {
        return 1;
    }
    Guard guard;
    counter::Input event{};
    if (!current->window.Send(message, x, y, event)) {
        return 2;
    }
    Copy(event, *out);
    return 0;
}

#ifndef NOVA_PACK_ONLY
uint32_t __cdecl CounterStage(uint64_t guid, uint64_t slice, const uint8_t* rgba, uint64_t size, uint32_t width,
                              uint32_t height, uint32_t x, uint32_t y, uint32_t sliceWidth,
                              uint32_t sliceHeight) noexcept {
    if (!Available() || current->candidate || !rgba || guid != kSword || slice != kSlice) {
        return 1;
    }
    Guard guard;
    const auto status = counter::StagePng(current->display, rgba, size, width, height, x, y, sliceWidth, sliceHeight,
                                          current->candidate);
    return status == Status::Ok && current->candidate ? 0 : 2;
}

uint32_t __cdecl CounterDiscard(void) noexcept {
    if (!Available()) {
        return 1;
    }
    Guard guard;
    return Release(*current, current->candidate) ? 0 : 2;
}
#endif

uint32_t __cdecl CounterDraw(const CounterQuad* quads, uint32_t count, uint32_t redraw, uint8_t* rgba, uint32_t bytes,
                             CounterReceipt* out) noexcept {
    if (!out) {
        return 1;
    }
    *out = {};
    if (!Available() || redraw > 1 || (!rgba && bytes) || (rgba && (!bytes || bytes > kBytes))) {
        out->status = 1;
        return 1;
    }
#ifdef NOVA_PACK_ONLY
    if (rgba && bytes != kBytes) {
        out->status = 1;
        return 1;
    }
#endif
    Guard guard;
    LARGE_INTEGER tick{};
    if (!QueryPerformanceCounter(&tick)) {
        out->status = 2;
        return 2;
    }
    out->beginQpc = tick.QuadPart;
    out->status = Draw(*current, quads, count, redraw != 0, {rgba, bytes}, *out);
    if (!QueryPerformanceCounter(&tick)) {
        out->status = 2;
        return 2;
    }
    out->endQpc = tick.QuadPart;
    return out->status;
}

uint32_t __cdecl CounterClose(void) noexcept {
    if (busy) {
        return 1;
    }
    Guard guard;
    return !current || Stop(*current) ? 0 : 2;
}

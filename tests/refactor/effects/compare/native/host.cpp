// Standalone comparison host. Keep the RFFX-02 paint and lifetime paths
// identical in both profiles. The only timed archive code is in clock.cpp.
#include "host.h"
#include "clock.hpp"

#ifndef NOVA_FX_TIMED
#error Select the plain or timed host profile explicitly.
#endif

#include <nova/direct.hpp>

#include "hidden_window.hpp"
#include "io.hpp"

#include <new>
#include <stddef.h>

namespace {
namespace draw = nova::direct;
namespace res = nova::resources;
using nova::Status;

static_assert(sizeof(NovaComposeQuad) == 40 && offsetof(NovaComposeQuad, x) == 16 &&
              offsetof(NovaComposeQuad, rgba) == 32 && offsetof(NovaComposeQuad, row) == 36);
static_assert(sizeof(NovaComposeReceipt) == 72 && offsetof(NovaComposeReceipt, vendor) == 40 &&
              offsetof(NovaComposeReceipt, status) == 68);

constexpr int32_t kWidth = 960;
constexpr int32_t kHeight = 540;
constexpr uint32_t kBytes = kWidth * kHeight * 4;
constexpr uint32_t kMaxQuads = 65536;
constexpr res::Key kWhite{0x1720000000000001ull, 0, 0, res::Kind::Texture};
constexpr res::Key kBlade{0xc300000000000012ull, 7, 1, res::Kind::Texture};

static_assert(sizeof(NovaComposeStamp) == 64 && offsetof(NovaComposeStamp, state) == 56);
constexpr uint32_t kResults = 16;

#if NOVA_FX_TIMED
// One pending slot per D3D12 timestamp pair. Results are retained separately
// until the owner explicitly takes them. Reserve room before starting a frame.
class Stamps {
public:
    [[nodiscard]] bool HasRoom() const noexcept {
        return m_pending + m_finished < kResults;
    }

    [[nodiscard]] bool Empty() const noexcept {
        return !m_pending && !m_finished;
    }

    void Track(draw::Display& display, const NovaComposeReceipt& receipt) noexcept {
        if (m_pending == kSlots) {
            Poll(display);
            if (m_pending == kSlots) {
                Finish(fx::Query::Overflow);
            }
        }
        auto& item = m_waiting[(m_first + m_pending) % kSlots];
        item = {receipt.frame, receipt.device, receipt.epoch, receipt.completion, 0, 0, 0, 0, 0};
        ++m_pending;
    }

    void Poll(draw::Display& display) noexcept {
        while (m_pending) {
            auto& item = m_waiting[m_first];
            const fx::Query result = fx::PollClock(display, item);
            if (result == fx::Query::Pending) {
                ++item.pendingPolls;
                break;
            }
            Finish(result);
        }
    }

    uint32_t Take(draw::Display& display, NovaComposeStamp* out, bool drain) noexcept {
        Poll(display);
        if (drain && m_pending) {
            const ULONGLONG start = GetTickCount64();
            while (m_pending && GetTickCount64() - start < 2000) {
                Sleep(1);
                Poll(display);
            }
            while (m_pending) {
                Finish(fx::Query::Pending);
            }
        }
        const uint32_t count = m_finished;
        for (uint32_t i = 0; i < count; ++i) {
            out[i] = m_ready[i];
        }
        m_finished = 0;
        return count;
    }

private:
    void Finish(fx::Query result) noexcept {
        auto& item = m_waiting[m_first];
        item.state = static_cast<uint32_t>(result);
        m_ready[m_finished++] = item;
        m_first = (m_first + 1) % kSlots;
        --m_pending;
    }

    static constexpr uint32_t kSlots = 8;
    NovaComposeStamp m_waiting[kSlots]{};
    NovaComposeStamp m_ready[kResults]{};
    uint32_t m_first = 0;
    uint32_t m_pending = 0;
    uint32_t m_finished = 0;
};
#endif

struct Host {
#if NOVA_FX_TIMED
    Stamps stamps{};
#endif
    rfobs::HiddenWindow window{};
    sample::Files files{};
    nova::RuntimeToken runtime{};
    res::ServiceConfig service{};
    bool owns = false;
    bool ready = false;
    draw::Config config{};
    res::MountInfo mount{};
    draw::Sprite white{};
    draw::Sprite blade{};
    draw::Sprite* sprites = nullptr;
    uint32_t capacity = 0;
    uint64_t clockNs = 0;

    ~Host() {
        delete[] sprites;
    }
};

// The hidden window and the runtime both require the creating thread. Block
// nested calls during Win32 message dispatch, including shutdown and startup.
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

bool Start(Host& h, const res::MountInput& input) noexcept {
    const nova::RuntimeConfig config{&h, Lifecycle};
    if (nova::CreateRuntime(nova::kRuntimeVersion, sizeof(config), &config, h.runtime) != Status::Ok ||
        nova::Start(h.runtime) != Status::Ok || !h.service.store) {
        return false;
    }
    auto& store = *h.service.store;
    if (res::Mount(store, input, h.mount).status != Status::Ok || h.mount.entries != 2 ||
        res::EnableChanges(store).status != Status::Ok || !h.window.Open(kWidth, kHeight)) {
        return false;
    }
    h.config = {h.window.Handle(), kWidth, kHeight};
    return draw::Open(store, h.config) == Status::Ok && h.config.display && Bind(h, h.white, kWhite, 1) &&
           Bind(h, h.blade, kBlade, 2) && h.window.Isolated();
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
#if NOVA_FX_TIMED
    clean = h.stamps.Empty();
#endif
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
                clean = clean && result == Status::Ok && info.cleanupError == Status::Ok;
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

bool Valid(const NovaComposeQuad& q) noexcept {
    return ((!q.guid && !q.slice) || (q.guid == kBlade.guid && q.slice == kBlade.localId)) && q.width > 0 &&
           q.height > 0 && q.x >= 0 && q.y >= 0 && q.x <= kWidth - q.width && q.y <= kHeight - q.height;
}

bool Prepare(Host& h, const NovaComposeQuad* quads, uint32_t count) noexcept {
    if (count > h.capacity) {
        auto* next = new (std::nothrow) draw::Sprite[count];
        if (!next) {
            return false;
        }
        delete[] h.sprites;
        h.sprites = next;
        h.capacity = count;
    }
    // Copies borrow one independent lease per tracked binding. Only the two
    // binding owners release those leases, after the last synchronous Draw.
    for (uint32_t i = 0; i < count; ++i) {
        const auto& q = quads[i];
        auto& sprite = h.sprites[i];
        sprite = q.guid ? h.blade : h.white;
        sprite.m00 = static_cast<float>(q.width);
        sprite.m11 = static_cast<float>(q.height);
        sprite.m02 = static_cast<float>(q.x);
        sprite.m12 = static_cast<float>(q.y);
        sprite.rgba = q.rgba;
    }
    return true;
}

struct Submission {
    Host& host;
    uint32_t count;
    draw::Pixels pixels;
    nova::FrameToken token{};
    draw::Receipt receipt{};
};

Status Submit(void* context, nova::FrameToken token) noexcept {
    auto& job = *static_cast<Submission*>(context);
    if (job.token != token) {
        return Status::Stale;
    }
    return draw::Draw(*job.host.config.display, token, job.host.sprites, job.count, job.pixels, job.receipt);
}

Status Render(Submission& job, NovaComposeReceipt& out) noexcept {
    auto& h = job.host;
    if (!h.window.Pump() || nova::Pump(h.runtime) != Status::Ok) {
        return Status::Failed;
    }
    // Runtime frame opportunities are independent of the managed simulation tick.
    h.clockNs += 125000000;
    const Status begun = nova::BeginFrame(h.runtime, {h.clockNs}, job.token);
    if (begun != Status::Ok) {
        return begun;
    }
    const Status dispatch = nova::DispatchFrame(h.runtime, job.token, {&job, nullptr, Submit});
    nova::FrameReport report{};
    const Status end = nova::EndFrame(h.runtime, job.token, report);
    const auto& rc = job.receipt;
    out = {rc.frame.frameId,
           rc.device,
           rc.epoch,
           rc.completion,
           rc.version.mount,
           rc.adapterVendor,
           rc.adapterDevice,
           rc.records,
           rc.drawCalls,
           report.submitted,
           rc.readback == Status::Ok,
           rc.present == Status::Ok,
           0};
    if (dispatch != Status::Ok || end != Status::Ok) {
        return dispatch != Status::Ok ? dispatch : end;
    }
    if (!report.closed || !report.submitted || report.firstError != Status::Ok || report.token != job.token ||
        rc.frame != job.token || rc.version != h.mount.version || rc.records != job.count || !rc.drawCalls ||
        !rc.adapterVendor || !rc.adapterDevice || !rc.device || !rc.epoch || !rc.completion || !h.window.Isolated()) {
        return Status::Failed;
    }
    if (!job.pixels.rgba) {
        return rc.readback == Status::Unavailable ? rc.present : Status::Failed;
    }
    return rc.readback == Status::Ok ? rc.present : rc.readback;
}
} // namespace

uint32_t __cdecl NovaComposeOpen(const char* contentDir, const char* compatibility, const char* delivery) noexcept {
    if (busy || current) {
        return 1;
    }
    Guard call;
    current = new (std::nothrow) Host;
    if (!current) {
        return 2;
    }
    const char* args[]{contentDir, "windows", "shipping", "3", compatibility, delivery};
    res::MountInput input{};
    if (!sample::Parse(args, current->files, input)) {
        return Stop(*current) ? 1 : 2;
    }
    if (!Start(*current, input)) {
        (void)Stop(*current);
        return 2;
    }
    current->ready = true;
    return 0;
}

uint32_t __cdecl NovaComposeDraw(const NovaComposeQuad* quads, uint32_t count, uint8_t* rgba, uint32_t bytes,
                                 NovaComposeReceipt* out) noexcept {
    if (!out) {
        return 1;
    }
    *out = {};
    if (busy || !current || !current->ready || !quads || !count || count > kMaxQuads || bytes != (rgba ? kBytes : 0u)) {
        return 1;
    }
    Guard call;
    for (uint32_t i = 0; i < count; ++i) {
        if (!Valid(quads[i])) {
            return 1;
        }
    }
#if NOVA_FX_TIMED
    if (!current->stamps.HasRoom()) {
        return 1;
    }
    current->stamps.Poll(*current->config.display);
#endif
    if (!Prepare(*current, quads, count)) {
        out->status = static_cast<uint32_t>(Status::Capacity);
        return 2;
    }
    Submission job{*current, count, {rgba, bytes}};
    const Status status = Render(job, *out);
#if NOVA_FX_TIMED
    if (out->submitted) {
        current->stamps.Track(*current->config.display, *out);
    }
    current->stamps.Poll(*current->config.display);
#endif
    out->status = static_cast<uint32_t>(status);
    return status == Status::Ok ? 0 : 2;
}

uint32_t __cdecl NovaComposePoll(NovaComposeStamp* stamps, uint32_t capacity, uint32_t* count,
                                 uint32_t drain) noexcept {
    if (!count) {
        return 1;
    }
    *count = 0;
    if (busy || !current || !current->ready || !stamps || capacity < kResults || drain > 1) {
        return 1;
    }
#if NOVA_FX_TIMED
    Guard call;
    *count = current->stamps.Take(*current->config.display, stamps, drain != 0);
#endif
    return 0;
}

uint32_t __cdecl NovaComposeClose(void) noexcept {
    if (busy) {
        return 1;
    }
    Guard call;
    return !current || Stop(*current) ? 0 : 2;
}

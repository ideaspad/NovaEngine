#include "suite.hpp"

#include <string.h>

namespace check {
bool Report(bool value, const char* file, int line, const char* expression) noexcept {
    if (!value) {
        fprintf(stderr, "graphics check failed at %s(%d) %s\n", file, line, expression);
    }
    return value;
}

namespace {
using U64 = unsigned long long;
struct Case {
    const char* name;
    Step run;
    uint32_t groups;
    bool paired;
};
constexpr Case kCases[]{
    {"switch", Switch, 3, true},  {"hidden", Hidden, 3, true},   {"retire", Retire, 3, true},
    {"direct", Direct, 3, false}, {"invalid", Invalid, 3, true}, {"control", Control, 3, true},
    {"load", Load, 2, true},      {"atlas", Atlas, 2, false},
#if defined(NOVA_GRAPHICS_TESTS)
    {"loss", Loss, 3, true},
#endif
};

Status Service(void* context, nova::RuntimeToken token, nova::Stage stage) noexcept {
    auto& s = *static_cast<Suite*>(context);
    if (stage == nova::Stage::Start) {
        const Status ready = r::ResourceService(&s.resources, token, stage, s.ownsResources);
        return ready == Status::Ok ? w::WorldService(&s.worlds, token, stage, s.ownsWorlds) : ready;
    }
    const Status world = s.ownsWorlds ? w::WorldService(&s.worlds, token, stage, s.ownsWorlds) : Status::Ok;
    const Status store = s.ownsResources ? r::ResourceService(&s.resources, token, stage, s.ownsResources) : Status::Ok;
    return world == Status::Ok ? store : world;
}

Status Game(void* context, const nova::FrameView& view) noexcept {
    auto& s = *static_cast<Suite*>(context);
    if (view.token != s.frame || r::FrameMount(s.Assets(), view.token, s.current).status != Status::Ok) {
        return Status::Failed;
    }
    ++s.games;
    return Status::Ok;
}

Status Submit(void* context, nova::FrameToken frame) noexcept {
    auto& s = *static_cast<Suite*>(context);
    if (s.frame != frame) {
        return Status::Stale;
    }
    return (s.custom ? s.custom(s) : s.scenes.Draw(s)) ? Status::Ok : Status::Failed;
}

void Hex(const uint8_t* data, size_t size) noexcept {
    constexpr char kHex[] = "0123456789abcdef";
    char output[512]{};
    while (size) {
        const size_t count = size < sizeof(output) / 2 ? size : sizeof(output) / 2;
        for (size_t i = 0; i < count; ++i) {
            output[i * 2] = kHex[data[i] >> 4];
            output[i * 2 + 1] = kHex[data[i] & 15];
        }
        fwrite(output, 2, count, stdout);
        size -= count;
        data += count;
    }
}
} // namespace

void Suite::Log(const g::Receipt& rc) const noexcept {
    printf("frame=%llu submission=%llu device=%llu mount=%llu completion=%llu build=", U64(rc.frame.frameId),
           U64(rc.submission), U64(rc.token.device), U64(rc.mount.version.mount), U64(rc.token.value));
    Hex(rc.mount.buildId.bytes, 32);
    printf(" source=");
    Hex(rc.mount.sourceMap.bytes, 32);
    printf(" revision=");
    Hex(rc.mount.version.revision.bytes, 32);
    printf(" delivery=");
    Hex(rc.mount.delivery.bytes, 32);
    const bool captured = rc.readback == Status::Ok;
    printf(" epoch=%llu target=%llu generation=%llu records=%u redraw=%d capture=%d\n", U64(rc.token.epoch),
           U64(rc.target), U64(rc.targetGeneration), rc.records, int(rc.redrawn), int(captured));
    if (captured) {
        printf("pixels=");
        Hex(pixels, sizeof(pixels));
        putchar('\n');
    }
}

namespace {
bool Initialize(Suite& s) noexcept {
    NOVA_CHECK(nova::Start(s.runtime) == Status::Ok && s.resources.store && s.worlds.store);
    NOVA_CHECK(r::Mount(s.Assets(), s.inputs[0], s.current).status == Status::Ok);
    NOVA_CHECK(r::EnableChanges(s.Assets()).status == Status::Ok);
    NOVA_CHECK(r::IncludeWorlds(s.Assets(), s.worlds).status == Status::Ok);
    const auto status = g::Open(s.Assets(), s.config);
    if (status != Status::Ok) {
        fprintf(stderr, "graphics open=%u\n", static_cast<unsigned>(status));
        return false;
    }
    NOVA_CHECK(s.config.display && s.Refresh());
    printf("adapter vendor=0x%04x device=0x%04x\n", s.stats.adapterVendor, s.stats.adapterDevice);
    return !s.paired || s.scenes.Open(s);
}
} // namespace

bool Suite::Start(const g::Surface& surface, int argc, char** argv) noexcept {
    NOVA_CHECK(runtime == nova::RuntimeToken{} && !step && argc > 1 && argv && argv[1]);
    for (const auto& item : kCases) {
        if (!strcmp(argv[1], item.name)) {
            name = item.name;
            step = item.run;
            count = item.groups;
            paired = item.paired;
            break;
        }
    }
    NOVA_CHECK(step && static_cast<uint32_t>(argc) == 2 + count * 6);
    for (uint32_t i = 0; i < count; ++i) {
        NOVA_CHECK(sample::Parse(argv + 2 + 6 * i, files[i], inputs[i]));
    }
    resources.supports = sample::Supports;
    worlds.resources = r::WorldResources(resources);
    scenes.Configure(*this);
    config.surface = surface;
    const nova::RuntimeConfig options{this, Service};
    NOVA_CHECK(nova::CreateRuntime(nova::kRuntimeVersion, sizeof(options), &options, runtime) == Status::Ok);
    // Even a partial startup needs the host loop until the final drain.
    failed = !Initialize(*this);
    return true;
}

bool Suite::Refresh() noexcept {
    NOVA_CHECK(r::Current(Assets(), current).status == Status::Ok);
    NOVA_CHECK(g::Inspect(Screen(), stats) == Status::Ok);
    if (ticket.serial) {
        NOVA_CHECK(r::InspectChange(Assets(), ticket, revision).status == Status::Ok);
    }
    return true;
}

bool Suite::Queue(uint32_t input) noexcept {
    NOVA_CHECK(input < count);
    r::Change queued{};
    NOVA_CHECK(r::QueueChange(Assets(), current.version, inputs[input], queued).status == Status::Ok);
    ticket = queued;
    return Refresh();
}

bool Suite::Frame(uint32_t views, bool readback, Step callback) noexcept {
    visible = views;
    capture = readback;
    custom = callback;
    frame = {};
    NOVA_CHECK(nova::BeginFrame(runtime, {++sequence * 16666667, true}, frame) == Status::Ok);
    const Status dispatched = nova::DispatchFrame(runtime, frame, {this, Game, visible ? Submit : nullptr});
    nova::FrameReport report{};
    const Status ended = nova::EndFrame(runtime, frame, report);
    custom = nullptr;
    NOVA_CHECK(dispatched == Status::Ok && ended == Status::Ok && report.entered && report.closed &&
               report.submitted == (visible != 0) && report.token == frame);
    return Refresh();
}

bool Suite::Draw(const w::DrawView* views, uint32_t n, g::Output output) noexcept {
    const auto& v = current.version;
    w::DrawRequest request{frame, {}, {v.runtime, {}, v.mount, v.device}, ++submissions, views, n};
    memcpy(request.version.revision, v.revision.bytes, sizeof(request.version.revision));
    memcpy(request.buildId, current.buildId.bytes, sizeof(request.buildId));
    if (capture) {
        output.readback = {pixels, sizeof(pixels)};
    }
    const Status result = g::Draw(Screen(), Worlds(), frame, request, output, receipt);
    if (result != Status::Ok) {
        fprintf(stderr, "draw status=%u submission=%llu\n", static_cast<unsigned>(result), U64(submissions));
        return false;
    }
    const auto& rc = receipt;
    NOVA_CHECK(rc.frame == frame && rc.mount.version == v && rc.mount.buildId == current.buildId &&
               rc.mount.sourceMap == current.sourceMap && rc.mount.delivery == current.delivery &&
               rc.mount.compatibility == current.compatibility && rc.mount.abi == current.abi &&
               rc.mount.target == current.target && rc.mount.profile == current.profile);
    NOVA_CHECK(rc.target == config.surface.target && rc.targetGeneration == config.surface.generation &&
               rc.width == kWidth && rc.height == kHeight && rc.submission == submissions && !rc.redrawn);
    NOVA_CHECK(rc.token.runtime == runtime && rc.token.device == stats.device && rc.token.epoch && rc.token.value);
    NOVA_CHECK(rc.present == Status::Ok && rc.readback == (capture ? Status::Ok : Status::Unavailable));
    Log(rc);
    return true;
}

uint32_t Suite::Pixel(uint32_t x, uint32_t y) const noexcept {
    if (x >= kWidth || y >= kHeight) {
        return 0;
    }
    const auto* p = pixels + (y * kWidth + x) * 4;
    return (uint32_t{p[0]} << 24) | (uint32_t{p[1]} << 16) | (uint32_t{p[2]} << 8) | p[3];
}

bool Suite::Colors(uint32_t main, uint32_t preview) const noexcept {
    if (Pixel(8, 8) == main && Pixel(24, 8) == preview) {
        return true;
    }
    fprintf(stderr, "colors expected=%08x,%08x actual=%08x,%08x\n", main, preview, Pixel(8, 8), Pixel(24, 8));
    return false;
}

namespace {
void BeginStop(Suite& s) noexcept {
    s.stopping = true;
    if (s.resources.store) {
        if (s.issued.serial) {
            const r::Ticket pending = s.issued;
            s.issued = {};
            if (r::RunWork(s.Assets(), pending).status != Status::Ok) {
                s.failed = true;
            }
        }
        for (auto& lease : s.leases) {
            if (lease.serial && r::Release(s.Assets(), lease).status != Status::Ok) {
                s.failed = true;
            }
        }
        for (auto& batch : s.batches) {
            if (batch.serial && r::Untrack(s.Assets(), batch).status != Status::Ok) {
                s.failed = true;
            }
        }
    }
    if (s.paired && !s.scenes.Close(s)) {
        s.failed = true;
    }
    if (nova::RequestStop(s.runtime) != Status::Ok) {
        s.failed = true;
    }
}

bool Clean(Suite& s, const nova::RuntimeInfo& info) noexcept {
    NOVA_CHECK(!s.resources.store && !s.worlds.store && !s.config.display && !s.ownsResources && !s.ownsWorlds);
    NOVA_CHECK(info.firstError == Status::Ok && info.cleanupError == Status::Ok);
    for (const auto& source : s.files) {
        NOVA_CHECK(!source.refs.load() && source.retains.load() == source.releases.load());
    }
    NOVA_CHECK(s.stats.submitted && s.stats.submitted == s.stats.presented);
    return true;
}
} // namespace

bool Suite::Tick() noexcept {
    ++ticks;
    if (!stopping) {
        if (!failed && !done) {
            const Status status = nova::Pump(runtime);
            failed = ticks > 900 || (status != Status::Ok && status != Status::Pending) || !Refresh() || !step(*this);
            if (failed) {
                fprintf(stderr, "case=%s tick=%u stage=%u pump=%u display=%u last=%u phase=%u\n", name, ticks, stage,
                        unsigned(status), unsigned(stats.state), unsigned(stats.lastError), unsigned(revision.phase));
            }
        }
        if (!failed && !done) {
            return true;
        }
        BeginStop(*this);
    }
    const Status status = nova::Pump(runtime);
    nova::RuntimeInfo info{};
    if ((status != Status::Ok && status != Status::Pending) || nova::QueryRuntime(runtime, info) != Status::Ok) {
        failed = true;
    }
    if (info.state != nova::RuntimeState::Stopped) {
        return true;
    }
    const bool clean = Clean(*this, info);
    const Status released = nova::Release(runtime);
    failed = failed || !clean || released != Status::Ok;
    if (!failed) {
        printf("statistics ticks=%u games=%llu submitted=%llu presented=%llu\n", ticks, U64(games),
               U64(stats.submitted), U64(stats.presented));
        printf("graphics=ok case=%s\n", name);
    }
    return false;
}

int Suite::Exit() const noexcept {
    return done && stopping && !failed ? 0 : 1;
}
} // namespace check

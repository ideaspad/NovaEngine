#include "assets.hpp"
#include "managed.hpp"

#if defined(NOVA_COMPARE_DIRECT)
#include <nova/direct.hpp>
#else
#include "scene.hpp"
#include "world_objects.hpp"
#include <nova/graphics.hpp>
#include <nova/world_resources_bridge.hpp>
#endif

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <stdio.h>
#include <string.h>
#include <wchar.h>

namespace {
using nova::Status;
namespace r = nova::resources;
namespace p = nova::project;
#if !defined(NOVA_COMPARE_DIRECT)
namespace w = nova::world;
namespace g = nova::graphics;
#endif

constexpr uint32_t kWidth = 64;
constexpr uint32_t kHeight = 48;
constexpr uint32_t kWarmup = 16;
constexpr uint32_t kSamples = 120;
constexpr uint32_t kLimit = p::kMaxSprites;
static_assert(kLimit == 128);

bool Check(bool ok, int line, const char* expression) noexcept {
    if (!ok) {
        fprintf(stderr, "compare failure at line %d (%s)\n", line, expression);
    }
    return ok;
}
#define NOVA_CHECK(...) Check((__VA_ARGS__), __LINE__, #__VA_ARGS__)

uint64_t Ticks() noexcept {
    LARGE_INTEGER value{};
    QueryPerformanceCounter(&value);
    return static_cast<uint64_t>(value.QuadPart);
}

enum class Mode { Direct, Native, Mixed, Mirror };
enum class Step { Capture, Omit, Recover, Warmup, Timed };
struct Sample {
    uint64_t frame = 0;
    uint64_t tokenFrame = 0;
    uint64_t state = 0;
    uint64_t batches = 0;
    uint64_t calls = 0;
    uint64_t copiedBytes = 0;
    uint64_t cpuBytes = 0;
    uint64_t frameTicks = 0;
    uint64_t playTicks = 0;
    uint64_t syncTicks = 0;
    uint64_t submitTicks = 0;
    uint64_t threadCycles = 0;
    uint32_t records = 0;
    uint32_t draws = 0;
    uint32_t readers = 0;
};

struct Host {
    Mode mode = Mode::Direct;
    Step step = Step::Warmup;
    const char* name = "direct";
    uint32_t count = 0;
    uint32_t entities = 0;
    fixture::Managed game{};
    fixture::Assets assets{};
    nova::RuntimeToken runtime{};
    nova::FrameToken frame{};
    r::ServiceConfig service{};
    r::Batch batch{};
    r::MountInfo mount{};
    bool owns = false;
    bool attached = false;
    p::FrameOutput output{};
    Sample current{};
    Sample samples[kSamples]{};
    uint64_t accepted = 0;
    uint64_t device = 0;
    uint64_t epoch = 0;
    uint64_t completion = 0;
    uint32_t vendor = 0;
    uint32_t adapter = 0;
    uint8_t pixels[kWidth * kHeight * 4]{};
    r::Store& Assets() noexcept {
        return *service.store;
    }
    bool Readback() const noexcept {
        return step == Step::Capture || step == Step::Recover;
    }
#if defined(NOVA_COMPARE_DIRECT)
    nova::direct::Config config{};
    nova::direct::Sprite sprites[kLimit]{};
#else
    g::Config config{};
    g::Receipt receipt{};
    w::ServiceConfig worlds{};
    bool ownsWorlds = false;
    bool opened = false;
    fixture::Scene scene{};
    w::Matrix transforms[kLimit]{};
    w::Matrix original[kLimit]{};
    w::SceneDraw old[kLimit]{};
    w::SceneDraw rows[kLimit]{};
    w::Snapshot mirrorSnapshot{};
    nova::app::WorldObjects mirror{};
    w::DrawSpan spans[kLimit]{};
    w::DirectDraw direct[kLimit]{};
    g::BatchItem batches[kLimit]{};
    w::Store& Worlds() noexcept {
        return *worlds.store;
    }
    bool FromWorld(uint32_t i) const noexcept {
        return mode == Mode::Native || (mode == Mode::Mixed && i % 3 != 1);
    }
#endif
};

Status Service(void* context, nova::RuntimeToken runtime, nova::Stage stage) noexcept {
    auto& h = *static_cast<Host*>(context);
    if (stage == nova::Stage::Start) {
        const Status status = r::ResourceService(&h.service, runtime, stage, h.owns);
#if !defined(NOVA_COMPARE_DIRECT)
        if (status == Status::Ok) {
            return w::WorldService(&h.worlds, runtime, stage, h.ownsWorlds);
        }
#endif
        return status;
    }
    Status stopped = Status::Ok;
#if !defined(NOVA_COMPARE_DIRECT)
    if (h.ownsWorlds) {
        stopped = w::WorldService(&h.worlds, runtime, stage, h.ownsWorlds);
    }
#endif
    const Status store = h.owns ? r::ResourceService(&h.service, runtime, stage, h.owns) : Status::Ok;
    return stopped == Status::Ok ? store : stopped;
}

#if !defined(NOVA_COMPARE_DIRECT)
bool Sync(Host& h) noexcept {
    if (h.mode == Mode::Mirror) {
        // Exercise the unchanged template map, edit, commit and readback.
        return NOVA_CHECK(nova::app::SyncWorldObjects(h.Worlds(), h.mirror, h.output) == Status::Ok);
    }
    uint32_t n = 0;
    for (uint32_t i = 0; i < h.count; ++i) {
        if (h.FromWorld(i)) {
            const p::Sprite& s = h.output.sprites[i];
            h.transforms[n++] = {s.m00, s.m01, s.x, s.m10, s.m11, s.y};
        }
    }
    return NOVA_CHECK(n == h.entities && h.scene.Update(h.Worlds(), h.transforms));
}
#endif

Status Play(void* context, const nova::FrameView& view) noexcept {
    auto& h = *static_cast<Host*>(context);
    if (view.token != h.frame) {
        return Status::Stale;
    }
    // Recover only the missed presentation. Keep the prior output and
    // committed state without reentering C# or replaying the World edit.
    if (h.step == Step::Recover) {
        return Status::Ok;
    }
    const uint64_t start = Ticks();
    if (!NOVA_CHECK(h.game.Play(view, h.output))) {
        return Status::Failed;
    }
    h.current.playTicks = Ticks() - start;
    if (!NOVA_CHECK(h.output.count == h.count && h.output.guid == h.assets.key.guid)) {
        return Status::Failed;
    }
#if !defined(NOVA_COMPARE_DIRECT)
    const uint64_t sync = Ticks();
    if (!Sync(h)) {
        return Status::Failed;
    }
    h.current.syncTicks = Ticks() - sync;
#endif
    return Status::Ok;
}

bool ValidateOutput(const Host& h) noexcept {
    const fixture::Managed& game = h.game;
    if (!NOVA_CHECK(game.state == game.frames && game.batches == game.frames && game.calls == 2 * game.frames &&
                    game.copiedBytes == (10 + 10 * h.count) * 4 * game.frames)) {
        return false;
    }
    for (uint32_t i = 0; i < h.count; ++i) {
        const p::Sprite& s = h.output.sprites[i];
        const float x = static_cast<float>(2 + 12 * (i % 3) + game.state % 2);
        if (!NOVA_CHECK(s.tag == ((game.state << 8) | (i + 1)) && s.objectId == i + 1 && s.texture == 0 &&
                        s.rgba == 0xffffff80 && s.m00 == 36 && s.m11 == 24 && s.m01 == 0 && s.m10 == 0 && s.x == x &&
                        s.y == 12)) {
            return false;
        }
    }
    return true;
}

bool Complete(Host& h, uint64_t device, uint64_t epoch, uint64_t completion, uint32_t count, uint32_t draws,
              Status readback, Status present) noexcept {
    if (!NOVA_CHECK(device && epoch && completion > h.completion && (!h.device || h.device == device) &&
                    (!h.epoch || h.epoch == epoch) && count == h.count && draws == 1 &&
                    readback == (h.Readback() ? Status::Ok : Status::Unavailable) && present == Status::Ok)) {
        return false;
    }
    h.current.records = count;
    h.current.draws = draws;
    h.device = device;
    h.epoch = epoch;
    h.completion = completion;
    ++h.accepted;
    return true;
}

#if defined(NOVA_COMPARE_DIRECT)
#if defined(NOVA_COMPARE_ORDER)
Status TraceDraw(Host&, nova::direct::Pixels, nova::direct::Receipt&) noexcept;
#endif
bool Draw(Host& h, const r::Lease& lease) noexcept {
    for (uint32_t i = 0; i < h.count; ++i) {
        const p::Sprite& s = h.output.sprites[i];
        h.sprites[i] = {h.batch, lease, s.m00, s.m01, s.x, s.m10, s.m11, s.y, s.rgba};
    }
    nova::direct::Pixels pixels{};
    if (h.Readback()) {
        pixels = {h.pixels, sizeof(h.pixels)};
    }
    nova::direct::Receipt rc{};
#if defined(NOVA_COMPARE_ORDER)
    const Status status = TraceDraw(h, pixels, rc);
#else
    const Status status = nova::direct::Draw(*h.config.display, h.frame, h.sprites, h.count, pixels, rc);
#endif
    if (!NOVA_CHECK(status == Status::Ok) || !NOVA_CHECK(rc.version == h.mount.version && rc.frame == h.frame)) {
        return false;
    }
    h.vendor = rc.adapterVendor;
    h.adapter = rc.adapterDevice;
    return Complete(h, rc.device, rc.epoch, rc.completion, rc.records, rc.drawCalls, rc.readback, rc.present);
}
#else
#if defined(NOVA_COMPARE_ORDER)
Status TraceDraw(Host&, const w::DrawRequest&, const g::Output&, g::Receipt&) noexcept;
#endif
bool Draw(Host& h, const r::Lease& lease) noexcept {
    const bool mirror = h.mode == Mode::Mirror;
    if (!mirror && !NOVA_CHECK(h.scene.Capture(h.Worlds(), h.rows))) {
        return false;
    }
    const r::Version& selected = h.mount.version;
    w::Version version{selected.runtime, {}, selected.mount, selected.device};
    memcpy(version.revision, selected.revision.bytes, sizeof(version.revision));
    const r::Key& key = h.assets.key;
    const w::Binding binding{{key.guid, key.localId, key.hasLocalId, key.variant}, version, lease.serial};
    uint32_t scenes = 0;
    uint32_t batches = 0;
    for (uint32_t i = 0; i < h.count; ++i) {
        const p::Sprite& s = h.output.sprites[i];
        const w::DrawStyle style{s.tag, s.rgba, 0};
        if (h.FromWorld(i)) {
            h.spans[i].scene = h.rows[scenes++];
            h.spans[i].scene.style = style;
        } else {
            h.direct[batches] = {{s.m00, s.m01, s.x, s.m10, s.m11, s.y}, binding, style};
            h.batches[batches] = {0, mirror ? 0u : i, mirror ? i : 0u, h.batch};
            h.spans[i].direct = &h.direct[batches++];
            h.spans[i].count = 1;
        }
    }
    // The template emits one direct span after SyncWorldObjects has read back
    // every transform. The mixed producer interleaves single direct instances.
    if (mirror) {
        h.spans[0].count = h.count;
    }
    const w::DrawView view{1, 1, 1, 0, h.spans, mirror ? 1u : h.count};
    w::DrawRequest request{h.frame, {}, version, h.frame.frameId, &view, 1};
    memcpy(request.buildId, h.mount.buildId.bytes, sizeof(request.buildId));
    g::Output output{nullptr, 0, batches ? h.batches : nullptr, batches};
    if (h.Readback()) {
        output.readback = {h.pixels, sizeof(h.pixels)};
    }
    g::Receipt& rc = h.receipt;
#if defined(NOVA_COMPARE_ORDER)
    const Status status = TraceDraw(h, request, output, rc);
#else
    const Status status = g::Draw(*h.config.display, h.Worlds(), h.frame, request, output, rc);
#endif
    const bool released = mirror || NOVA_CHECK(h.scene.Release(h.Worlds(), h.rows));
    return released && NOVA_CHECK(status == Status::Ok && rc.mount.version == selected && rc.frame == h.frame) &&
           Complete(h, rc.token.device, rc.token.epoch, rc.token.value, rc.records, rc.drawCalls, rc.readback,
                    rc.present);
}
#endif

Status Submit(void* context, nova::FrameToken frame) noexcept {
    auto& h = *static_cast<Host*>(context);
    const uint64_t start = Ticks();
    r::Lease lease{};
    if (!NOVA_CHECK(h.frame == frame) ||
        (h.batch.serial && !NOVA_CHECK(r::AcquireBatch(h.Assets(), h.batch, lease).status == Status::Ok))) {
        return Status::Failed;
    }
    const bool ok = Draw(h, lease);
    const bool released = !lease.serial || NOVA_CHECK(r::Release(h.Assets(), lease).status == Status::Ok);
    h.current.submitTicks = Ticks() - start;
    return ok && released ? Status::Ok : Status::Failed;
}

bool Inspect(Host& h) noexcept {
    r::Stats cpu{};
    if (!NOVA_CHECK(r::Inspect(h.Assets(), cpu).status == Status::Ok && !cpu.retired && !cpu.work && !cpu.receipts)) {
        return false;
    }
    h.current.readers = cpu.readers;
    h.current.cpuBytes = cpu.active;
#if !defined(NOVA_COMPARE_DIRECT)
    g::Stats gpu{};
    w::WorldInfo info{};
    const bool mirror = h.mode == Mode::Mirror;
    const bool world =
        mirror ? w::QueryWorld(h.Worlds(), h.mirror.world, info).status == Status::Ok : h.scene.Info(h.Worlds(), info);
    if (!NOVA_CHECK(world && info.entities == h.entities && info.components == (mirror ? 0u : h.entities)) ||
        !NOVA_CHECK(g::Inspect(*h.config.display, gpu) == Status::Ok && gpu.state == g::State::Ready &&
                    gpu.submitted == h.accepted && gpu.presented == h.accepted && gpu.uploads == 1 && gpu.images == 1 &&
                    gpu.active == sizeof(fixture::kRgba))) {
        return false;
    }
    h.vendor = gpu.adapterVendor;
    h.adapter = gpu.adapterDevice;
#endif
    return true;
}

bool Frame(Host& h, Step step, FILE* images) noexcept {
    h.step = step;
    h.current = {};
    const uint64_t prior = h.completion;
    const uint64_t previousGame = h.game.frames;
    const uint64_t next = h.frame.frameId + 1;
    const bool omit = step == Step::Omit;
    h.frame = {};
    if (h.Readback()) {
        memset(h.pixels, 0xa5, sizeof(h.pixels));
    }
    ULONG64 cycles = 0;
    ULONG64 endCycles = 0;
    if (!NOVA_CHECK(QueryThreadCycleTime(GetCurrentThread(), &cycles))) {
        return false;
    }
    const uint64_t start = Ticks();
    if (!NOVA_CHECK(nova::Pump(h.runtime) == Status::Ok) ||
        !NOVA_CHECK(nova::BeginFrame(h.runtime, {next * 16666667, true}, h.frame) == Status::Ok)) {
        return false;
    }
    const Status dispatch = nova::DispatchFrame(h.runtime, h.frame, {&h, Play, omit ? nullptr : Submit});
    nova::FrameReport report{};
    const Status end = nova::EndFrame(h.runtime, h.frame, report);
    h.current.frameTicks = Ticks() - start;
    if (!NOVA_CHECK(QueryThreadCycleTime(GetCurrentThread(), &endCycles) && endCycles >= cycles) ||
        !NOVA_CHECK(dispatch == Status::Ok && end == Status::Ok && report.firstError == Status::Ok &&
                    report.submitted == !omit && report.entered && report.closed && report.token == h.frame &&
                    h.frame.frameId == next && h.game.frames == previousGame + (step == Step::Recover ? 0 : 1) &&
                    (h.completion == prior) == omit) ||
        !ValidateOutput(h) || !Inspect(h)) {
        return false;
    }
    h.current.threadCycles = endCycles - cycles;
    h.current.frame = h.game.frames;
    h.current.tokenFrame = h.frame.frameId;
    h.current.state = h.game.state;
    h.current.batches = h.game.batches;
    h.current.calls = h.game.calls;
    h.current.copiedBytes = h.game.copiedBytes;
    return !h.Readback() || NOVA_CHECK(fwrite(h.pixels, 1, sizeof(h.pixels), images) == sizeof(h.pixels));
}

#if !defined(NOVA_COMPARE_DIRECT)
bool SaveSnapshot(Host& h) noexcept {
    if (h.mode != Mode::Mirror) {
        memcpy(h.original, h.transforms, sizeof(h.original));
        return NOVA_CHECK(h.scene.Capture(h.Worlds(), h.old));
    }
    return NOVA_CHECK(w::Capture(h.Worlds(), h.mirror.world, h.mirrorSnapshot).status == Status::Ok);
}

bool CheckSnapshot(Host& h) noexcept {
    if (h.mode != Mode::Mirror) {
        return NOVA_CHECK(h.original[0].m02 != h.transforms[0].m02 && h.scene.Check(h.Worlds(), h.old, h.original));
    }
    w::SnapshotView view{};
    if (!NOVA_CHECK(w::ReadSnapshot(h.Worlds(), h.mirrorSnapshot, view).status == Status::Ok &&
                    view.info.entities == h.count && !view.info.components && view.entities)) {
        return false;
    }
    for (uint32_t i = 0; i < h.count; ++i) {
        const w::EntityView& entity = view.entities[i];
        const uint64_t id = entity.origin.node;
        if (!NOVA_CHECK(id && id <= h.count && h.mirror.live[id - 1].entity == entity.ref &&
                        entity.world.m02 == static_cast<float>(3 + 12 * ((id - 1) % 3)) &&
                        entity.world.m02 != h.output.sprites[id - 1].x)) {
            return false;
        }
    }
    return true;
}

bool ReleaseSnapshot(Host& h) noexcept {
    if (h.old[0].snapshot.serial) {
        return NOVA_CHECK(h.scene.Release(h.Worlds(), h.old));
    }
    if (h.mirrorSnapshot.serial) {
        if (!NOVA_CHECK(w::ReleaseSnapshot(h.Worlds(), h.mirrorSnapshot).status == Status::Ok)) {
            return false;
        }
        h.mirrorSnapshot = {};
    }
    return true;
}
#endif

[[maybe_unused]] bool OmitAndRecover(Host& h, FILE* images) noexcept {
    if (!Frame(h, Step::Capture, images) || !NOVA_CHECK(h.game.state == 1)) {
        return false;
    }
#if !defined(NOVA_COMPARE_DIRECT)
    if (!SaveSnapshot(h)) {
        return false;
    }
#endif
    if (!Frame(h, Step::Omit, images) || !NOVA_CHECK(h.game.state == 2 && h.accepted == 1)) {
        return false;
    }
#if !defined(NOVA_COMPARE_DIRECT)
    if (!CheckSnapshot(h)) {
        return false;
    }
#endif
    const Sample missed = h.current;
    if (!Frame(h, Step::Recover, images) ||
        !NOVA_CHECK(h.game.state == missed.state && h.game.calls == missed.calls && h.game.batches == missed.batches &&
                    h.game.copiedBytes == missed.copiedBytes && h.accepted == 2)) {
        return false;
    }
#if !defined(NOVA_COMPARE_DIRECT)
    if (!CheckSnapshot(h) || !ReleaseSnapshot(h)) {
        return false;
    }
#endif
    return Frame(h, Step::Capture, images) && NOVA_CHECK(h.game.state == 3 && h.accepted == 3);
}

bool Start(Host& h, HWND window, wchar_t** args) noexcept {
    const r::Key key = h.assets.key;
    if (!NOVA_CHECK(nova::Start(h.runtime) == Status::Ok && h.service.store) ||
        !NOVA_CHECK(r::Mount(h.Assets(), h.assets.input, h.mount).status == Status::Ok && h.mount.entries == 1) ||
        !NOVA_CHECK(r::EnableChanges(h.Assets()).status == Status::Ok)) {
        return false;
    }
#if defined(NOVA_COMPARE_DIRECT)
    h.config = {window, kWidth, kHeight};
    if (!NOVA_CHECK(nova::direct::Open(h.Assets(), h.config) == Status::Ok && h.config.display)) {
        return false;
    }
#else
    h.config.surface = {window, nullptr, kWidth, kHeight};
    if (!NOVA_CHECK(h.worlds.store && r::IncludeWorlds(h.Assets(), h.worlds).status == Status::Ok) ||
        !NOVA_CHECK(g::Open(h.Assets(), h.config) == Status::Ok && h.config.display)) {
        return false;
    }
    h.entities = h.count - (h.mode == Mode::Mixed ? (h.count + 1) / 3 : 0u);
    if (h.mode != Mode::Mirror) {
        const w::TextureKey texture{key.guid, key.localId, key.hasLocalId, key.variant};
        if (!NOVA_CHECK(h.scene.Open(h.Worlds(), texture, h.entities))) {
            return false;
        }
        h.opened = true;
    }
#endif
    if (h.mode != Mode::Native && !NOVA_CHECK(r::Track(h.Assets(), {key}, h.batch).status == Status::Ok)) {
        return false;
    }
    h.attached = h.game.Open(h.runtime, args[6], args[7], args[8], h.count);
    return NOVA_CHECK(h.attached && nova::Pump(h.runtime) == Status::Ok);
}

bool Stop(Host& h) noexcept {
    bool ok = !h.attached || NOVA_CHECK(h.game.Close());
    if (h.batch.serial) {
        ok = NOVA_CHECK(r::Untrack(h.Assets(), h.batch).status == Status::Ok) && ok;
    }
#if !defined(NOVA_COMPARE_DIRECT)
    ok = ReleaseSnapshot(h) && ok;
    if (h.opened) {
        ok = NOVA_CHECK(h.scene.Close(h.Worlds())) && ok;
    }
    if (h.mirror.world.generation) {
        ok = NOVA_CHECK(w::CloseWorld(h.Worlds(), h.mirror.world).status == Status::Ok) && ok;
    }
#endif
    ok = NOVA_CHECK(nova::RequestStop(h.runtime) == Status::Ok) && ok;
    const ULONGLONG start = GetTickCount64();
    do {
        const Status status = nova::Pump(h.runtime);
        if (status == Status::Pending) {
            Sleep(1);
            continue;
        }
        nova::RuntimeInfo info{};
        const Status query = nova::QueryRuntime(h.runtime, info);
        const Status release = nova::Release(h.runtime);
#if !defined(NOVA_COMPARE_DIRECT)
        ok = NOVA_CHECK(!h.worlds.store && !h.ownsWorlds) && ok;
#endif
        return NOVA_CHECK(status == Status::Ok && query == Status::Ok && info.state == nova::RuntimeState::Stopped &&
                          release == Status::Ok && !h.service.store && !h.owns && !h.config.display &&
                          nova::QueryRuntime(h.runtime, info) == Status::Stale) &&
               ok;
    } while (GetTickCount64() - start < 30000);
    return false;
}

#if defined(NOVA_COMPARE_ORDER)
// The independent order test uses this same bridge. Its tracked identities
// and injected permutations are absent from both timed executables.
bool Measure(Host& h, FILE* images) noexcept;
void Report(const Host& h, LONGLONG frequency) noexcept;
#else
bool Measure(Host& h, FILE* images) noexcept {
    if (!OmitAndRecover(h, images)) {
        return false;
    }
    for (uint32_t i = 0; i < kWarmup; ++i) {
        if (!Frame(h, Step::Warmup, images)) {
            return false;
        }
    }
    // The timed interval excludes output checks, file I/O, and synchronous
    // captures. Submission can include back pressure and display waits.
    for (Sample& sample : h.samples) {
        if (!Frame(h, Step::Timed, images)) {
            return false;
        }
        sample = h.current;
    }
    if (!Frame(h, Step::Capture, images)) {
        return false;
    }
#if !defined(NOVA_COMPARE_DIRECT)
    bool complete = false;
    const ULONGLONG start = GetTickCount64();
    do {
        if (!NOVA_CHECK(g::Completed(*h.config.display, h.receipt.token, complete) == Status::Ok)) {
            return false;
        }
        if (!complete) {
            Sleep(1);
        }
    } while (!complete && GetTickCount64() - start < 30000);
    if (!NOVA_CHECK(complete)) {
        return false;
    }
#endif
    return NOVA_CHECK(h.accepted == h.game.frames && h.game.frames == 4 + kWarmup + kSamples &&
                      h.frame.frameId == h.game.frames + 1);
}

void Report(const Host& h, LONGLONG frequency) noexcept {
    for (const Sample& s : h.samples) {
        printf("sample mode=%s count=%u frame=%llu tokenFrame=%llu state=%llu batches=%llu calls=%llu "
               "copiedBytes=%llu entities=%u records=%u draws=%u readers=%u cpuBytes=%llu "
               "frameTicks=%llu playTicks=%llu syncTicks=%llu submitTicks=%llu threadCycles=%llu\n",
               h.name, h.count, s.frame, s.tokenFrame, s.state, s.batches, s.calls, s.copiedBytes, h.entities,
               s.records, s.draws, s.readers, s.cpuBytes, s.frameTicks, s.playTicks, s.syncTicks, s.submitTicks,
               s.threadCycles);
    }
    printf("complete mode=%s count=%u adapter=%04x:%04x frequency=%lld accepted=%llu games=%llu "
           "device=%llu epoch=%llu completion=%llu missed=1 recovered=1 snapshot=%s cleanup=ok\n",
           h.name, h.count, h.vendor, h.adapter, frequency, h.accepted, h.game.frames, h.device, h.epoch, h.completion,
           h.mode == Mode::Direct ? "none" : "verified");
}
#endif

bool Run(HWND window, wchar_t** args) noexcept {
    Host h{};
#if defined(NOVA_COMPARE_DIRECT)
    if (wcscmp(args[1], L"direct")) {
        return false;
    }
#else
    if (!wcscmp(args[1], L"native")) {
        h.mode = Mode::Native;
        h.name = "native";
    } else if (!wcscmp(args[1], L"mixed")) {
        h.mode = Mode::Mixed;
        h.name = "mixed";
    } else if (!wcscmp(args[1], L"mirror")) {
        h.mode = Mode::Mirror;
        h.name = "mirror";
    } else {
        return false;
    }
    h.worlds.resources = r::WorldResources(h.service);
    h.scene.Configure(h.worlds);
#endif
    h.count = !wcscmp(args[2], L"3") ? 3u : (!wcscmp(args[2], L"128") ? 128u : 0u);
    char compatibility[65]{};
    char delivery[65]{};
    LARGE_INTEGER frequency{};
    const nova::RuntimeConfig config{&h, Service};
    if (!NOVA_CHECK(h.count && QueryPerformanceFrequency(&frequency) && frequency.QuadPart > 0) ||
        !NOVA_CHECK(WideCharToMultiByte(CP_UTF8, 0, args[3], -1, compatibility, 65, nullptr, nullptr) == 65 &&
                    WideCharToMultiByte(CP_UTF8, 0, args[4], -1, delivery, 65, nullptr, nullptr) == 65) ||
        !NOVA_CHECK(h.assets.Open("content", compatibility, delivery)) ||
        !NOVA_CHECK(nova::CreateRuntime(nova::kRuntimeVersion, sizeof(config), &config, h.runtime) == Status::Ok)) {
        return false;
    }
    FILE* images = nullptr;
    const bool ran =
        NOVA_CHECK(_wfopen_s(&images, args[5], L"wb") == 0 && images) && Start(h, window, args) && Measure(h, images);
    const bool closed = !images || NOVA_CHECK(fclose(images) == 0);
    if (!Stop(h) || !closed || !ran || !NOVA_CHECK(h.assets.Released())) {
        return false;
    }
    Report(h, frequency.QuadPart);
    return true;
}
} // namespace

int wmain(int argc, wchar_t** argv) {
    if (argc != 9) {
        return 2;
    }
    HWND window = CreateWindowExW(WS_EX_TOOLWINDOW, L"STATIC", L"Batch comparison", WS_POPUP, 0, 0, kWidth, kHeight,
                                  nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    if (!NOVA_CHECK(window != nullptr)) {
        return 1;
    }
    const bool ok = Run(window, argv);
    return NOVA_CHECK(DestroyWindow(window)) && ok ? 0 : 1;
}

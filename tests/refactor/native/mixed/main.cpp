#include <nova/graphics.hpp>
#include <nova/world_resources_bridge.hpp>
#if defined(NOVA_MIXED_FAULT)
#include <nova/graphics_test.hpp>
#include <nova/graphics_trace.hpp>
#endif

#include "assets.hpp"
#include "scene.hpp"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <stdio.h>
#include <string.h>

namespace {
namespace g = nova::graphics;
namespace r = nova::resources;
namespace w = nova::world;
using nova::FrameToken;
using nova::Status;

constexpr uint32_t kWidth = 64;
constexpr uint32_t kHeight = 48;
constexpr uint32_t kBytes = kWidth * kHeight * 4;
constexpr uint32_t kTint = 0xffffff80;
constexpr float kDepth = 0.5f;
// At (31,16) A samples blue, B green and C red. All three cover this pixel.
constexpr w::Matrix kAC[]{{36, 0, 2, 0, 24, 12}, {36, 0, 26, 0, 24, 12}};
constexpr w::Matrix kB{36, 0, 14, 0, 24, 12};
static_assert(fixture::kWidth == 3 && fixture::kHeight == 2);

bool Check(bool ok, int line, const char* expression) noexcept {
    if (!ok) {
        fprintf(stderr, "mixed failure at line %d (%s)\n", line, expression);
    }
    return ok;
}
#define NOVA_CHECK(...) Check((__VA_ARGS__), __LINE__, #__VA_ARGS__)

enum class Order { Batched, Separate, Reverse };
struct Host {
    fixture::Assets assets{};
    fixture::Scene scene{};
    nova::RuntimeToken runtime{};
    r::ServiceConfig resources{};
    w::ServiceConfig worlds{};
    bool ownsResources = false;
    bool ownsWorlds = false;
    bool opened = false;
    g::Config config{};
    g::Receipt receipt{};
    r::MountInfo mount{};
    r::Batch batch{};
    w::WorldInfo baseline{};
    FrameToken frame{};
    FrameToken previous{};
    FrameToken first{};
    Order order = Order::Batched;
    uint32_t games = 0;
    uint32_t rejected = 0;
    uint32_t captures = 0;
    uint32_t observations = 0;
    uint8_t pixels[kBytes]{};

    g::Display& Screen() noexcept {
        return *config.display;
    }
    r::Store& Assets() noexcept {
        return *resources.store;
    }
    w::Store& Worlds() noexcept {
        return *worlds.store;
    }
};

Status Service(void* context, nova::RuntimeToken runtime, nova::Stage stage) noexcept {
    auto& h = *static_cast<Host*>(context);
    if (stage == nova::Stage::Start) {
        const Status s = r::ResourceService(&h.resources, runtime, stage, h.ownsResources);
        return s == Status::Ok ? w::WorldService(&h.worlds, runtime, stage, h.ownsWorlds) : s;
    }
    const Status world = h.ownsWorlds ? w::WorldService(&h.worlds, runtime, stage, h.ownsWorlds) : Status::Ok;
    const Status store =
        h.ownsResources ? r::ResourceService(&h.resources, runtime, stage, h.ownsResources) : Status::Ok;
    return world == Status::Ok ? store : world;
}

Status Game(void* context, const nova::FrameView& view) noexcept {
    auto& h = *static_cast<Host*>(context);
    ++h.games;
    r::MountInfo current{};
    if (h.frame != view.token || r::FrameMount(h.Assets(), view.token, current).status != Status::Ok ||
        current.version != h.mount.version || current.delivery != h.mount.delivery) {
        return Status::Stale;
    }
    return Status::Ok;
}

#if defined(NOVA_MIXED_FAULT)
struct Observation {
    const Host& host;
    const w::DrawSpan* declared;
    uint32_t calls = 0;
    bool valid = false;
};

// Borrow the accepted packet only during this callback. No service reentry.
void Observe(void* context, const w::DrawFrame& frame, const g::Output& output, const g::Receipt& receipt) noexcept {
    auto& proof = *static_cast<Observation*>(context);
    const Host& h = proof.host;
    ++proof.calls;
    const bool separate = h.order == Order::Separate;
    if (!NOVA_CHECK(frame.frame == h.frame && receipt.frame == frame.frame && frame.viewCount == 1 &&
                    frame.recordCount == 3 && frame.runCount == (separate ? 3u : 1u) &&
                    frame.runCount == receipt.drawCalls && frame.records && frame.runs && output.batchCount == 1 &&
                    output.batches && output.batches[0].batch == h.batch && output.batches[0].view == 0 &&
                    output.batches[0].span == 1 && output.batches[0].item == 0)) {
        return;
    }
    for (uint32_t i = 0; i < frame.runCount; ++i) {
        const w::DrawRun& run = frame.runs[i];
        if (!NOVA_CHECK(run.first == i && run.count == (separate ? 1u : 3u) && run.slotCount == 1)) {
            return;
        }
    }
    for (uint32_t i = 0; i < 3; ++i) {
        const w::DrawRecord& row = frame.records[i];
        const w::DrawSpan& source = proof.declared[i];
        const w::DrawStyle& style = source.direct ? source.direct->style : source.scene.style;
        if (!NOVA_CHECK(row.stableOrder == i + 1 && row.span == i && row.item == 0 &&
                        row.group.mode == w::DrawOrder::TransparentDepth && row.style.depth == kDepth &&
                        row.style.rgba == kTint && row.style.tag == style.tag && row.textureSlot == 0 &&
                        row.texture.key.guid == h.assets.key.guid && row.texture.lease &&
                        row.component == source.scene.component && row.textureField == source.scene.textureField &&
                        row.snapshot.serial == source.scene.snapshot.serial &&
                        row.snapshot.world == source.scene.snapshot.world &&
                        (row.component == w::ComponentRef{}) == (i == 1))) {
            return;
        }
    }
    proof.valid = true;
}
#endif

bool CheckFirst(Host& h, const w::SceneDraw* pair) noexcept {
    const r::Key key = h.assets.key;
    FrameToken image{};
    FrameToken batch{};
    if (!NOVA_CHECK(g::First(h.Screen(), key, image) == Status::Ok && image == h.first) ||
        !NOVA_CHECK(g::First(h.Screen(), h.batch, key, batch) == Status::Ok && batch == h.first)) {
        return false;
    }
    for (uint32_t i = 0; i < 2; ++i) {
        FrameToken first{};
        if (!NOVA_CHECK(g::First(h.Screen(), pair[i].component, pair[i].textureField, key, first) == Status::Ok &&
                        first == h.first)) {
            return false;
        }
    }
    return true;
}

bool Draw(Host& h, const w::SceneDraw* pair, const r::Lease& lease) noexcept {
    const r::Key& key = lease.key;
    const r::Version& version = lease.version;
    w::Binding binding{{key.guid, key.localId, key.hasLocalId, key.variant},
                       {version.runtime, {}, version.mount, version.device},
                       lease.serial};
    memcpy(binding.version.revision, version.revision.bytes, sizeof(binding.version.revision));
    const w::DirectDraw middle{kB, binding, {'B', kTint, kDepth}};
    w::DrawSpan spans[3]{};
    const uint32_t left = h.order == Order::Reverse ? 2u : 0u;
    spans[left].scene = pair[0];
    spans[left].scene.style = {'A', kTint, kDepth};
    spans[1].direct = &middle;
    spans[1].count = 1;
    spans[2 - left].scene = pair[1];
    spans[2 - left].scene.style = {'C', kTint, kDepth};
    for (int32_t i = 0; i < 3; ++i) {
        spans[i].group.mode = w::DrawOrder::TransparentDepth;
        // Only the reference pass breaks the run. No texture or depth changes.
        spans[i].group.groupOrder = h.order == Order::Separate ? i : 0;
    }
    const w::DrawView view{1, 1, 1, 0, spans, 3};
    w::DrawRequest request{h.frame, {}, binding.version, h.frame.frameId, &view, 1};
    memcpy(request.buildId, h.mount.buildId.bytes, sizeof(request.buildId));
    const g::BatchItem batch{0, 1, 0, h.batch};
    const g::Output output{nullptr, 0, &batch, 1, {h.pixels, kBytes}};
    memset(h.pixels, 0xa5, kBytes);
    if (h.previous.frameId) {
        // Use both stale tokens together, with valid inputs and a fresh submission
        // number. Comparing the two tokens or checking replay alone cannot reject it.
        w::DrawRequest late = request;
        late.frame = h.previous;
        const g::Receipt prior = h.receipt;
        if (!NOVA_CHECK(g::Draw(h.Screen(), h.Worlds(), h.previous, late, output, h.receipt) == Status::Stale) ||
            !NOVA_CHECK(h.receipt.token == prior.token && h.receipt.frame == prior.frame &&
                        h.receipt.submission == prior.submission && h.receipt.drawCalls == prior.drawCalls)) {
            return false;
        }
        for (const uint8_t byte : h.pixels) {
            if (!NOVA_CHECK(byte == 0xa5)) {
                return false;
            }
        }
        ++h.rejected;
    }
#if defined(NOVA_MIXED_FAULT)
    Observation proof{h, spans};
    const Status status =
        g::DrawObserved(h.Screen(), h.Worlds(), h.frame, request, output, h.receipt, {&proof, Observe});
    if (!NOVA_CHECK(status == Status::Ok && proof.calls == 1 && proof.valid)) {
        return false;
    }
    ++h.observations;
#else
    if (!NOVA_CHECK(g::Draw(h.Screen(), h.Worlds(), h.frame, request, output, h.receipt) == Status::Ok)) {
        return false;
    }
#endif
    return CheckFirst(h, pair);
}

Status Submit(void* context, FrameToken frame) noexcept {
    auto& h = *static_cast<Host*>(context);
    w::SceneDraw pair[2]{};
    if (!NOVA_CHECK(h.frame == frame && h.scene.Capture(h.Worlds(), pair))) {
        return Status::Failed;
    }
    r::Lease lease{};
    const bool drawn = NOVA_CHECK(pair[0].snapshot.serial && pair[0].snapshot.serial == pair[1].snapshot.serial &&
                                  pair[0].component.entity != pair[1].component.entity) &&
                       NOVA_CHECK(r::AcquireBatch(h.Assets(), h.batch, lease).status == Status::Ok) &&
                       Draw(h, pair, lease);
    // Return both input owners before inspecting the saved packet or recovering.
    const bool returned = !lease.serial || NOVA_CHECK(r::Release(h.Assets(), lease).status == Status::Ok);
    const bool released = NOVA_CHECK(h.scene.Release(h.Worlds(), pair));
    return drawn && returned && released ? Status::Ok : Status::Failed;
}

bool DrainFrame(Host& h, g::Stats& stats) noexcept {
    const ULONGLONG start = GetTickCount64();
    do {
        bool complete = false;
        if (!NOVA_CHECK(nova::Pump(h.runtime) == Status::Ok && g::Inspect(h.Screen(), stats) == Status::Ok) ||
            !NOVA_CHECK(g::Completed(h.Screen(), h.receipt.token, complete) == Status::Ok)) {
            return false;
        }
        if (complete && !stats.pending) {
            return true;
        }
        Sleep(1);
    } while (GetTickCount64() - start < 30000);
    return false;
}

bool Capture(Host& h, FILE* file, bool redraw) noexcept {
    const g::Receipt& rc = h.receipt;
    const bool reverse = h.order == Order::Reverse;
    const uint8_t* pixel = h.pixels + (16 * kWidth + 31) * 4;
    g::Stats gpu{};
    r::Stats cpu{};
    w::WorldInfo info{};
    if (!NOVA_CHECK(rc.frame == h.frame && rc.submission == h.frame.frameId && rc.redrawn == redraw && rc.token.value &&
                    rc.token.epoch && rc.token.runtime == h.runtime && rc.mount.version == h.mount.version &&
                    rc.width == kWidth && rc.height == kHeight && rc.records == 3 &&
                    rc.drawCalls == (h.order == Order::Separate ? 3u : 1u) && rc.readback == Status::Ok &&
                    rc.present == Status::Ok) ||
        !NOVA_CHECK(pixel[0] == (reverse ? 32 : 128) && pixel[1] == 64 && pixel[2] == (reverse ? 128 : 32) &&
                    pixel[3] == 255) ||
        !NOVA_CHECK(DrainFrame(h, gpu) && r::Inspect(h.Assets(), cpu).status == Status::Ok) ||
        !NOVA_CHECK(h.scene.Check(h.Worlds(), info) && info.entities == 2 && info.components == 2 &&
                    info.revision == h.baseline.revision && info.advances == h.baseline.advances)) {
        return false;
    }
    ++h.captures;
    printf("frame=%llu device=%llu adapter=%04x:%04x order=%s draws=%u redraw=%u games=%u entities=%u "
           "readers=%u cpuBytes=%llu gpuBytes=%llu images=%u uploads=%llu uploaded=%llu vertexBytes=%llu "
           "submitted=%llu presented=%llu\n",
           h.frame.frameId, gpu.device, gpu.adapterVendor, gpu.adapterDevice, reverse ? "CBA" : "ABC", rc.drawCalls,
           static_cast<unsigned>(redraw), h.games, info.entities, cpu.readers, cpu.active, gpu.active, gpu.images,
           gpu.uploads, gpu.uploaded, gpu.vertexBytes, gpu.submitted, gpu.presented);
    // A and C own two component readers, B one tracked reader. The last
    // accepted packet retains just one additional reader for this image.
    return NOVA_CHECK(gpu.state == g::State::Ready && gpu.device == rc.token.device && gpu.images == 1 &&
                      gpu.active == sizeof(fixture::kRgba) && !gpu.retired && !gpu.candidate && !gpu.staging &&
                      gpu.submitted == h.captures && gpu.presented == h.captures && cpu.readers == 4 && !cpu.retired &&
                      !cpu.work && !cpu.receipts) &&
           NOVA_CHECK(fwrite(h.pixels, 1, kBytes, file) == kBytes);
}

bool Frame(Host& h, FILE* file, Order order) noexcept {
    h.order = order;
    h.previous = h.frame;
    h.frame = {};
    const uint64_t next = h.games + 1;
    if (!NOVA_CHECK(nova::BeginFrame(h.runtime, {next * 16666667, true}, h.frame) == Status::Ok)) {
        return false;
    }
    if (!h.first.frameId) {
        h.first = h.frame;
    }
    const Status dispatch = nova::DispatchFrame(h.runtime, h.frame, {&h, Game, Submit});
    nova::FrameReport report{};
    const Status end = nova::EndFrame(h.runtime, h.frame, report);
    return NOVA_CHECK(dispatch == Status::Ok && end == Status::Ok && report.firstError == Status::Ok) &&
           NOVA_CHECK(report.submitted && report.entered && report.closed && report.token == h.frame &&
                      h.frame.frameId == next && h.games == next) &&
           Capture(h, file, false);
}

#if defined(NOVA_MIXED_FAULT)
bool Recover(Host& h, FILE* file) noexcept {
    // Remove the idle process-local test device after both snapshot and batch
    // leases have been returned. The queued CPU packet must stand on its own.
    const g::Receipt saved = h.receipt;
    const uint32_t games = h.games;
    bool unchanged = true;
    g::Stats stats{};
    memset(h.pixels, 0xa5, kBytes);
    const g::Pixels pixels{h.pixels, kBytes};
    if (!NOVA_CHECK(g::test::RemoveLocal(h.Screen()) == Status::Ok) ||
        !NOVA_CHECK(g::Inspect(h.Screen(), stats) == Status::Ok && stats.state == g::State::Lost) ||
        !NOVA_CHECK(g::Completed(h.Screen(), saved.token, unchanged) == Status::Stale && unchanged) ||
        !NOVA_CHECK(g::Redraw(h.Screen(), pixels, h.receipt) == Status::Unavailable &&
                    h.receipt.token == saved.token) ||
        !NOVA_CHECK(g::Recover(h.Screen(), h.config.surface) == Status::Ok)) {
        return false;
    }
    const ULONGLONG start = GetTickCount64();
    do {
        if (!NOVA_CHECK(nova::Pump(h.runtime) == Status::Ok)) {
            return false;
        }
        const Status status = g::Redraw(h.Screen(), pixels, h.receipt);
        if (status == Status::Pending && h.receipt.token == saved.token) {
            Sleep(1);
            continue;
        }
        return NOVA_CHECK(status == Status::Ok && h.receipt.token.device > saved.token.device &&
                          h.receipt.frame == saved.frame && h.games == games) &&
               NOVA_CHECK(g::Completed(h.Screen(), saved.token, unchanged) == Status::Stale && unchanged) &&
               Capture(h, file, true);
    } while (GetTickCount64() - start < 30000);
    return false;
}
#endif

bool Exercise(Host& h, FILE* file) noexcept {
    const r::Key& key = h.assets.key;
    if (!NOVA_CHECK(nova::Start(h.runtime) == Status::Ok && h.resources.store && h.worlds.store) ||
        !NOVA_CHECK(r::Mount(h.Assets(), h.assets.input, h.mount).status == Status::Ok && h.mount.entries == 1) ||
        !NOVA_CHECK(r::EnableChanges(h.Assets()).status == Status::Ok) ||
        !NOVA_CHECK(r::IncludeWorlds(h.Assets(), h.worlds).status == Status::Ok) ||
        !NOVA_CHECK(g::Open(h.Assets(), h.config) == Status::Ok && h.config.display) ||
        !NOVA_CHECK(h.scene.Open(h.Worlds(), {key.guid, key.localId, key.hasLocalId, key.variant}, kAC))) {
        return false;
    }
    h.opened = true;
    if (!NOVA_CHECK(h.scene.Check(h.Worlds(), h.baseline) && h.baseline.entities == 2) ||
        !NOVA_CHECK(r::Track(h.Assets(), {key}, h.batch).status == Status::Ok && nova::Pump(h.runtime) == Status::Ok) ||
        !Frame(h, file, Order::Batched) || !Frame(h, file, Order::Separate) || !Frame(h, file, Order::Reverse)) {
        return false;
    }
#if defined(NOVA_MIXED_FAULT)
    if (!Recover(h, file)) {
        return false;
    }
#endif
    return Frame(h, file, Order::Batched) && NOVA_CHECK(h.games == 4 && h.rejected == 3);
}

bool Stop(Host& h) noexcept {
    bool ok = !h.batch.serial || NOVA_CHECK(r::Untrack(h.Assets(), h.batch).status == Status::Ok);
    if (h.opened) {
        ok = NOVA_CHECK(h.scene.Close(h.Worlds())) && ok;
    }
    ok = NOVA_CHECK(nova::RequestStop(h.runtime) == Status::Ok) && ok;
    const ULONGLONG start = GetTickCount64();
    do {
        const Status status = nova::Pump(h.runtime);
        if (status == Status::Pending) {
            Sleep(1);
            continue;
        }
        nova::RuntimeInfo info{};
        const Status queried = nova::QueryRuntime(h.runtime, info);
        const Status released = nova::Release(h.runtime);
        return NOVA_CHECK(status == Status::Ok && queried == Status::Ok && info.state == nova::RuntimeState::Stopped &&
                          !h.worlds.store && !h.resources.store && !h.ownsWorlds && !h.ownsResources &&
                          !h.config.display && released == Status::Ok &&
                          nova::QueryRuntime(h.runtime, info) == Status::Stale) &&
               ok;
    } while (GetTickCount64() - start < 30000);
    return false;
}

bool Run(HWND window, char** args) noexcept {
    Host host{};
    host.config.surface = {window, nullptr, kWidth, kHeight};
    host.worlds.resources = r::WorldResources(host.resources);
    host.scene.Configure(host.worlds);
    const nova::RuntimeConfig config{&host, Service};
    if (!NOVA_CHECK(host.assets.Open(args[1], args[2], args[3])) ||
        !NOVA_CHECK(nova::CreateRuntime(nova::kRuntimeVersion, sizeof(config), &config, host.runtime) == Status::Ok)) {
        return false;
    }
    FILE* file = nullptr;
    const bool rendered = NOVA_CHECK(fopen_s(&file, args[4], "wb") == 0 && file) && Exercise(host, file);
    const bool closed = !file || NOVA_CHECK(fclose(file) == 0);
    if (!Stop(host) || !closed || !rendered || !NOVA_CHECK(host.assets.Released())) {
        return false;
    }
    printf("mixed=ok captures=%u stale=%u observed=%u history=ok cleanup=ok\n", host.captures, host.rejected,
           host.observations);
    return true;
}
} // namespace

int main(int argc, char** argv) {
    if (argc != 5) {
        return 2;
    }
    HWND window = CreateWindowExW(WS_EX_TOOLWINDOW, L"STATIC", L"Mixed runs", WS_POPUP, 0, 0, kWidth, kHeight, nullptr,
                                  nullptr, GetModuleHandleW(nullptr), nullptr);
    if (!NOVA_CHECK(window != nullptr)) {
        return 1;
    }
    const bool ok = Run(window, argv);
    return NOVA_CHECK(DestroyWindow(window)) && ok ? 0 : 1;
}

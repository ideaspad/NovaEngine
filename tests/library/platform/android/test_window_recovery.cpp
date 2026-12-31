// CPU regression for Android window replacement with a live application batch.
// The fixture owns no platform window and makes no driver calls.
#include "graphics_internal.hpp"
#include "store.hpp"

#include <stdio.h>
#include <stdlib.h>
#include <utility>

namespace g = nova::graphics;
namespace gd = nova::graphics::detail;
namespace r = nova::resources;
namespace rd = nova::resources::detail;
using nova::RuntimeToken;
using nova::Stage;
using nova::Status;

namespace {
unsigned g_checks = 0;
void Check(bool success, const char* expression, int line) noexcept {
    ++g_checks;
    if (!success) {
        fprintf(stderr, "FAIL line %d  %s\n", line, expression);
        exit(1);
    }
}
#define NOVA_CHECK(expression) Check(static_cast<bool>(expression), #expression, __LINE__)

struct Driver {
    nova::rhi::IDevice gpu{};
    bool terminal = false;
    bool failPipeline = false;
    bool failOpen = false;
    bool expectRedraw = false;
    unsigned opens = 0;
    unsigned closes = 0;
    unsigned polls = 0;
    unsigned acquires = 0;
};
Driver g_driver{};

bool PollShutdown(gd::Backend& backend) noexcept {
    ++g_driver.polls;
    NOVA_CHECK(backend.gpu == &g_driver.gpu);
    return g_driver.terminal;
}
} // namespace

namespace nova::graphics::detail {
Status OpenBackend(Backend& backend, AllocatorContext, const Surface& surface) noexcept {
    NOVA_CHECK(!backend.gpu && surface.window);
    if (g_driver.failOpen) {
        return Status::Unavailable;
    }
    ++g_driver.opens;
    backend.gpu = &g_driver.gpu;
    backend.pollShutdown = PollShutdown;
    return Status::Ok;
}
void CloseBackend(Backend& backend) noexcept {
    NOVA_CHECK(backend.gpu == &g_driver.gpu && g_driver.terminal);
    ++g_driver.closes;
    backend = {};
}
bool ConfirmLost(Backend&) noexcept {
    return false;
}
Status CreatePipeline(Display&) noexcept {
    return g_driver.failPipeline ? Status::Failed : Status::Ok;
}
void DestroyPipeline(Display&) noexcept {}
Status AcquireTarget(Backend& backend, rhi::SwapchainImage&) noexcept {
    NOVA_CHECK(backend.gpu == &g_driver.gpu);
    ++g_driver.acquires;
    return Status::Pending;
}
Status ResizeTarget(Backend&, const Surface&) noexcept {
    return Status::Ok;
}
} // namespace nova::graphics::detail

namespace {
constexpr uint64_t kGuid = 73;
constexpr uint64_t kTarget = 100;

// Seed an already mounted catalog. Track, AcquireBatch, ImageReaders, Selected
// and Untrack use the real resource service's reader slots and block counts.
void SeedCatalog(r::Store& store) noexcept {
    store.enabled = true;
    store.active = nova::MakeUnique<rd::Catalog>(store.heap.Context(), store.heap.Context());
    NOVA_CHECK(store.active.Get());
    auto& catalog = *store.active;
    auto& info = catalog.directory.info;
    info.version.runtime = store.runtime;
    info.version.mount = 2;
#if defined(NOVA_BACKEND_GLES3) || defined(NOVA_BACKEND_VULKAN)
    info.target = r::Target::Android;
#else
    info.target = r::Target::Windows;
#endif
    rd::Entry entry{};
    entry.guid = kGuid;
    entry.width = entry.height = 1;
    entry.type = r::Kind::Texture;
    NOVA_CHECK(catalog.directory.entries.Reserve(1) && catalog.directory.entries.TryEmplaceBack(entry));
    info.entries = 1;
    NOVA_CHECK(catalog.blocks.Reserve(1) && catalog.blocks.TryEmplaceBack());
    NOVA_CHECK(catalog.blocks[0].data.Allocate(store.heap.Context(), 44));
    // The batch, the borrowed draw lease and the independent packet pin.
    NOVA_CHECK(store.readers.Reserve(3));
    NOVA_CHECK(store.readers.TryEmplaceBack() && store.readers.TryEmplaceBack() && store.readers.TryEmplaceBack());
}

void CheckReaders(r::Store& store, const r::Version& version, uint32_t expected) noexcept {
    uint32_t readers = 0;
    NOVA_CHECK(rd::ImageReaders(store, version, kGuid, readers).status == Status::Ok);
    NOVA_CHECK(readers == expected && store.stats.readers == expected);
}

void CheckPacket(g::Display& display, r::Batch batch, bool retain = false) noexcept {
    namespace w = nova::world;
    auto& store = display.assets;
    r::Lease lease{};
    r::View image{};
    NOVA_CHECK(r::AcquireBatch(store, batch, lease).status == Status::Ok);
    NOVA_CHECK(r::Read(store, lease, image).status == Status::Ok);
    w::DrawFrame frame{};
    frame.frame = {display.runtime, 1};
    frame.version = {display.runtime, {}, lease.version.mount, lease.version.device};
    frame.submission = 1;
    const w::DrawPartition views[]{{1, kTarget, 4, 0, 0, 1, 0, 1}, {2, kTarget, 4, 0, 1, 2, 1, 1}};
    const w::DrawRun runs[]{{0, 1, 1}, {1, 2, 1}};
    w::DrawRecord rows[3]{};
    const g::BatchItem entries[]{{0, 0, 0, batch}, {1, 0, 0, batch}, {1, 0, 1, batch}};
    for (uint32_t i = 0; i < 3; ++i) {
        auto& row = rows[i];
        row.item = entries[i].item;
        row.stableOrder = row.item + 1;
        row.texture = {{kGuid}, frame.version, lease.serial};
        row.image = {image.pixels, 4, 1, 1, 4, 0, 0, 1, 1};
        row.transform = {320, 0, 0, 0, 480, 0};
    }
    frame.views = views;
    frame.viewCount = 2;
    frame.runs = runs;
    frame.runCount = 2;
    frame.records = rows;
    frame.recordCount = 3;
    const g::Output output{nullptr, 0, entries, 3};
    gd::Packet packet(display.heap.Context());
    rows[2].opacity = 2;
    NOVA_CHECK(gd::BuildPacket(display, frame, output, packet) == Status::Invalid);
    NOVA_CHECK(!packet.vertices.Size() && !packet.quads.Size());
    CheckReaders(store, lease.version, 2);
    rows[2].opacity = 1;
    rows[1].style.rgba = 0x2786ac80u;
    rows[1].opacity = 0.5f;
    NOVA_CHECK(gd::BuildPacket(display, frame, output, packet) == Status::Ok);
    NOVA_CHECK(packet.quads.Size() == 3 && packet.vertices.Size() == 3 && packet.leases.Size() == 1);
    NOVA_CHECK(!packet.quads[0].run && packet.quads[1].run == 1 && packet.quads[2].run == 1);
    NOVA_CHECK(packet.vertices[0].data[0].x == -1 && packet.vertices[2].data[5].y == -1);
    CheckReaders(store, lease.version, 3);
    if (retain) {
        NOVA_CHECK(r::Release(store, lease).status == Status::Ok);
        display.prior = std::move(packet);
        return;
    }
    gd::ReleasePacket(display, packet);
    NOVA_CHECK(!packet.vertices.Size() && !packet.quads.Size());
    NOVA_CHECK(r::Release(store, lease).status == Status::Ok);
    CheckReaders(store, store.active->directory.info.version, 1);
}

void AddImage(g::Display& display, const r::Version& version) noexcept {
    gd::Image image{};
    image.pool = gd::Pool::Current;
    image.version = version;
    image.guid = kGuid;
    image.bytes = 4;
    image.texture.value = 1;
    image.view.value = 2;
    image.last = {1, 42};
    NOVA_CHECK(display.images.Reserve(2) && display.images.TryEmplaceBack(image));
    gd::Recount(display);
    NOVA_CHECK(display.stats.images == 1);
}

void CheckRecoveryRetry() noexcept {
    RuntimeToken runtime{};
    nova::RuntimeConfig config{};
    NOVA_CHECK(nova::CreateRuntime(nova::kRuntimeVersion, sizeof(config), &config, runtime) == Status::Ok);
    NOVA_CHECK(nova::Start(runtime) == Status::Ok);
    r::Store store(runtime, {});
    SeedCatalog(store);
    const auto version = store.active->directory.info.version;
    r::Batch batch{};
    NOVA_CHECK(r::Track(store, {{kGuid, 0, 0, r::Kind::Texture}}, batch).status == Status::Ok);
    int window = 1;
    g::Config owner{};
    owner.surface = {&window, nullptr, 320, 480, kTarget, 4};
    NOVA_CHECK(g::Open(store, owner) == Status::Ok);
    auto& display = *owner.display;
    CheckPacket(display, batch, true);
    g_driver.terminal = true;
    display.stats.state = g::State::Lost;

    // The proposed extent differs, but a failed pipeline never commits it.
    g_driver.failPipeline = true;
    NOVA_CHECK(g::Recover(display, {&window, nullptr, 640, 960, kTarget, 5}) == Status::Failed);
    NOVA_CHECK(display.stats.state == g::State::Lost && !display.backend.gpu);
    NOVA_CHECK(display.surface.generation == 4 && display.surface.width == 320 && display.surface.height == 480);
    NOVA_CHECK(display.prior.frame.frameId == 1);
    CheckReaders(store, version, 2);
    g_driver.failPipeline = false;
    NOVA_CHECK(g::Recover(display, owner.surface) == Status::Ok);
    AddImage(display, version);
    display.rebuilding = false;
    g::Receipt receipt{};
    g_driver.expectRedraw = true;
    NOVA_CHECK(g::Redraw(display, {}, receipt) == Status::Ok);
    NOVA_CHECK(!g_driver.expectRedraw && receipt.redrawn && receipt.records == 3 && receipt.frame.frameId == 1);

    // A successful extent change still invalidates the old normalized geometry.
    display.stats.state = g::State::Lost;
    NOVA_CHECK(g::Recover(display, {&window, nullptr, 640, 960, kTarget, 5}) == Status::Ok);
    NOVA_CHECK(g::Redraw(display, {}, receipt) == Status::Unavailable && !display.prior.frame.frameId);
    CheckReaders(store, version, 1);
    NOVA_CHECK(r::Untrack(store, batch).status == Status::Ok);
    const auto stop = store.textures.stop;
    NOVA_CHECK(stop(&display, Stage::Cancel) == Status::Ok);
    NOVA_CHECK(stop(&display, Stage::Drain) == Status::Ok);
    NOVA_CHECK(stop(&display, Stage::Cleanup) == Status::Ok);
    NOVA_CHECK(!owner.display && g_driver.opens == g_driver.closes);
    NOVA_CHECK(nova::RequestStop(runtime) == Status::Ok && nova::Pump(runtime) == Status::Ok);
    NOVA_CHECK(nova::Release(runtime) == Status::Ok);
    g_driver = {};
}

void CheckVertexRetirement(g::Display& display) noexcept {
    auto& slots = display.transient;
    constexpr uint64_t bytes = sizeof(gd::QuadVertices);
    NOVA_CHECK(slots.Reserve(2) && slots.TryPushBack({{7}, bytes, {1, 42}}) &&
               slots.TryPushBack({{8}, bytes * 3, {1, 43}, true}));
    g_driver.gpu.drawComplete = false;
    gd::PollImages(display);
    const auto& stats = display.stats;
    NOVA_CHECK(stats.pending == 2 && stats.quarantined == 1 && !stats.staging &&
               stats.vertexBytes == bytes * 4 && stats.peakVertexBytes == bytes * 4);
    g_driver.gpu.drawComplete = true;
    gd::PollImages(display);
    NOVA_CHECK(stats.pending == 1 && stats.quarantined == 1 && stats.vertexBytes == bytes * 3);
    slots[1].quarantined = false;
    gd::PollImages(display);
    NOVA_CHECK(!stats.pending && !stats.vertexBytes && stats.peakVertexBytes == bytes * 4);
    g_driver.gpu.drawComplete = false;
}

#if defined(NOVA_BACKEND_GLES3) || defined(NOVA_BACKEND_VULKAN)
void CheckIdentity(g::Display& display, const g::Surface& next) noexcept {
    auto stale = next;
    ++stale.target;
    NOVA_CHECK(g::Recover(display, stale) == Status::Stale);
    stale = next;
    stale.generation = display.surface.generation;
    NOVA_CHECK(g::Recover(display, stale) == Status::Stale);
    stale = next;
    stale.canvas = "#canvas";
    NOVA_CHECK(g::Recover(display, stale) == Status::Stale);
    display.stats.device = UINT64_MAX;
    NOVA_CHECK(g::Recover(display, next) == Status::Capacity);
    display.stats.device = 1;
    NOVA_CHECK(display.stats.state == g::State::Ready && !g_driver.polls);
}

void ReplaceWindow(g::Display& display, const g::Surface& next, r::Batch batch, const r::Version& version) noexcept {
    const auto original = display.surface;
    const r::Change ticket{display.runtime, version.mount, 17};
    display.preparing = ticket;
    display.preparingDevice = display.stats.device;

    // The old draw packet may release its own lease. The game keeps its Track
    // throughout the swap, including while the final marker is unavailable.
    g_driver.terminal = false;
    g_driver.gpu.drawComplete = false;
    NOVA_CHECK(g::Recover(display, next) == Status::Pending);
    NOVA_CHECK(display.stats.state == g::State::Stopping && !g_driver.closes);
    NOVA_CHECK(display.surface.window == original.window && display.owner.surface.window == original.window);
    NOVA_CHECK(display.invalidated == ticket && !display.preparing.serial && !display.prior.frame.frameId);
    CheckReaders(display.assets, version, 1);

    g_driver.gpu.drawComplete = true;
    NOVA_CHECK(g::Recover(display, next) == Status::Pending);
    NOVA_CHECK(!g_driver.closes && display.stats.device == 1);
    display.backend.pollShutdown = nullptr;
    NOVA_CHECK(g::Recover(display, next) == Status::Pending);
    NOVA_CHECK(!g_driver.closes && display.stats.device == 1);
    display.backend.pollShutdown = PollShutdown;
    g_driver.terminal = true;

    // The old implementation reused full resource Drain here. That waits for
    // the game's Track, which is only relinquished at application shutdown.
    NOVA_CHECK(g::Recover(display, next) == Status::Ok);
    NOVA_CHECK(display.stats.images == 0 && display.stats.abandoned == 4 && !g_driver.gpu.retired);
    NOVA_CHECK(g_driver.opens == 2 && g_driver.closes == 1 && display.stats.device == 2);
    NOVA_CHECK(display.runtime == version.runtime && display.owner.display == &display);
    NOVA_CHECK(display.surface.window == next.window && display.owner.surface.generation == next.generation);
    NOVA_CHECK(display.warming.version == version && display.rebuilding && display.invalidated == ticket);
    NOVA_CHECK(g::Recover(display, next) == Status::Conflict);
    CheckReaders(display.assets, version, 1);
    r::Selection selected{};
    NOVA_CHECK(r::Selected(display.assets, batch, selected).status == Status::Ok);
    NOVA_CHECK(selected.version == version && selected.actual.guid == kGuid);
}

void CheckFailedReplacement(g::Display& display, const g::Surface& probe) noexcept {
    const auto previous = display.surface;
    g_driver.failOpen = true;
    NOVA_CHECK(g::Recover(display, probe) == Status::Unavailable);
    NOVA_CHECK(display.surface.window == previous.window && display.owner.surface.window == previous.window);
    NOVA_CHECK(display.stats.state == g::State::Lost && !display.backend.gpu);
    g_driver.failOpen = false;
    g_driver.failPipeline = true;
    NOVA_CHECK(g::Recover(display, probe) == Status::Failed);
    NOVA_CHECK(display.surface.window == previous.window && display.owner.surface.window == previous.window);
    NOVA_CHECK(display.stats.state == g::State::Lost && !display.backend.gpu);
    g_driver.failPipeline = false;
    NOVA_CHECK(g::Recover(display, probe) == Status::Ok);
    NOVA_CHECK(display.surface.window == probe.window && display.stats.device == 4);
}
#endif

void CheckShutdown(g::Display& display, r::Batch& batch, const r::Version& version) noexcept {
    auto& store = display.assets;
    const auto stop = store.textures.stop;
    NOVA_CHECK(stop && store.textures.context == &display);
    g_driver.gpu.drawComplete = true;
    g_driver.terminal = true;
    NOVA_CHECK(stop(&display, Stage::Cancel) == Status::Ok);
    NOVA_CHECK(stop(&display, Stage::Drain) == Status::Pending);
    CheckReaders(store, version, 1);
    NOVA_CHECK(r::Untrack(store, batch).status == Status::Ok);
    CheckReaders(store, version, 0);
    g_driver.terminal = false;
    NOVA_CHECK(stop(&display, Stage::Drain) == Status::Pending);
    NOVA_CHECK(display.stats.images == 0 && g_driver.gpu.retired == 1);
    g_driver.terminal = true;
    NOVA_CHECK(stop(&display, Stage::Drain) == Status::Ok);
    NOVA_CHECK(nova::RequestStop(display.runtime) == Status::Ok);
    NOVA_CHECK(g::Recover(display, display.surface) == Status::Stale);
    NOVA_CHECK(stop(&display, Stage::Cleanup) == Status::Ok);
}
} // namespace

int main() {
    CheckRecoveryRetry();
    RuntimeToken runtime{};
    nova::RuntimeConfig config{};
    NOVA_CHECK(nova::CreateRuntime(nova::kRuntimeVersion, sizeof(config), &config, runtime) == Status::Ok);
    NOVA_CHECK(nova::Start(runtime) == Status::Ok);
    NOVA_CHECK(nova::SetFocus(runtime, true) == Status::Ok);
    r::Store store(runtime, {});
    SeedCatalog(store);
    const auto version = store.active->directory.info.version;
    r::Batch batch{};
    r::Choice choice{};
    choice.requested = {kGuid, 0, 0, r::Kind::Texture};
    NOVA_CHECK(r::Track(store, choice, batch).status == Status::Ok);
    NOVA_CHECK(batch.serial && batch.runtime == runtime);
    CheckReaders(store, version, 1);

    int first = 1;
    int second = 2;
    g::Config owner{};
    owner.surface = {&first, nullptr, 320, 480, kTarget, 4};
    NOVA_CHECK(g::Open(store, owner) == Status::Ok);
    auto& display = *owner.display;
    NOVA_CHECK(display.stats.device == 1 && display.runtime == runtime && g_driver.opens == 1);
    // The fixture skips uploads. Simulate warmup completion and a busy
    // swapchain, then replace the window without ever entering game code.
    NOVA_CHECK(g::PrepareTarget(display) == Status::Pending && !g_driver.acquires);
    display.rebuilding = false;
#if defined(NOVA_BACKEND_VULKAN)
    NOVA_CHECK(g::PrepareTarget(display) == Status::Pending && g_driver.acquires == 1);
#else
    NOVA_CHECK(g::PrepareTarget(display) == Status::Ok && !g_driver.acquires);
#endif
    display.rebuilding = true;
    CheckPacket(display, batch);
    CheckVertexRetirement(display);
    const g::Surface next{&second, nullptr, 480, 320, kTarget, 5};
    NOVA_CHECK(g::Recover(display, next) == Status::Conflict);
    NOVA_CHECK(nova::SetFocus(runtime, false) == Status::Ok);
    NOVA_CHECK(g::Recover(display, next) == Status::Conflict);
    NOVA_CHECK(nova::SetSuspended(runtime, true) == Status::Ok);
    NOVA_CHECK(g::Resize(display, next) == Status::Stale);
    NOVA_CHECK(g::Recover(display, owner.surface) == Status::Conflict);

    AddImage(display, version);
    r::Lease lease{};
    NOVA_CHECK(r::AcquireBatch(store, batch, lease).status == Status::Ok);
    NOVA_CHECK(display.prior.leases.Reserve(1) && display.prior.leases.TryEmplaceBack(lease));
    display.prior.frame.frameId = 27;
    CheckReaders(store, version, 2);
#if defined(NOVA_BACKEND_GLES3) || defined(NOVA_BACKEND_VULKAN)
    CheckIdentity(display, next);
    ReplaceWindow(display, next, batch, version);
    int third = 3;
    CheckFailedReplacement(display, {&third, nullptr, 320, 480, kTarget, 6});
    AddImage(display, version);
#else
    NOVA_CHECK(g::Recover(display, next) == Status::Conflict);
    NOVA_CHECK(display.stats.device == 1 && display.surface.window == &first && !g_driver.polls);
#endif
    CheckShutdown(display, batch, version);
    NOVA_CHECK(!owner.display && g_driver.opens == g_driver.closes);
    nova::RuntimeInfo info{};
    for (unsigned i = 0; i != 8; ++i) {
        NOVA_CHECK(nova::QueryRuntime(runtime, info) == Status::Ok);
        if (info.state == nova::RuntimeState::Stopped) {
            break;
        }
        NOVA_CHECK(nova::Pump(runtime) == Status::Ok);
    }
    NOVA_CHECK(info.state == nova::RuntimeState::Stopped && nova::Release(runtime) == Status::Ok);
    printf("window_recovery checks=%u\n", g_checks);
    return 0;
}

// Unused operations on the boundaries of the production translation units.
// Exercise packet creation and lifecycle. Any accidental decode, upload or draw fails.
namespace nova::resources {
Result FrameMount(Store&, FrameToken, MountInfo&) noexcept {
    abort();
}
namespace detail {
int Compare(Text, Text) noexcept {
    abort();
}
bool IsKey(Text) noexcept {
    abort();
}
Result LoadDirectory(Directory&, const MountInput&, const ServiceConfig&, IoStats&) noexcept {
    abort();
}
Result ReadPackage(const Directory&, File, uint64_t, const Output*, uint32_t, bool, IoStats&) noexcept {
    abort();
}
} // namespace detail
} // namespace nova::resources

namespace nova::world {
DrawResult SubmitDraws(Store&, FrameToken, const DrawRequest&, void*,
                       Status (*)(void*, const DrawFrame&) noexcept) noexcept {
    abort();
}
} // namespace nova::world

namespace nova::graphics::detail {
Status PrepareUses(Display&, const Packet&, Array<uint32_t>&) noexcept {
    abort();
}
void CommitUses(Display&, Array<uint32_t>&) noexcept {
    abort();
}
Status Render(Display&, Packet& packet, Pixels, Receipt& receipt) noexcept {
    NOVA_CHECK(g_driver.expectRedraw && receipt.redrawn && packet.vertices.Size() == 3);
    g_driver.expectRedraw = false;
    for (const auto& vertex : packet.vertices[1].data) {
        // Straight RGB. Only the alpha channel receives the extra opacity factor.
        NOVA_CHECK(vertex.rgba[0] == 39.f / 255 && vertex.rgba[1] == 134.f / 255 &&
                   vertex.rgba[2] == 172.f / 255 && vertex.rgba[3] == 64.f / 255);
    }
    return Status::Ok;
}
rr::Result Upload(Display&, Image&, const rd::TextureImage&) noexcept {
    abort();
}
} // namespace nova::graphics::detail

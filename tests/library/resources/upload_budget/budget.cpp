// CPU contract. The fixture simulates device transfers and completion while
// real Runtime, Resources and Graphics drive the frame and maintenance paths.
#include "graphics_internal.hpp"
#include "store.hpp"

#include <stdio.h>
#include <stdlib.h>

namespace g = nova::graphics;
namespace gd = nova::graphics::detail;
namespace r = nova::resources;
namespace rd = nova::resources::detail;
using nova::Status;

namespace {
nova::rhi::IDevice gpu{};
unsigned attempts = 0;
bool reject = false;
void Check(bool ok, const char* expression, int line) noexcept {
    if (!ok) {
        fprintf(stderr, "budget.cpp(%d) %s attempts=%u\n", line, expression, attempts);
        exit(1);
    }
}
#define CHECK(expression) Check(static_cast<bool>(expression), #expression, __LINE__)
} // namespace

namespace nova::graphics::detail {
Status OpenBackend(Backend& backend, AllocatorContext, const Surface&) noexcept {
    backend.gpu = &gpu;
    backend.pollShutdown = [](Backend&) noexcept { return gpu.drawComplete; };
    gpu.drawComplete = true;
    return Status::Ok;
}
void CloseBackend(Backend& backend) noexcept {
    backend = {};
}
bool ConfirmLost(Backend&) noexcept {
    return false;
}
Status CreatePipeline(Display&) noexcept {
    return Status::Ok;
}
void DestroyPipeline(Display&) noexcept {}
Status ResizeTarget(Backend&, const Surface&) noexcept {
    abort();
}
Status Render(Display&, Packet&, Pixels, Receipt&) noexcept {
    abort();
}
rr::Result Upload(Display& display, Image& image, const rd::TextureImage& source) noexcept {
    ++attempts;
    if (reject) {
        return {Status::Failed};
    }
    CHECK(image.bytes == uint64_t{source.view.width} * source.view.height * 4);
    image.texture = image.view = image.staging = {attempts};
    image.last = image.upload = {1, attempts};
    ++display.stats.uploads;
    display.stats.uploaded += image.bytes;
    return {};
}
} // namespace nova::graphics::detail

namespace nova::world {
DrawResult SubmitDraws(Store&, FrameToken, const DrawRequest&, void*,
                       Status (*)(void*, const DrawFrame&) noexcept) noexcept {
    abort();
}
} // namespace nova::world

namespace {
void Load(rd::Catalog& catalog, uint32_t i) noexcept {
    const auto& entry = catalog.directory.entries[i];
    CHECK(catalog.blocks[i].data.Allocate(catalog.directory.allocator, 40 + entry.width * 4));
}

nova::Unique<rd::Catalog> Seed(r::Store& store, bool candidate) noexcept {
    const auto alloc = store.heap.Context();
    auto result = nova::MakeUnique<rd::Catalog>(alloc, alloc);
    CHECK(result);
    auto& dir = result->directory;
    dir.info.version = {store.runtime, {}, 1, 0};
    dir.info.target = r::Target::Windows;
    dir.info.entries = candidate ? 3 : 8;
    CHECK(dir.entries.Reserve(dir.info.entries) && result->blocks.Reserve(dir.info.entries));
    constexpr uint32_t widths[]{1, 2, 1, 2, 2, 2, 2, 4};
    for (uint32_t i = 0; i < dir.info.entries; ++i) {
        rd::Entry entry{};
        entry.guid = i + 1;
        entry.type = r::Kind::Texture;
        entry.width = candidate ? 2 : widths[i];
        entry.height = 1;
        CHECK(dir.entries.TryPushBack(entry) && result->blocks.TryEmplaceBack());
        if (i < 3) {
            Load(*result, i);
        }
    }
    return result;
}

void Candidate(r::Store& store, g::Display& display) noexcept {
    const auto runtime = store.runtime;
    const auto alloc = store.heap.Context();
    const r::Change ticket{runtime, 1, 1};
    store.candidate = nova::MakeUnique<rd::Candidate>(alloc, alloc);
    CHECK(store.candidate);
    store.candidate->ticket = ticket;
    store.candidate->image = Seed(store, true);
    store.revision = {ticket, r::Phase::Uploading, {Status::Pending}, store.active->directory.info.version};
    CHECK(g::SetUploadBudget(display, 16, 2) == Status::Ok);
    CHECK(g::SetUploadBudget(display, 0, 2) == Status::Invalid);
    CHECK(g::SetUploadBudget(display, 16, 0) == Status::Invalid);
    CHECK(g::SetUploadBudget(display, display.limits.staging + 1, 2) == Status::Invalid);
    CHECK(g::SetUploadBudget(display, 16, display.limits.images + 1) == Status::Invalid);

    // Two tasks allowed. The next four bytes would fit, but the task would not.
    CHECK(nova::Pump(runtime) == Status::Pending);
    CHECK(attempts == 2 && display.warmIndex == 2 && display.stats.uploaded == 12);
    // The last warm image and the first candidate share this pump's allowance.
    CHECK(nova::Pump(runtime) == Status::Pending);
    CHECK(!display.rebuilding && display.prepareIndex == 1 && attempts == 4 && display.stats.uploaded == 24);
    CHECK(g::SetUploadBudget(display, 12, 5) == Status::Ok);
    CHECK(nova::Pump(runtime) == Status::Pending);
    CHECK(display.prepareIndex == 2 && attempts == 5 && display.stats.uploaded == 32);
    CHECK(nova::Pump(runtime) == Status::Pending);
    CHECK(display.prepareIndex == 3 && attempts == 6 && display.stats.uploaded == 40);
    CHECK(!gd::ImagesReady(display, ticket));
    CHECK(nova::Pump(runtime) == Status::Ok && gd::ImagesReady(display, ticket) && attempts == 6);
    CHECK(r::CancelChange(store, ticket).status == Status::Ok);
    CHECK(display.stats.active == 16 && display.stats.retired == 24);
}

void Demand(r::Store& store, g::Display& display) noexcept {
    const auto runtime = store.runtime;
    for (uint32_t i = 3; i < 8; ++i) {
        Load(*store.active, i);
    }
    const auto find = [&](uint64_t guid) noexcept {
        uint32_t index = UINT32_MAX;
        const auto result = gd::FindImage(display, store.active->directory.info.version,
                                          {guid, 0, 0, r::Kind::Texture}, index);
        CHECK(result.status == Status::Ok ? display.images[index].guid == guid : index == UINT32_MAX);
        return result.status;
    };
    nova::FrameToken token{};
    nova::FrameReport report{};
    CHECK(nova::BeginFrame(runtime, {1}, token) == Status::Ok);
    CHECK(g::SetUploadBudget(display, 16, 2) == Status::Conflict);
    CHECK(find(4) == Status::Ok && find(4) == Status::Ok && attempts == 7);
    gd::PollImages(display);
    CHECK(!display.stats.staging && find(5) == Status::Pending && attempts == 7);
    CHECK(nova::EndFrame(runtime, token, report) == Status::Ok);
    CHECK(g::SetUploadBudget(display, 16, 1) == Status::Ok);
    CHECK(find(5) == Status::Pending && attempts == 7);
    CHECK(nova::BeginFrame(runtime, {2}, token) == Status::Ok);
    CHECK(find(5) == Status::Ok && find(6) == Status::Pending && attempts == 8);
    CHECK(nova::EndFrame(runtime, token, report) == Status::Ok);

    CHECK(nova::Pump(runtime) == Status::Ok);
    reject = true;
    CHECK(find(6) == Status::Failed);
    reject = false;
    CHECK(find(6) == Status::Pending && attempts == 9);
    CHECK(g::SetUploadBudget(display, 12, 2) == Status::Ok);
    CHECK(nova::Pump(runtime) == Status::Ok && find(6) == Status::Ok);
    CHECK(find(8) == Status::Capacity && display.stats.shortage == 4 && attempts == 10);
    CHECK(g::SetUploadBudget(display, 16, 2) == Status::Ok);
    CHECK(nova::Pump(runtime) == Status::Ok && find(8) == Status::Ok && attempts == 11);
    CHECK(find(7) == Status::Pending && find(8) == Status::Ok);
    CHECK(nova::Pump(runtime) == Status::Ok && find(7) == Status::Ok && attempts == 12);
}
} // namespace

int main() {
    nova::RuntimeToken token{};
    nova::RuntimeConfig config{};
    CHECK(nova::CreateRuntime(nova::kRuntimeVersion, sizeof(config), &config, token) == Status::Ok);
    CHECK(nova::Start(token) == Status::Ok);
    r::Store store(token, {});
    CHECK(rd::Prepare(store).status == Status::Ok);
    store.active = Seed(store, false);
    store.nextMount = 1;
    CHECK(r::EnableChanges(store).status == Status::Ok);
    g::Config owner{};
    owner.surface = {&store, nullptr, 16, 16};
    CHECK(g::Open(store, owner) == Status::Ok);
    CHECK(owner.display->uploadLimit.bytes == owner.limits.staging);
    CHECK(owner.display->uploadLimit.tasks == owner.limits.images);
    Candidate(store, *owner.display);
    Demand(store, *owner.display);
    const auto& port = store.textures;
    CHECK(port.stop(port.context, nova::Stage::Cancel) == Status::Ok);
    CHECK(port.stop(port.context, nova::Stage::Drain) == Status::Ok);
    CHECK(port.stop(port.context, nova::Stage::Cleanup) == Status::Ok && !owner.display);
    CHECK(nova::RequestStop(token) == Status::Ok && nova::Pump(token) == Status::Ok);
    CHECK(nova::Release(token) == Status::Ok);
    puts("PASS CPU upload budget: tasks, bytes, shared pump, frame reset, failed attempt, oversize, retry");
    return 0;
}

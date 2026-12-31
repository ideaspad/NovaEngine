// Real application loop, World draw sorting, resource publication, packet,
// uploads and Render. Only the project and platform backend are fixtures.
#include "internal.hpp"
#include "graphics_internal.hpp"
#include "backends/null/null_device.hpp"

#include <stdio.h>
#include <stdlib.h>
#include <utility>

namespace {
namespace a = nova::app;
namespace g = nova::graphics;
namespace r = nova::resources;
namespace h = nova::rhi;
using nova::Status;
using nova::FrameToken;
constexpr uint32_t kSide = 128;
constexpr uint32_t kImages = 16;
constexpr uint32_t kRecords = 128;
h::NullSurface target({kSide, kSide}, h::Format::RGBA8Unorm);
nova::Unique<h::NullDevice> device{};
uint32_t slots[kRecords]{};
uint32_t count = 0;
uint32_t desired = 0;
uint64_t timeNs = 0;
h::SwapchainImage held{};
bool noImage = false;
bool fenceBusy = false;
uint32_t acquisitions = 0;

void Check(bool ok, const char* what, int line) noexcept {
    if (!ok) {
        fprintf(stderr, "multi_texture:%d %s at tick %llu, RHI first error %s\n", line, what, timeNs,
                device ? device->FirstErrorOperation() : "");
        exit(1);
    }
}
#define CHECK(expr) Check(static_cast<bool>(expr), #expr, __LINE__)

r::Key Key(uint32_t slot) noexcept {
    return {slot ? 0xd800000000000000ull + slot : 0xc300000000000012ull, 7, 1, r::Kind::Texture};
}
} // namespace

namespace nova::project {
resources::Key Texture() noexcept {
    return Key(0);
}
bool Supports(void*, uint64_t, const resources::FieldSpec*, uint32_t) noexcept {
    // Direct draws do not construct any project components.
    return true;
}
Status Attach(Game& game, RuntimeToken, const NovaLangGame&) noexcept {
    game.textureCount = kImages;
    for (uint32_t i = 0; i < kImages; ++i) {
        game.textures[i] = Key(i);
    }
    return Status::Ok;
}
Status Stop(Game&) noexcept {
    return Status::Ok;
}
Status Play(Game& game, const FrameView&, const FrameInput&, FrameOutput& out) noexcept {
    ++game.frames;
    out.guid = Key(0).guid;
    out.localId = Key(0).localId;
    out.outfit = desired;
    out.count = count;
    for (uint32_t i = 0; i < count; ++i) {
        out.sprites[i].x = static_cast<float>(i);
        out.sprites[i].texture = slots[i];
        out.sprites[i].objectId = i + 1;
    }
    return Status::Ok;
}
} // namespace nova::project

namespace nova::graphics::detail {
Status OpenBackend(Backend& backend, AllocatorContext allocator, const Surface&) noexcept {
    rhi::DeviceDesc desc{};
    desc.backend = rhi::BackendType::Null;
    auto created = rhi::NullDevice::Create(allocator, desc);
    CHECK(created.IsOk());
    device = std::move(created.Value());
    backend.gpu = device.Get();
    backend.pollShutdown = [](Backend&) noexcept { return true; };
    rhi::SwapchainDesc swap{};
    swap.surface = &target;
    swap.format = target.PreferredFormat();
    const auto chain = device->CreateSwapchain(swap);
    CHECK(chain.IsOk());
    backend.chain = chain.Value();
    return Status::Ok;
}
void CloseBackend(Backend& backend) noexcept {
    CHECK(device->DestroySwapchain(backend.chain).IsOk());
    device->CompleteAllSubmissions();
    CHECK(device->Stats().liveResources == 0);
    device.Reset();
    backend = {};
}
Status ResizeTarget(Backend&, const Surface&) noexcept {
    abort();
}
Status ReadPixels(Backend&, const rhi::SwapchainImage&, Pixels) noexcept {
    abort();
}
bool ConfirmLost(Backend&) noexcept {
    return false;
}
Status AcquireTarget(Backend& backend, rhi::SwapchainImage& image) noexcept {
    if (noImage) {
        noImage = false;
        return Status::Pending;
    }
    if (!held.valid) {
        const auto result = device->AcquireNextImage(backend.chain);
        CHECK(result.IsOk());
        held = result.Value();
        ++acquisitions;
    }
    if (fenceBusy) {
        fenceBusy = false;
        return Status::Pending;
    }
    image = held;
    return Status::Ok;
}
Status PresentTarget(Backend& backend, const rhi::SwapchainImage& image, rhi::SubmissionToken ticket) noexcept {
    CHECK(held.valid && held.texture == image.texture && held.imageIndex == image.imageIndex);
    CHECK(device->Present(backend.chain, image, ticket).IsOk());
    held = {};
    return Status::Ok;
}
Status CreatePipeline(Display& d) noexcept {
    auto& pipeline = d.pipeline;
    constexpr rhi::BindingLayoutEntry texture{0, rhi::BindingType::SampledTexture, rhi::ShaderStage::Fragment};
    const auto layout = device->CreateBindGroupLayout({{}, 0, {&texture, 1}});
    CHECK(layout.IsOk());
    pipeline.layout = layout.Value();
    const auto root = device->CreatePipelineLayout({{}, {&pipeline.layout, 1}});
    CHECK(root.IsOk());
    pipeline.root = root.Value();
    const auto vs = device->CreateShaderModule({{}, rhi::ShaderStage::Vertex, "main", "null vertex"});
    const auto fs = device->CreateShaderModule({{}, rhi::ShaderStage::Fragment, "main", "null fragment"});
    CHECK(vs.IsOk() && fs.IsOk());
    pipeline.vertex = vs.Value();
    pipeline.fragment = fs.Value();
    rhi::RenderPipelineDesc desc{};
    desc.layout = pipeline.root;
    desc.vertexShader = pipeline.vertex;
    desc.fragmentShader = pipeline.fragment;
    constexpr rhi::VertexBufferLayout buffer{0, sizeof(Vertex), false};
    constexpr rhi::VertexAttribute xy{0, 0, rhi::VertexFormat::Float32x2, 0};
    desc.vertexLayout = {{&buffer, 1}, {&xy, 1}};
    rhi::ColorTargetState color{};
    color.format = target.PreferredFormat();
    desc.colorTargets = {&color, 1};
    const auto raster = device->CreateRenderPipeline(desc);
    CHECK(raster.IsOk());
    pipeline.raster = raster.Value();
    return Status::Ok;
}
void DestroyPipeline(Display& d) noexcept {
    const auto& pipeline = d.pipeline;
    CHECK(device->DestroyRenderPipeline(pipeline.raster).IsOk());
    CHECK(device->DestroyShaderModule(pipeline.fragment).IsOk());
    CHECK(device->DestroyShaderModule(pipeline.vertex).IsOk());
    CHECK(device->DestroyPipelineLayout(pipeline.root).IsOk());
    CHECK(device->DestroyBindGroupLayout(pipeline.layout).IsOk());
}
} // namespace nova::graphics::detail

namespace {
a::Frame Tick(a::Application& app, uint32_t calls, uint32_t used) noexcept {
    a::Frame frame{};
    const auto before = device->Stats().drawCalls;
    Status status = Status::Pending;
    for (uint32_t n = 0; n < 32 && status == Status::Pending; ++n) {
        device->CompleteAllSubmissions();
        status = a::Tick(app, ++timeNs, {}, frame);
    }
    if (status != Status::Ok) {
        fprintf(stderr, "Tick status=%u lastError=%u\n", unsigned(status), unsigned(frame.gpu.lastError));
    }
    CHECK(status == Status::Ok);
    CHECK(frame.report.submitted && frame.receipt.present == Status::Ok && frame.receipt.records == count);
    CHECK(frame.receipt.drawCalls == calls && device->Stats().drawCalls == before + calls);
    CHECK(app.state->objects.count == count);
    const auto& packet = app.display->prior;
    CHECK(packet.frame == frame.report.token && packet.leases.Size() == used && packet.quads.Size() == count);
    for (uint32_t i = 0; i < count; ++i) {
        const auto& quad = packet.quads[i];
        CHECK(quad.key == Key(slots[i]) && quad.batch == app.state->BatchAt(slots[i]));
        const auto& image = app.display->images[quad.texture];
        CHECK(image.guid == quad.key.guid && image.version == frame.receipt.mount.version);
    }
    for (const auto& lease : packet.leases) {
        CHECK(lease.version == frame.receipt.mount.version);
    }
    return frame;
}

void Exercise(a::Application& app) noexcept {
    auto& state = *app.state;
    CHECK(state.textureCount == kImages);
    count = 1;
    slots[0] = 15;
    auto frame = Tick(app, 1, 1);
    const auto first = frame.report.token;
    CHECK(frame.first == first && frame.cpu.readers == kImages + 1);
    FrameToken unused{};
    CHECK(g::First(*app.display, state.BatchAt(0), Key(0), unused) == Status::Unavailable);

    // A/B/A/A cannot become A/A/A/B. Only the adjacent pair may merge.
    count = 4;
    slots[0] = slots[2] = slots[3] = 0;
    slots[1] = 15;
    // Vulkan can have no available image, or hold an image while its previous
    // presentation fence is busy. Neither is a game frame or a failed draw.
    nova::InputState input{};
    nova::InputReceipt receipt{};
    CHECK(nova::SetFocus(app.runtime, true) == Status::Ok);
    CHECK(nova::QueryInput(app.runtime, input) == Status::Ok);
    uint64_t down = 0, up = 0;
    nova::InputEdge edge{input.generation, nova::InputKind::Capture, 1, false, 64, 64, true};
    CHECK(nova::QueueInput(app.runtime, edge, down) == Status::Ok);
    edge.kind = nova::InputKind::Uncapture;
    CHECK(nova::QueueInput(app.runtime, edge, up) == Status::Ok);
    noImage = fenceBusy = true;
    for (uint32_t i = 0; i < 2; ++i) {
        device->CompleteAllSubmissions();
        a::Frame pending{};
        const auto status = a::Tick(app, ++timeNs, {}, pending);
        if (status != Status::Pending) {
            fprintf(stderr, "acquire busy status=%u entered=%d submitted=%d firstError=%u\n", unsigned(status),
                    pending.report.entered, pending.report.submitted, unsigned(pending.report.firstError));
        }
        CHECK(status == Status::Pending);
        CHECK(nova::TakeInputReceipt(app.runtime, receipt) == Status::Pending);
        CHECK(!pending.report.entered && !pending.report.submitted && state.game.frames == 1);
        CHECK(held.valid == (i == 1) && acquisitions == i + 1);
        CHECK(app.display->prior.frame == first && device->Stats().drawCalls == 1 && state.submission == 1);
    }
    frame = Tick(app, 3, 2);
    CHECK(!held.valid && acquisitions == 2 && frame.game.frames == 2 && frame.edges == 2);
    for (const auto serial : {down, up}) {
        CHECK(nova::TakeInputReceipt(app.runtime, receipt) == Status::Ok);
        CHECK(receipt.serial == serial && receipt.frame == frame.report.token && receipt.result == nova::InputResult::Game);
    }
    CHECK(nova::TakeInputReceipt(app.runtime, receipt) == Status::Pending);
    CHECK(frame.first == frame.report.token && frame.first != first && frame.cpu.readers == kImages + 2);
    count = kRecords;
    for (uint32_t i = 0; i < count; ++i) {
        slots[i] = kImages - 1 - i % kImages;
    }
    frame = Tick(app, kRecords, kImages);
    CHECK(frame.first == first && frame.cpu.readers == 2 * kImages);
    CHECK(frame.gpu.vertexBytes == kRecords * sizeof(g::detail::QuadVertices));
    const auto initial = frame.receipt.mount.version;
    r::Lease old{};
    CHECK(r::AcquireBatch(*state.assets.store, state.BatchAt(0), old).status == Status::Ok);
    CHECK(old.version == initial);
    // Retain an independent old reader while all 16 tracked readers change together.
    for (uint32_t swap = 0; swap < 2; ++swap) {
        desired = 1 - desired;
        const auto before = frame.receipt.mount.version;
        for (uint32_t n = 0; n < 32 && frame.outfit != desired; ++n) {
            frame = Tick(app, kRecords, kImages);
            CHECK(frame.change.phase != r::Phase::Rejected && frame.cpu.readers == 2 * kImages + 1);
        }
        const auto& after = frame.receipt.mount.version;
        CHECK(frame.outfit == desired && after.mount > before.mount && after != initial);
        CHECK(frame.first == frame.report.token);
        CHECK(r::Check(*state.assets.store, old, after).status == Status::Stale);
        for (uint32_t i = 0; i < kImages; ++i) {
            r::Selection selected{};
            CHECK(r::Selected(*state.assets.store, state.BatchAt(i), selected).status == Status::Ok);
            CHECK(selected.version == after && selected.actual == Key(i));
            FrameToken seen{};
            CHECK(g::First(*app.display, state.BatchAt(i), Key(i), seen) == Status::Ok && seen == frame.first);
        }
    }
    CHECK(r::Release(*state.assets.store, old).status == Status::Ok);
    frame = Tick(app, kRecords, kImages);
    CHECK(frame.cpu.readers == 2 * kImages && !frame.cpu.retired);
    CHECK(!device->Stats().submissionsFailed);
}
} // namespace

int main(int argc, char** argv) {
    CHECK(argc == 7);
    a::Config config{};
    config.surface = {&target, nullptr, kSide, kSide};
    config.target = r::Target::Windows;
    config.profile = r::Profile::Development;
    config.abi = 1;
    config.packages[0] = {argv[1], argv[2], argv[3]};
    config.packages[1] = {argv[4], argv[5], argv[6]};
    a::Application app{};
    CHECK(a::Open(app, config) == Status::Ok);
    Exercise(app);
    device->CompleteAllSubmissions();
    Status stopped = Status::Pending;
    for (uint32_t n = 0; n < 32 && stopped == Status::Pending; ++n) {
        stopped = a::Stop(app);
    }
    CHECK(stopped == Status::Ok && !app.state && !app.display && !app.sourceReferences && !device);
    puts("PASS NullDevice busy acquire, deferred input, 16 textures, 128 objects/draws, slot 15, A/B/A/A, two revisions, drain");
    return 0;
}

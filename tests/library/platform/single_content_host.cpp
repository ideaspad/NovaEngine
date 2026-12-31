// CPU-only host. Runtime, mounting and World submission are real. A capture
// display inspects the borrowed texture bytes instead of rendering to a GPU.
#include "internal.hpp"
#include "project.h"

#include <stdio.h>
#include <stdlib.h>

namespace {
using namespace nova;
namespace r = resources;
uint32_t desired = 0;
uint32_t captures = 0;

void Require(bool ok, int line, const char* expression) noexcept {
    if (!ok) {
        fprintf(stderr, "single content host %d: %s\n", line, expression);
        exit(1);
    }
}
#define REQUIRE(condition) Require((condition), __LINE__, #condition)

Status Capture(void*, const world::DrawFrame& frame) noexcept {
    REQUIRE(frame.recordCount == 1);
    const auto& record = frame.records[0];
    REQUIRE(record.texture.key.guid == NOVA_GAME_TEXTURE);
    REQUIRE(record.image.rgba && record.image.bytes == 16);
    const auto* pixel = record.image.rgba;
    REQUIRE(pixel[0] == 40 && pixel[1] == 91 && pixel[2] == 175 && pixel[3] == 255);
    ++captures;
    return Status::Ok;
}
} // namespace

namespace nova::project {
resources::Key Texture() noexcept {
    return {NOVA_GAME_TEXTURE, 0, 0, resources::Kind::Texture};
}
bool Supports(void*, uint64_t, const resources::FieldSpec*, uint32_t) noexcept {
    return false; // No component types.
}
Status Attach(Game& game, RuntimeToken, const NovaLangGame&) noexcept {
    game.textureCount = 1;
    game.textures[0] = Texture();
    return Status::Ok;
}
Status Play(Game&, const FrameView&, const FrameInput& input, FrameOutput& output) noexcept {
    REQUIRE(input.outfit == 0);
    output.outfit = desired;
    output.guid = Texture().guid;
    output.count = 1;
    output.sprites[0].objectId = 5;
    return Status::Ok;
}
Status Stop(Game&) noexcept { return Status::Ok; }
} // namespace nova::project

namespace nova::graphics {
struct Display {
    resources::Store* store = nullptr;
    Surface surface{};
    FrameToken first{};
};

Status Open(resources::Store& assets, Config& config) noexcept {
    static Display display{};
    display = {&assets, config.surface, {}};
    config.display = &display;
    return Status::Ok;
}
Status Inspect(Display&, Stats& stats) noexcept {
    stats.state = State::Ready;
    return Status::Ok;
}
Status Resize(Display&, const Surface&) noexcept { return Status::Unsupported; }
Status Recover(Display&, const Surface&) noexcept { return Status::Unsupported; }
Status Draw(Display& display, world::Store& store, FrameToken token, const world::DrawRequest& request,
            const Output& output, Receipt& receipt) noexcept {
    REQUIRE(output.batchCount == 1);
    REQUIRE(resources::FrameMount(*display.store, token, receipt.mount).status == Status::Ok);
    const auto result = world::SubmitDraws(store, token, request, nullptr, Capture);
    REQUIRE(result.outcome.status == Status::Ok && result.records == 1);
    if (!display.first.frameId) {
        display.first = token;
    }
    receipt.frame = token;
    receipt.submission = request.submission;
    receipt.target = display.surface.target;
    receipt.targetGeneration = display.surface.generation;
    receipt.width = display.surface.width;
    receipt.height = display.surface.height;
    receipt.records = result.records;
    receipt.token.runtime = token.runtime;
    receipt.present = Status::Ok;
    return Status::Ok;
}
Status First(Display& display, resources::Batch, resources::Key, FrameToken& token) noexcept {
    token = display.first;
    return Status::Ok;
}
} // namespace nova::graphics

int main(int argc, char** argv) {
    REQUIRE(argc == 4);
    app::Application host{};
    app::Config config{};
    config.target = r::Target::Windows;
    config.profile = r::Profile::Development;
    config.abi = 1;
    config.surface.width = 64;
    config.surface.height = 48;
    const app::Package base{argv[1], argv[2], argv[3]};
    auto reject = [&](app::Package p, app::Package q, Status reason) {
        config.packages[0] = p;
        config.packages[1] = q;
        REQUIRE(app::Open(host, config) == reason);
        REQUIRE(!host.state && !host.display && !host.runtime.id && !host.sourceReferences);
    };
    reject({}, base, Status::Invalid);
    reject(base, {base.directory}, Status::Invalid);
    reject(base, {nullptr, base.compatibility, base.delivery}, Status::Invalid);
    reject(base, {"", nullptr, nullptr}, Status::Invalid);
    reject(base, base, Status::Incompatible);
    const char* other = "0000000000000000000000000000000000000000000000000000000000000000";
    reject(base, {base.directory, other, other}, Status::Incompatible);
    config.packages[1] = {};
    REQUIRE(app::Open(host, config) == Status::Ok);
    auto& state = *host.state;
    REQUIRE(!state.deliveries[1].mount.source.context && !state.deliveries[1].paths[0]);
    r::MountInfo mounted{};
    REQUIRE(r::Current(*state.assets.store, mounted).status == Status::Ok);
    REQUIRE(mounted.startup && !mounted.onDemand);
    app::Frame frame{};
    auto tick = [&](uint32_t request) {
        desired = request;
        const uint32_t before = captures;
        REQUIRE(app::Tick(host, (before + 1ull) * 3000000000ull, {}, frame) == Status::Ok);
        REQUIRE(frame.report.closed && frame.report.submitted && captures == before + 1);
        REQUIRE(frame.receipt.mount.version == mounted.version && frame.outfit == 0 && frame.desired == request);
        REQUIRE(frame.cpu.readers == 1 && !frame.change.ticket.serial && !state.retryDelayNs);
        REQUIRE(!state.deliveries[1].references && !state.retryRequested);
    };
    tick(0);
    REQUIRE(frame.change.phase == r::Phase::None);
    const auto entity = state.objects.live[0].entity;
    for (uint32_t i = 0; i < 3; ++i) {
        tick(1);
        REQUIRE(frame.change.phase == r::Phase::Rejected && frame.change.result.status == Status::Unsupported);
        REQUIRE(frame.change.before == mounted.version && frame.change.result.file == r::File::None);
        REQUIRE(app::RetryContent(host, 1) == Status::Stale);
    }
    tick(0);
    REQUIRE(state.objects.live[0].entity == entity && entity.generation);
    desired = 2;
    REQUIRE(app::Tick(host, 20000000000ull, {}, frame) == Status::Invalid);
    REQUIRE(frame.report.closed && !frame.report.submitted && captures == 5);
    state.graphics.display = nullptr; // No GPU shutdown hook.
    REQUIRE(app::Stop(host) == Status::Ok && !host.state && !host.sourceReferences);
    puts("single content host passed: startup, absent alternate, invalid slot, retained World, release");
}

// Link shared application.cpp, content.cpp, frame.cpp and resources/project/io.cpp
// with Runtime, Resources, World and WorldResources. Pass texture_inputs.py's
// argv.txt. This CPU test captures World submissions in place of GPU rendering.
#include "internal.hpp"
#include "project/io.hpp"

#include <stdio.h>
#include <stdlib.h>

namespace {
using namespace nova;
namespace r = resources;
namespace p = project;

void Require(bool condition, int line, const char* message) noexcept {
    if (!condition) {
        fprintf(stderr, "frame leases %d: %s\n", line, message);
        exit(1);
    }
}
#define REQUIRE(condition) Require((condition), __LINE__, #condition)

p::FrameOutput commands{};
uint32_t outfit = 0;
uint32_t dispatches = 0;
uint32_t submissions = 0;
Status drawResult = Status::Ok;

r::Key Image(uint32_t slot) noexcept {
    return {slot ? 0xd800000000000000ull + slot : 0xc300000000000012ull, 7, 1, r::Kind::Texture};
}

uint32_t Slot(uint32_t i) noexcept {
    return commands.count ? commands.sprites[i].texture : 0;
}

uint32_t Readers(r::Store& assets) noexcept {
    r::Stats stats{};
    REQUIRE(r::Inspect(assets, stats).status == Status::Ok);
    return stats.readers;
}

Status Capture(void*, const world::DrawFrame& frame) noexcept {
    REQUIRE(frame.recordCount == (commands.count ? commands.count : 1));
    for (uint32_t i = 0; i < frame.recordCount; ++i) {
        const auto& row = frame.records[i];
        REQUIRE(row.stableOrder == i + 1 && row.image.rgba && row.image.bytes >= 4);
        // The second delivery changes only the first pixel of slot zero.
        const bool green = outfit == 1 && Slot(i) == 0;
        const auto* pixel = row.image.rgba;
        REQUIRE(pixel[0] == (green ? 0 : 255) && pixel[1] == (green ? 255 : 0));
        REQUIRE(!pixel[2] && pixel[3] == 255);
        REQUIRE(row.texture.key.guid == Image(Slot(i)).guid && row.texture.key.localId == 7);
        REQUIRE(row.texture.version == frame.version);
        if (commands.count) {
            REQUIRE(row.transform.m02 == commands.sprites[i].x && row.style.tag == commands.sprites[i].tag);
        } else {
            REQUIRE(row.transform.m00 == 16 && row.transform.m02 == 24 && row.transform.m12 == 8);
            REQUIRE(row.style.rgba == (0xffffff00u | commands.alpha));
        }
    }
    return Status::Ok;
}
} // namespace

namespace nova::project {
resources::Key Texture() noexcept { return Image(0); }

bool Supports(void* context, uint64_t type, const resources::FieldSpec* fields, uint32_t count) noexcept {
    return sample::Supports(context, type, fields, count);
}

Status Attach(Game& game, RuntimeToken, const NovaLangGame&) noexcept {
    game.textureCount = kMaxTextures;
    for (uint32_t i = 0; i < game.textureCount; ++i) {
        game.textures[i] = Image(i);
    }
    return Status::Ok;
}

Status Play(Game&, const FrameView&, const FrameInput& input, FrameOutput& output) noexcept {
    ++dispatches;
    outfit = input.outfit;
    output = commands;
    output.guid = Texture().guid;
    output.localId = Texture().localId;
    return Status::Ok;
}

Status Stop(Game&) noexcept { return Status::Ok; }
} // namespace nova::project

namespace nova::graphics {
struct Display {
    resources::Store* assets = nullptr;
    Surface surface{};
    resources::Batch batches[project::kMaxTextures]{};
    FrameToken first[project::kMaxTextures]{};
    uint64_t mount = 0;
};

Status Open(resources::Store& assets, Config& config) noexcept {
    static Display display{};
    display = {};
    display.assets = &assets;
    display.surface = config.surface;
    config.display = &display;
    return Status::Ok;
}

Status Resize(Display&, const Surface&) noexcept { return Status::Unsupported; }
Status Recover(Display&, const Surface&) noexcept { return Status::Unsupported; }

Status Inspect(Display&, Stats& stats) noexcept {
    stats.state = State::Ready;
    return Status::Ok;
}

Status Draw(Display& display, world::Store& store, FrameToken token, const world::DrawRequest& request,
            const Output& output, Receipt& receipt) noexcept {
    ++submissions;
    auto& assets = *display.assets;
    REQUIRE(r::FrameMount(assets, token, receipt.mount).status == Status::Ok);
    const auto& version = receipt.mount.version;
    REQUIRE(request.version.mount == version.mount && request.frame == token);
    REQUIRE(output.batchCount == (commands.count ? commands.count : 1));
    uint64_t borrowed[project::kMaxTextures]{};
    for (uint32_t i = 0; i < output.batchCount; ++i) {
        const BatchItem& item = output.batches[i];
        REQUIRE(!item.view && !item.span && item.item == i);
        const uint32_t slot = Slot(i);
        r::Selection selected{};
        REQUIRE(r::Selected(assets, item.batch, selected).status == Status::Ok);
        REQUIRE(selected.actual == Image(slot) && selected.version == version);
        const auto serial = request.views[0].spans[0].direct[i].texture.lease;
        REQUIRE(serial && (!borrowed[slot] || borrowed[slot] == serial));
        borrowed[slot] = serial;
    }
    if (drawResult != Status::Ok) {
        return drawResult;
    }
    const auto result = world::SubmitDraws(store, token, request, nullptr, Capture);
    REQUIRE(result.outcome.status == Status::Ok);
    if (display.mount != version.mount) {
        display.mount = version.mount;
        for (auto& first : display.first) {
            first = {};
        }
    }
    for (uint32_t i = 0; i < output.batchCount; ++i) {
        const uint32_t slot = Slot(i);
        if (!display.first[slot].frameId || display.batches[slot] != output.batches[i].batch) {
            display.first[slot] = token;
            display.batches[slot] = output.batches[i].batch;
        }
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

Status First(Display& display, r::Batch batch, r::Key key, FrameToken& token) noexcept {
    for (uint32_t i = 0; i < project::kMaxTextures; ++i) {
        if (display.first[i].frameId && display.batches[i] == batch && Image(i) == key) {
            token = display.first[i];
            return Status::Ok;
        }
    }
    return Status::Unavailable;
}
} // namespace nova::graphics

int main(int argc, char** argv) {
    REQUIRE(argc == 7);
    app::Config config{};
    config.target = r::Target::Windows;
    config.profile = r::Profile::Development;
    config.abi = 1;
    config.surface.width = 64;
    config.surface.height = 32;
    config.packages[0] = {argv[1], argv[2], argv[3]};
    config.packages[1] = {argv[4], argv[5], argv[6]};
    app::Application host{};
    REQUIRE(app::Open(host, config) == Status::Ok);
    app::State& state = *host.state;
    auto& assets = *state.assets.store;
    const uint32_t baseline = Readers(assets);
    REQUIRE(baseline == p::kMaxTextures);
    app::Frame frame{};
    uint64_t now = 0;
    auto step = [&](Status expected) {
        const auto before = dispatches;
        now += 16000000;
        const Status actual = app::Tick(host, now, {}, frame);
        if (actual != expected) {
            fprintf(stderr, "step %u expected %u got %u\n", before, static_cast<unsigned>(expected),
                    static_cast<unsigned>(actual));
        }
        REQUIRE(actual == expected && frame.report.closed && dispatches == before + 1);
    };

    // No use of slot zero until the second frame.
    commands.count = 1;
    commands.sprites[0].texture = 15;
    commands.sprites[0].objectId = 41;
    step(Status::Ok);
    const auto entity = state.objects.live[0].entity;
    REQUIRE(entity.generation && frame.first == frame.report.token);
    const auto first = frame.first;
    commands.count = p::kMaxSprites;
    for (uint32_t i = 0; i < commands.count; ++i) {
        auto& sprite = commands.sprites[i];
        sprite.texture = 15 - i % p::kMaxTextures;
        sprite.tag = i + 1;
        sprite.x = static_cast<float>(i + 1);
    }
    step(Status::Ok);
    REQUIRE(frame.first == first && Readers(assets) == baseline);
    REQUIRE(state.objects.count == 1 && state.objects.live[0].entity == entity);
    world::EntityView view{};
    REQUIRE(world::ReadEntity(*state.worlds.store, entity, view).status == Status::Ok && view.world.m02 == 1);

    // Expire the second slot after tracking. Submit must return slot 15's loan.
    auto& expired = state.extraBatches[13];
    REQUIRE(r::Untrack(assets, expired).status == Status::Ok);
    const auto accepted = submissions;
    step(Status::Stale);
    REQUIRE(submissions == accepted && Readers(assets) + 1 == baseline);
    REQUIRE(r::Track(assets, {Image(14)}, expired).status == Status::Ok);
    drawResult = Status::Pending;
    step(Status::Unavailable);
    REQUIRE(submissions == accepted + 1 && Readers(assets) == baseline);
    drawResult = Status::Ok;

    const auto old = frame.report.token;
    commands.outfit = 1;
    for (uint32_t i = 0; i < 8 && frame.outfit != 1; ++i) {
        step(Status::Ok);
    }
    REQUIRE(frame.outfit == 1 && frame.first == frame.report.token && frame.first.frameId > old.frameId);
    REQUIRE(state.objects.live[0].entity == entity && Readers(assets) == baseline);
    commands.count = 0;
    commands.alpha = 73;
    step(Status::Ok);
    REQUIRE(!state.objects.count && world::ReadEntity(*state.worlds.store, entity, view).status == Status::Stale);
    commands.count = 2;
    commands.sprites[1].texture = p::kMaxTextures;
    const auto valid = submissions;
    step(Status::Invalid);
    REQUIRE(!state.objects.count && submissions == valid && Readers(assets) == baseline);
    // The capture display owns no resources and installs no shutdown callback.
    state.graphics.display = nullptr;
    Status stopped = Status::Pending;
    for (uint32_t i = 0; i < 8 && stopped == Status::Pending; ++i) {
        stopped = app::Stop(host);
    }
    REQUIRE(stopped == Status::Ok && !host.state && !host.sourceReferences);
    printf("frame leases passed: %u dispatches, %u submit calls\n", dispatches, submissions);
}

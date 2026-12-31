// Link application.cpp, content.cpp, resources/project/io.cpp and the real
// Runtime, World, Resources and WorldResources libraries. Use texture_inputs.py
// --out <fresh folder> and pass the six lines in argv.txt in order.
#include "internal.hpp"
#include "project/io.hpp"

#include <stdio.h>
#include <stdlib.h>

namespace {
using namespace nova;
namespace r = resources;

void Require(bool ok, int line) noexcept {
    if (!ok) {
        fprintf(stderr, "texture lifecycle failed at line %d\n", line);
        exit(1);
    }
}
#define REQUIRE(condition) Require((condition), __LINE__)

enum class Mode { Legacy, Single, Multi, TooMany, WrongPrimary, MissingLast, GraphicsFailure, StopRequested };
Mode mode{};
uint32_t attaches = 0;
uint32_t stops = 0;

r::Key KeyAt(uint32_t index) noexcept {
    return {index ? 0xd800000000000000ull + index : 0xc300000000000012ull, 7, 1, r::Kind::Texture};
}

void CheckReaders(r::Store& store, uint32_t count) noexcept {
    r::Stats stats{};
    REQUIRE(r::Inspect(store, stats).status == Status::Ok && stats.readers == count);
}
} // namespace

// The lifecycle test never submits a frame to a device.
namespace nova::graphics {
Status Open(resources::Store& store, Config&) noexcept {
    CheckReaders(store, 1);
    return mode == Mode::GraphicsFailure ? Status::Unavailable : Status::Ok;
}
Status Resize(Display&, const Surface&) noexcept {
    abort();
}
Status Recover(Display&, const Surface&) noexcept {
    abort();
}
} // namespace nova::graphics

namespace nova::project {
resources::Key Texture() noexcept {
    return KeyAt(0);
}

bool Supports(void* context, uint64_t guid, const resources::FieldSpec* fields, uint32_t count) noexcept {
    return sample::Supports(context, guid, fields, count);
}

Status Attach(Game& game, RuntimeToken, const NovaLangGame&) noexcept {
    ++attaches;
    game.session.registration = 1;
    if (mode == Mode::Legacy) {
        return Status::Ok;
    }
    game.textureCount = mode == Mode::Single ? 1 : kMaxTextures;
    for (uint32_t i = 0; i < game.textureCount; ++i) {
        game.textures[i] = KeyAt(i);
    }
    if (mode == Mode::TooMany) {
        ++game.textureCount;
    } else if (mode == Mode::WrongPrimary) {
        game.textures[0] = KeyAt(1);
    } else if (mode == Mode::MissingLast) {
        game.textures[kMaxTextures - 1] = KeyAt(kMaxTextures);
    }
    return Status::Ok;
}

Status Stop(Game& game) noexcept {
    ++stops;
    game = {};
    return Status::Ok;
}
} // namespace nova::project

namespace {
void Rebind(app::Application& host) noexcept {
    auto& state = *host.state;
    r::Store& store = *state.assets.store;
    r::MountInfo initial{};
    REQUIRE(r::Current(store, initial).status == Status::Ok);
    r::Lease held{};
    REQUIRE(r::AcquireBatch(store, state.BatchAt(0), held).status == Status::Ok);
    r::Change change{};
    REQUIRE(r::QueueChange(store, initial.version, state.deliveries[1].mount, change).status == Status::Ok);
    r::Revision revision{};
    for (uint64_t i = 1; i <= 8 && revision.phase != r::Phase::Published; ++i) {
        FrameToken frame{};
        FrameReport report{};
        REQUIRE(BeginFrame(host.runtime, {i}, frame) == Status::Ok);
        REQUIRE(EndFrame(host.runtime, frame, report) == Status::Ok);
        REQUIRE(r::InspectChange(store, change, revision).status == Status::Ok);
    }
    REQUIRE(revision.phase == r::Phase::Published && revision.after.mount == initial.version.mount + 1);
    REQUIRE(r::Check(store, held, revision.after).status == Status::Stale);
    REQUIRE(r::Release(store, held).status == Status::Ok);
    for (uint32_t i = 0; i < state.textureCount; ++i) {
        r::Lease next{};
        REQUIRE(r::AcquireBatch(store, state.BatchAt(i), next).status == Status::Ok);
        REQUIRE(next.version == revision.after && next.key == KeyAt(i) && state.Texture(i) == next.key);
        r::View view{};
        REQUIRE(r::Read(store, next, view).status == Status::Ok && view.pixels);
        REQUIRE(view.pixels[0] == (i ? 255 : 0) && view.pixels[1] == (i ? 0 : 255));
        REQUIRE(r::Release(store, next).status == Status::Ok);
    }
    CheckReaders(store, state.textureCount);
}

void Run(const app::Config& config, Mode test, Status expected, uint32_t tracked) noexcept {
    mode = test;
    attaches = stops = 0;
    app::Application host{};
    REQUIRE(app::Open(host, config) == expected);
    REQUIRE(host.state && host.state->ready == (expected == Status::Ok));
    REQUIRE(host.state->textureCount == tracked);
    CheckReaders(*host.state->assets.store, tracked);
    if (test == Mode::Multi) {
        Rebind(host);
    } else if (test == Mode::StopRequested) {
        REQUIRE(RequestStop(host.runtime) == Status::Ok);
    }
    Status status = Status::Pending;
    for (uint32_t i = 0; i < 8 && status == Status::Pending; ++i) {
        status = app::Stop(host);
    }
    REQUIRE(status == Status::Ok && !host.state && !host.sourceReferences && host.runtime == RuntimeToken{});
    REQUIRE(app::Stop(host) == Status::Ok && stops == attaches && attaches == (test == Mode::GraphicsFailure ? 0u : 1u));
}
} // namespace

int main(int argc, char** argv) {
    REQUIRE(argc == 7);
    app::Config config{};
    config.target = r::Target::Windows;
    config.profile = r::Profile::Development;
    config.abi = 1;
    config.packages[0] = {argv[1], argv[2], argv[3]};
    config.packages[1] = {argv[4], argv[5], argv[6]};
    Run(config, Mode::Legacy, Status::Ok, 1);
    Run(config, Mode::Single, Status::Ok, 1);
    Run(config, Mode::TooMany, Status::Capacity, 1);
    Run(config, Mode::WrongPrimary, Status::Incompatible, 1);
    Run(config, Mode::MissingLast, Status::Invalid, 15);
    Run(config, Mode::GraphicsFailure, Status::Unavailable, 1);
    Run(config, Mode::StopRequested, Status::Ok, 16);
    Run(config, Mode::Multi, Status::Ok, 16);
    puts("texture lifecycle passed: 8 cases, 16 tracked slots, release and rebind");
}

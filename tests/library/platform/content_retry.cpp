// Run with the two six-argument groups v05, v05B from resources/make_inputs.py.
// Exercise the shared host policy against real resource changes without a GPU.
#include "internal.hpp"
#include "project/io.hpp"

#include <stdio.h>
#include <stdlib.h>

// Link frame.cpp directly. The headless test must never reach a game or display.
namespace nova::project {
Status Play(Game&, const FrameView&, const FrameInput&, FrameOutput&) noexcept {
    abort();
}
} // namespace nova::project
namespace nova::graphics {
Status Inspect(Display&, Stats&) noexcept {
    abort();
}
Status Draw(Display&, world::Store&, FrameToken, const world::DrawRequest&, const Output&, Receipt&) noexcept {
    abort();
}
Status First(Display&, resources::Batch, resources::Key, FrameToken&) noexcept {
    abort();
}
} // namespace nova::graphics

namespace {
using namespace nova;
namespace r = resources;

#define REQUIRE(test)                                                  \
    do {                                                               \
        if (!(test)) {                                                 \
            fprintf(stderr, "content retry %d: %s\n", __LINE__, #test); \
            exit(1);                                                   \
        }                                                              \
    } while (false)

Status Lifecycle(void* context, RuntimeToken token, Stage stage) noexcept {
    auto& state = *static_cast<app::State*>(context);
    return r::ResourceService(&state.assets, token, stage, state.ownsAssets);
}

Status Play(void*, const FrameView&) noexcept {
    return Status::Ok;
}

struct Test {
    sample::Files files[2]{};
    app::State state{};
    app::Application host{};
    uint64_t now = 0;
    FrameReport report{};

    void Open(const char* const* args) noexcept {
        REQUIRE(sample::Parse(args, files[0], state.deliveries[0].mount));
        REQUIRE(sample::Parse(args + 6, files[1], state.deliveries[1].mount));
        state.assets.supports = sample::Supports;
        const RuntimeConfig config{&state, Lifecycle};
        REQUIRE(CreateRuntime(kRuntimeVersion, sizeof(config), &config, host.runtime) == Status::Ok);
        REQUIRE(Start(host.runtime) == Status::Ok);
        r::MountInfo mount{};
        REQUIRE(r::Mount(*state.assets.store, state.deliveries[0].mount, mount).status == Status::Ok);
        REQUIRE(r::EnableChanges(*state.assets.store).status == Status::Ok);
        state.texture = {0xc300000000000012ull, 7, 1, r::Kind::Texture};
        REQUIRE(r::Track(*state.assets.store, {state.texture}, state.batch).status == Status::Ok);
        host.state = &state;
        state.ready = true;
    }

    r::Revision Step(uint32_t desired, uint32_t visible, uint64_t elapsed = 16000000) noexcept {
        now += elapsed;
        REQUIRE(RunHeadlessFrame(host.runtime, {now}, {this, Play}, report) == Status::Ok);
        r::Store& store = *state.assets.store;
        r::MountInfo mount{};
        REQUIRE(r::FrameMount(store, report.token, mount).status == Status::Ok);
        REQUIRE(mount.delivery == state.deliveries[visible].mount.delivery);
        r::Lease lease{};
        REQUIRE(r::AcquireBatch(store, state.batch, lease).status == Status::Ok);
        REQUIRE(lease.version == mount.version && lease.key == state.texture);
        REQUIRE(r::Release(store, lease).status == Status::Ok);
        app::Frame frame{};
        frame.nowNs = now;
        frame.outfit = visible;
        frame.desired = desired;
        REQUIRE(app::UpdateContent(state, frame, mount) == Status::Ok);
        return frame.change;
    }

    void Run() noexcept {
        const bool web = state.deliveries[0].mount.target == r::Target::Web;
        files[1].failRetain = true;
        const r::Revision refused = Step(1, 0);
        REQUIRE(refused.phase == r::Phase::Rejected && !refused.ticket.serial);
        REQUIRE(refused.result.fault == r::Fault::Source);
        files[1].failRetain = false;
        REQUIRE(Step(1, 0).phase == r::Phase::Rejected);
        files[1].missing = r::File::Startup;
        const r::Revision queued = Step(1, 0, 200000000);
        REQUIRE(queued.phase == r::Phase::Directory && queued.ticket.serial);
        REQUIRE(Step(1, 0).phase == r::Phase::Startup);
        const r::Revision failed = Step(1, 0);
        REQUIRE(failed.phase == r::Phase::Rejected && failed.ticket == queued.ticket);
        REQUIRE(failed.result.fault == r::Fault::Missing && failed.result.file == r::File::Startup);
        REQUIRE(!files[1].refs && files[1].retains == 1);
        const uint64_t serial = failed.ticket.serial;
        REQUIRE(app::RetryContent(host, serial + 1) == Status::Stale);
        REQUIRE(Step(1, 0).ticket == failed.ticket);
        files[1].missing = r::File::None;
        if (web) {
            REQUIRE(Step(1, 0, 3000000000).ticket == failed.ticket);
            REQUIRE(app::RetryContent(host, serial) == Status::Ok);
            REQUIRE(app::RetryContent(host, serial) == Status::Conflict);
        }
        const r::Revision retry = Step(1, 0, 300000000);
        REQUIRE(retry.phase == r::Phase::Directory && retry.ticket.serial > serial);
        REQUIRE(app::RetryContent(host, serial) == Status::Stale);
        REQUIRE(Step(1, 0).phase == r::Phase::Startup);
        const r::Revision published = Step(1, 1);
        REQUIRE(published.phase == r::Phase::Published && published.ticket == retry.ticket);
        REQUIRE(published.effective == report.token && published.after.mount == published.before.mount + 1);
        REQUIRE(Step(1, 1).effective == published.effective);
        REQUIRE(files[1].retains == 2);
        const r::Revision reverse = Step(0, 1);
        REQUIRE(reverse.phase == r::Phase::Directory);
        const r::Revision cancelled = Step(1, 1);
        REQUIRE(cancelled.phase == r::Phase::Cancelled && cancelled.ticket == reverse.ticket);
        REQUIRE(Step(1, 1).phase == r::Phase::Cancelled);
        REQUIRE(Step(0, 1).phase == r::Phase::Directory);
        REQUIRE(Step(0, 1).phase == r::Phase::Startup);
        REQUIRE(Step(1, 0).phase == r::Phase::Published);
        REQUIRE(Step(1, 0).phase == r::Phase::Directory);
        REQUIRE(Step(0, 0).phase == r::Phase::Cancelled);
    }

    void Close() noexcept {
        REQUIRE(r::Untrack(*state.assets.store, state.batch).status == Status::Ok);
        REQUIRE(RequestStop(host.runtime) == Status::Ok);
        REQUIRE(Pump(host.runtime) == Status::Ok);
        REQUIRE(Release(host.runtime) == Status::Ok);
        for (const sample::Files& file : files) {
            REQUIRE(!file.refs && file.retains == file.releases);
        }
    }
};
} // namespace

int main(int argc, char** argv) {
    REQUIRE(argc == 13);
    Test test{};
    test.Open(argv + 1);
    test.Run();
    test.Close();
    printf("content retry passed for %s\n", argv[2]);
    return 0;
}

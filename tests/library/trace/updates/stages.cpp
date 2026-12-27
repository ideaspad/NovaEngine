#include "../app.hpp"

#include <nova/world_update_bridge.hpp>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

namespace {
using nova::Status;
namespace r = nova::resources;
namespace w = nova::world;
using r::Fault;
using r::File;
using r::Phase;

void Require(bool condition, int line, const char* test) noexcept {
    if (!condition) {
        fprintf(stderr, "stages.cpp:%d failed %s\n", line, test);
        exit(1);
    }
}
#define NOVA_CHECK(...) Require((__VA_ARGS__), __LINE__, #__VA_ARGS__)
#define NOVA_OK(...) NOVA_CHECK((__VA_ARGS__).status == Status::Ok)

struct Runtime {
    nova::RuntimeToken token{};
    r::ServiceConfig resources{};
    w::ServiceConfig worlds{};
    bool ownsResources = false;
    bool ownsWorlds = false;
    bool withWorlds = false;

    static Status Service(void* context, nova::RuntimeToken token, nova::Stage stage) noexcept {
        Runtime& host = *static_cast<Runtime*>(context);
        if (stage == nova::Stage::Start) {
            const Status first = r::ResourceService(&host.resources, token, stage, host.ownsResources);
            return first == Status::Ok && host.withWorlds ? w::WorldService(&host.worlds, token, stage, host.ownsWorlds)
                                                          : first;
        }
        const Status scene =
            host.ownsWorlds ? w::WorldService(&host.worlds, token, stage, host.ownsWorlds) : Status::Ok;
        const Status assets =
            host.ownsResources ? r::ResourceService(&host.resources, token, stage, host.ownsResources) : Status::Ok;
        return scene == Status::Ok ? assets : scene;
    }

    void Start(const r::MountInput& input, r::MountInfo& mounted, sample_app::ScenePair* scene = nullptr) noexcept {
        resources.supports = sample::Supports;
        if (scene) {
            withWorlds = true;
            scene->ConfigureUpdate(worlds);
            worlds.resources = r::WorldResources(resources);
        }
        const nova::RuntimeConfig config{this, Service};
        NOVA_CHECK(nova::CreateRuntime(nova::kRuntimeVersion, sizeof(config), &config, token) == Status::Ok);
        NOVA_CHECK(nova::Start(token) == Status::Ok && resources.store);
        NOVA_OK(r::Mount(*resources.store, input, mounted));
        NOVA_CHECK(mounted.version.runtime == token && mounted.delivery == input.delivery &&
                   mounted.sourceMap != r::Digest{});
        if (scene) {
            NOVA_OK(r::EnableChanges(*resources.store));
            NOVA_OK(r::IncludeWorlds(*resources.store, worlds));
            NOVA_CHECK(worlds.store && scene->OpenUpdate(*resources.store, *worlds.store));
        }
    }

    void Stop() noexcept {
        NOVA_CHECK(nova::RequestStop(token) == Status::Ok && nova::Pump(token) == Status::Ok);
        NOVA_CHECK(!worlds.store && !resources.store && nova::Release(token) == Status::Ok);
    }
};

struct Stages {
    Runtime game{};
    sample_app::ScenePair pair{};
    sample::Files files[2]{};
    r::MountInput inputs[2]{};
    r::MountInfo approved[2]{};
    r::Description blade{};
    r::Description prefab{};
    r::UpdateGate gate{13, 1, 0, 1};
    r::UpdateTicket pending{};
    r::Version active{};
    uint64_t serial = 0;
    nova::FrameToken frame{};

    r::Store& Store() const noexcept {
        return *game.resources.store;
    }

    void Start(char** args) noexcept {
        NOVA_CHECK(sample::Parse(args, files[0], inputs[0]) && sample::Parse(args + 6, files[1], inputs[1]));
        game.Start(inputs[0], approved[0], &pair);
        active = approved[0].version;

        // Read the approved map and file ranges in an independent runtime. Keep A live.
        Runtime probe{};
        probe.Start(inputs[1], approved[1]);
        NOVA_CHECK(probe.token != game.token && approved[0].buildId == approved[1].buildId);
        NOVA_CHECK(approved[0].version.revision != approved[1].version.revision &&
                   inputs[0].delivery != inputs[1].delivery);
        constexpr r::Key main{0xc300000000000021ULL, 0, 0, r::Kind::Prefab};
        NOVA_OK(r::Describe(*probe.resources.store, sample_app::kBlade, blade));
        NOVA_OK(r::Describe(*probe.resources.store, main, prefab));
        NOVA_CHECK(blade.pack == File::Startup && prefab.pack == File::Startup && blade.bytes && prefab.bytes);
        probe.Stop();
        NOVA_CHECK(!files[1].refs && files[1].retains == files[1].releases);
    }

    void Verify(const r::MountInfo& mount, uint32_t index) const noexcept {
        NOVA_CHECK(mount.version == active && mount.buildId == approved[index].buildId);
        NOVA_CHECK(mount.delivery == approved[index].delivery && mount.sourceMap == approved[index].sourceMap);
        NOVA_CHECK(active.revision == approved[index].version.revision && active.runtime == game.token);
        const w::Resources& bridge = game.worlds.resources;
        for (uint32_t i = 0; i < 2; ++i) {
            w::ComponentView sprite{};
            NOVA_OK(w::ReadComponent(*game.worlds.store, pair.sprites[i], sprite));
            NOVA_CHECK(sprite.bindingCount == 1 && sprite.bindings && sprite.bindings[0].field == 1);
            const w::Binding& binding = sprite.bindings[0].binding;
            NOVA_CHECK(binding.key == w::TextureKey{sample_app::kBlade.guid, 7, 1} && binding.lease);
            NOVA_CHECK(binding.version.runtime == game.token && binding.version.mount == active.mount);
            NOVA_CHECK(!memcmp(binding.version.revision, active.revision.bytes, sizeof(active.revision.bytes)));
            w::TextureView image{};
            NOVA_CHECK(bridge.read(bridge.context, binding, image) == Status::Ok);
            NOVA_CHECK(image.rgba && image.width == 2 && image.height == 2 && image.stride == 8 && image.bytes == 16);
            NOVA_CHECK(!image.x && !image.y && image.sliceWidth == 1 && image.sliceHeight == 1);
            NOVA_CHECK(image.rgba[index] == 255 && image.rgba[1 - index] == 0 && image.rgba[2] == 0 &&
                       image.rgba[3] == 255);
        }
    }

    void Step(uint32_t index, bool publish = false) noexcept {
        const uint64_t previous = frame.frameId;
        NOVA_CHECK(nova::BeginFrame(game.token, {(previous + 1) * 16666667ULL}, frame) == Status::Ok);
        NOVA_CHECK(frame.frameId > previous);
        if (publish) {
            ++active.mount;
            active.revision = approved[index].version.revision;
        }
        r::MountInfo inFrame{};
        NOVA_OK(r::FrameMount(Store(), frame, inFrame));
        Verify(inFrame, index);
        const nova::FrameWork work{this, [](void*, const nova::FrameView&) noexcept { return Status::Ok; }};
        NOVA_CHECK(nova::DispatchFrame(game.token, frame, work) == Status::Ok);
        nova::FrameReport report{};
        NOVA_CHECK(nova::EndFrame(game.token, frame, report) == Status::Ok && report.entered && report.closed);
    }

    r::Revision Inspect(Phase expected) const noexcept {
        r::Revision receipt{};
        NOVA_OK(r::InspectChange(Store(), pending.change, receipt));
        NOVA_CHECK(receipt.ticket == pending.change && receipt.phase == expected);
        if (expected != Phase::Published) {
            NOVA_CHECK(receipt.before == active && receipt.after == r::Version{} &&
                       receipt.effective == nova::FrameToken{});
        }
        return receipt;
    }

    r::Result Queue(uint32_t target, const r::Version& baseline) noexcept {
        const r::UpdateSpec spec{&gate, gate, approved[target].sourceMap};
        return r::QueueUpdate(Store(), baseline, inputs[target], spec, pending);
    }

    void Begin(uint32_t target) noexcept {
        NOVA_OK(Queue(target, active));
        NOVA_CHECK(pending.change.runtime == game.token && pending.change.base == active.mount &&
                   pending.change.serial > serial);
        serial = pending.change.serial;
        NOVA_CHECK(Inspect(Phase::Directory).result.status == Status::Pending);
    }

    void Collect() noexcept {
        // A content-only update still owns a single settlement, even without a replacement object.
        r::UpdateTicket duplicate = pending;
        NOVA_CHECK(!duplicate.replacement);
        NOVA_OK(r::CollectUpdate(Store(), pending));
        NOVA_CHECK(pending.change == r::Change{} && !pending.replacement);
        NOVA_CHECK(r::CollectUpdate(Store(), duplicate).status == Status::Stale);
    }

    void Advance() noexcept {
        const Status status = nova::Pump(game.token);
        NOVA_CHECK(status == Status::Ok || status == Status::Pending);
    }

    void Reject(Phase stage, const r::Result& expected) noexcept {
        Begin(1);
        if (stage == Phase::Startup) {
            Advance();
        }
        const r::Revision before = Inspect(stage);
        NOVA_CHECK(before.result.status == Status::Pending);
        Advance();
        const r::Revision rejected = Inspect(Phase::Rejected);
        const r::Result& result = rejected.result;
        printf("reject ticket=%llu from=%u status=%u fault=%u file=%u guid=%016llx offset=%llu shortage=%llu\n", serial,
               static_cast<unsigned>(before.phase), static_cast<unsigned>(result.status),
               static_cast<unsigned>(result.fault), static_cast<unsigned>(result.file), result.guid, result.offset,
               result.shortage);
        NOVA_CHECK(result.status == expected.status && result.fault == expected.fault && result.file == expected.file);
        NOVA_CHECK(result.guid == expected.guid && result.offset == expected.offset &&
                   result.shortage == expected.shortage);
        Collect();
        NOVA_CHECK(!files[1].refs && files[1].retains == files[1].releases);
        Step(0);
    }

    void Faults() noexcept {
        sample::Files& source = files[1];
        // A failed retain must release the reservation without exposing a ticket.
        source.failRetain = true;
        const r::Result refused = Queue(1, active);
        NOVA_CHECK(refused.status == Status::Failed && refused.fault == Fault::Source);
        NOVA_CHECK(pending.change == r::Change{} && !pending.replacement && !source.refs);
        source.failRetain = false;
        source.missing = File::Delivery;
        Reject(Phase::Directory, {Status::Unavailable, Fault::Missing, File::Delivery});
        source.missing = File::None;
        source.corrupt = File::Catalog;
        Reject(Phase::Directory, {Status::Invalid, Fault::Digest, File::Catalog});
        source.corrupt = File::Startup;
        Reject(Phase::Startup, {Status::Invalid, Fault::Pack, File::Startup});

        // Failure before the first block has no resource identity. A damaged block does.
        source.at = blade.offset;
        Reject(Phase::Startup, {Status::Invalid, Fault::Block, File::Startup, blade.key.guid, blade.offset});
        source.at = blade.offset + blade.bytes - 1;
        Reject(Phase::Startup, {Status::Invalid, Fault::Digest, File::Startup, blade.key.guid, blade.offset});
        source.corrupt = File::None;
        source.failRead = File::Startup;
        Reject(Phase::Startup, {Status::Failed, Fault::Source, File::Startup, blade.key.guid, blade.offset});
        source.failRead = File::None;
        source.at = prefab.offset;
        source.shortRead = File::Startup;
        Reject(Phase::Startup, {Status::Invalid, Fault::Truncated, File::Startup, prefab.key.guid,
                                prefab.offset + prefab.bytes - 1, 1});
        source.shortRead = File::None;
        source.at = UINT64_MAX;
    }

    void Cancel(Phase stage) noexcept {
        Begin(1);
        if (stage != Phase::Directory) {
            Advance();
        }
        if (stage == Phase::Ready) {
            Advance();
        }
        const r::Change old = Inspect(stage).ticket;
        NOVA_CHECK(r::CollectUpdate(Store(), pending).status == Status::Conflict && pending.change == old);
        NOVA_OK(r::CancelChange(Store(), old));
        const r::Result result = Inspect(Phase::Cancelled).result;
        NOVA_CHECK(result.status == Status::Cancelled && result.fault == Fault::Cancelled && !result.guid);
        NOVA_CHECK(r::CancelChange(Store(), old).status == Status::Stale);
        Collect();
        NOVA_CHECK(!files[1].refs && files[1].retains == files[1].releases);
        Step(0);
        printf("cancel ticket=%llu from=%u oldMount=%llu\n", old.serial, static_cast<unsigned>(stage), active.mount);
    }

    void Publish(uint32_t target) noexcept {
        const r::Version baseline = active;
        Begin(target);
        // A real frame advances only the directory stage. Both live sprites still read the old image.
        Step(1 - target);
        NOVA_CHECK(Inspect(Phase::Startup).result.status == Status::Pending);
        const uint64_t early = frame.frameId;
        NOVA_CHECK(nova::SetSuspended(game.token, true) == Status::Ok);
        Advance();
        const r::Revision ready = Inspect(Phase::Ready);
        NOVA_CHECK(ready.result.status == Status::Ok && ready.bindings == 2 && !ready.placeholders);
        r::MountInfo prior{};
        NOVA_OK(r::Current(Store(), prior));
        Verify(prior, 1 - target);
        NOVA_CHECK(nova::SetSuspended(game.token, false) == Status::Ok);
        Step(target, true);
        const r::Revision published = Inspect(Phase::Published);
        NOVA_CHECK(published.before == baseline && published.after == active && published.effective == frame);
        NOVA_CHECK(frame.frameId == early + 1 && r::CancelChange(Store(), pending.change).status == Status::Stale);
        Collect();
        printf("publish ticket=%llu early=%llu effective=%llu mount=%llu color=%s\n", serial, early, frame.frameId,
               active.mount, target ? "green/green" : "red/red");
    }

    void Stale(uint32_t target) noexcept {
        const uint32_t retained = files[target].retains.load();
        const r::Result old = Queue(target, approved[0].version);
        NOVA_CHECK(old.status == Status::Stale && old.fault == Fault::Version);
        NOVA_CHECK(pending.change == r::Change{} && !pending.replacement);
        NOVA_CHECK(files[target].retains == retained);
        printf("stale base=%llu current=%llu fault=%u\n", approved[0].version.mount, active.mount,
               static_cast<unsigned>(old.fault));
    }

    void Run(char** args) noexcept {
        Start(args);
        Step(0);
        Faults();
        Cancel(Phase::Directory);
        Cancel(Phase::Startup);
        Cancel(Phase::Ready);
        Publish(1);
        Stale(0);
        Publish(0);
        // The original content digest is current again, but the old mount is still stale.
        NOVA_CHECK(active.revision == approved[0].version.revision && active.mount != approved[0].version.mount);
        Stale(1);
        Step(0);
        NOVA_CHECK(pair.Close(*game.worlds.store));
        game.Stop();
        for (const sample::Files& source : files) {
            NOVA_CHECK(!source.refs && source.retains == source.releases);
        }
    }
};
} // namespace

int main(int argc, char** argv) {
    NOVA_CHECK(argc == 13);
    Stages stages{};
    stages.Run(argv + 1);
    puts("stages=ok");
    return 0;
}

// CPU consumer. A replacement owns a private object, never an extra live binding.
#include "../app.hpp"
#include <nova/world_update_bridge.hpp>
#include <stdio.h>
#include <stdlib.h>

namespace {
using nova::Status;
namespace w = nova::world;
namespace r = nova::resources;
constexpr w::TextureKey kRed{0xc300000000000012ULL, 7, 1, 0};
constexpr w::TextureKey kGreen{0xc300000000000013ULL, 8, 1, 0};

void Check(bool ok, const char* step) noexcept {
    if (!ok) {
        fprintf(stderr, "retirement failed at %s\n", step);
        exit(1);
    }
}

struct Services {
    r::ServiceConfig resources{};
    w::ServiceConfig worlds{};
    bool assets = false;
    bool scene = false;
    nova::RuntimeToken runtime{};

    static Status Life(void* context, nova::RuntimeToken runtime, nova::Stage stage) noexcept {
        auto& s = *static_cast<Services*>(context);
        if (stage == nova::Stage::Start) {
            const auto status = r::ResourceService(&s.resources, runtime, stage, s.assets);
            return status == Status::Ok && s.worlds.types ? w::WorldService(&s.worlds, runtime, stage, s.scene)
                                                          : status;
        }
        const auto world = s.scene ? w::WorldService(&s.worlds, runtime, stage, s.scene) : Status::Ok;
        const auto resource = r::ResourceService(&s.resources, runtime, stage, s.assets);
        return world == Status::Ok ? resource : world;
    }

    void Start() noexcept {
        resources.supports = sample::Supports;
        const nova::RuntimeConfig config{this, Life};
        Check(nova::CreateRuntime(nova::kRuntimeVersion, sizeof(config), &config, runtime) == Status::Ok &&
                  nova::Start(runtime) == Status::Ok,
              "start");
    }

    void Finish() noexcept {
        Check(nova::Pump(runtime) == Status::Ok && !scene && !assets && !resources.store && !worlds.store &&
                  nova::Release(runtime) == Status::Ok,
              "cleanup");
    }
};

r::Digest TargetMap(const r::MountInput& input) noexcept {
    Services probe{};
    probe.Start();
    r::MountInfo mount{};
    Check(r::Mount(*probe.resources.store, input, mount).status == Status::Ok && mount.sourceMap != r::Digest{},
          "target map");
    Check(nova::RequestStop(probe.runtime) == Status::Ok, "stop map reader");
    probe.Finish();
    return mount.sourceMap;
}

// Forward the project callbacks and track the two objects involved in the exchange.
struct Audit {
    Services& services;
    w::TypeOps provider{};
    w::TypeOps observed{};
    w::ComponentRef target{};
    r::UpdateTicket collecting{};
    const void* prior = nullptr;
    const void* candidate = nullptr;
    unsigned created = 0;
    unsigned retired = 0;
    unsigned oldRetired = 0;
    unsigned newRetired = 0;
    unsigned replacements = 0;
    unsigned callbacks = 0;
    bool published = false;

    void Install() noexcept {
        auto& config = services.worlds;
        Check(config.typeCount == 1 && config.types, "sprite provider");
        provider = *config.types;
        observed = {provider.type, provider.multiple, this, Prepare, Read, Retire};
        config.types = &observed;
    }

    void BlockWrite() const noexcept {
        w::Edit edit{};
        const auto result = w::Begin(*services.worlds.store, target.entity.world, edit);
        Check(result.status == Status::Conflict && result.reason == w::Reason::Busy, "nested edit");
    }

    static Status Prepare(void* context, const void* previous, const w::Field* fields, uint32_t count, void*& object,
                          uint64_t& failed) noexcept {
        auto& a = *static_cast<Audit*>(context);
        const auto status = a.provider.prepare(a.provider.context, previous, fields, count, object, failed);
        if (status == Status::Ok) {
            ++a.created;
            if (previous && count == 1 && fields[0].kind == w::FieldKind::Texture) {
                Check((!a.prior || a.prior == previous) && !a.candidate && fields[0].texture == kGreen && object &&
                          previous != object,
                      "private replacement");
                a.BlockWrite();
                ++a.replacements;
                a.prior = previous;
                a.candidate = object;
            }
        }
        return status;
    }

    static Status Read(void* context, const void* object, const w::Field*& fields, uint32_t& count) noexcept {
        auto& a = *static_cast<Audit*>(context);
        return a.provider.read(a.provider.context, object, fields, count);
    }

    void CheckCallback() noexcept {
        Check(++callbacks == 1, "recursive retire");
        BlockWrite();
        w::ComponentView view{};
        Check(w::ReadComponent(*services.worlds.store, target, view).status == Status::Ok && view.bindingCount == 1 &&
                  view.bindings[0].binding.key == (published ? kGreen : kRed),
              "visible during retire");
        auto nested = collecting;
        Check(r::CollectUpdate(*services.resources.store, nested).status != Status::Ok, "recursive collection");
        BlockWrite();
    }

    static void Retire(void* context, void* object) noexcept {
        auto& a = *static_cast<Audit*>(context);
        if (object == a.prior) {
            a.prior = nullptr;
            ++a.oldRetired;
        } else if (object == a.candidate) {
            a.candidate = nullptr;
            ++a.newRetired;
        }
        ++a.retired;
        if (a.collecting.replacement) {
            a.CheckCallback();
        }
        a.provider.retire(a.provider.context, object);
    }
};

enum class Path { Collect, Cancel, StopReady, StopPublished, ClosePublished };

struct Test {
    Services services{};
    sample_app::ScenePair pair{};
    Audit audit{services};
    r::UpdateGate gate{1, 1, 0, 1};
    r::UpdateTicket ticket{};
    r::MountInfo initial{};
    w::TextureUpdate field{};
    w::Snapshot snapshot{};
    r::Lease lease{};

    void Readers(uint32_t count) const noexcept {
        r::Stats stats{};
        Check(r::Inspect(*services.resources.store, stats).status == Status::Ok && stats.readers == count &&
                  !stats.work && !stats.receipts,
              "reader balance");
    }

    void Snapshot() const noexcept {
        w::SnapshotView view{};
        Check(w::ReadSnapshot(*services.worlds.store, snapshot, view).status == Status::Ok && view.info.components == 2,
              "saved preview");
        const auto& target = view.components[view.components[0].ref == field.component ? 0 : 1];
        Check(target.ref == field.component && target.bindingCount == 1 && target.fieldCount == 2 &&
                  target.fields[0].texture == kRed && target.fields[1].integer == 0xa5010002u,
              "frozen fields");
        const auto& binding = target.bindings[0].binding;
        w::TextureView texture{};
        const auto& bridge = services.worlds.resources;
        Check(binding.key == kRed && binding.lease != field.before.lease && binding.version == field.before.version &&
                  bridge.read(bridge.context, binding, texture) == Status::Ok && texture.rgba && texture.rgba[0] == 255,
              "snapshot owns an independent texture");
    }

    void Inspect() const noexcept {
        w::TextureUpdate live{};
        uint32_t states[3]{};
        Check(pair.InspectUpdate(*services.worlds.store, live, states) && live.component == field.component &&
                  live.before.lease == field.before.lease && live.before.key == (audit.published ? kGreen : kRed) &&
                  live.revision == field.revision + (audit.published ? 1u : 0u) && states[0] == 0xa5010001u &&
                  states[1] == 0xa5010002u && states[2] == 0xa5010003u,
              "live identity");
        const auto& bridge = services.worlds.resources;
        w::TextureView image{};
        Check(bridge.read(bridge.context, live.before, image) == Status::Ok && image.rgba &&
                  image.rgba[audit.published ? 1 : 0] == 255,
              "live texture");
        Snapshot();
        Readers(6);
    }

    void Open(const r::MountInput& p) noexcept {
        auto& worlds = services.worlds;
        pair.nested = true;
        pair.ConfigureUpdate(worlds);
        audit.Install();
        worlds.resources = r::WorldResources(services.resources);
        services.Start();
        auto& store = *services.resources.store;
        Check(r::Mount(store, p, initial).status == Status::Ok && r::EnableChanges(store).status == Status::Ok &&
                  r::IncludeWorlds(store, worlds).status == Status::Ok && pair.OpenUpdate(store, *worlds.store),
              "P");
        uint32_t states[3]{};
        Check(pair.InspectUpdate(*worlds.store, field, states) && field.before.key == kRed && field.after == kGreen &&
                  field.siteCount == 1 && field.sites[0] == 20,
              "placement 20");
        audit.target = field.component;
        Check(w::Capture(*worlds.store, pair.worlds[1], snapshot).status == Status::Ok &&
                  r::Acquire(store, sample_app::kBlade, initial.version, lease).status == Status::Ok,
              "hold old readers");
        Inspect();
    }

    void Prepare(const r::MountInput& q, const r::Digest& map) noexcept {
        auto& store = *services.resources.store;
        const r::UpdateSpec spec{&gate, gate, map, &field};
        Check(r::QueueUpdate(store, initial.version, q, spec, ticket).status == Status::Ok, "queue");
        r::Revision revision{};
        for (unsigned i = 0; i < 16 && revision.phase != r::Phase::Ready; ++i) {
            const auto result = nova::Pump(services.runtime);
            Check((result == Status::Ok || result == Status::Pending) &&
                      r::InspectChange(store, ticket.change, revision).status == Status::Ok,
                  "prepare");
        }
        Check(revision.phase == r::Phase::Ready && audit.prior && audit.candidate && ticket.replacement, "ready");
        const auto saved = ticket;
        Check(r::CollectUpdate(store, ticket).status == Status::Conflict && ticket.change == saved.change &&
                  ticket.replacement == saved.replacement && !audit.oldRetired &&
                  audit.newRetired + 1 == audit.replacements,
              "early collection");
        Inspect();
    }

    void Publish() noexcept {
        nova::FrameToken frame{};
        Check(nova::BeginFrame(services.runtime, {1, true}, frame) == Status::Ok, "begin");
        r::Revision revision{};
        Check(r::InspectChange(*services.resources.store, ticket.change, revision).status == Status::Ok &&
                  revision.phase == r::Phase::Published && revision.effective == frame &&
                  revision.after.mount == initial.version.mount + 1,
              "effective frame");
        audit.published = true;
        const nova::FrameWork work{nullptr, [](void*, const nova::FrameView&) noexcept { return Status::Ok; }, nullptr};
        nova::FrameReport report{};
        Check(nova::DispatchFrame(services.runtime, frame, work) == Status::Ok &&
                  nova::EndFrame(services.runtime, frame, report) == Status::Ok && report.closed,
              "end");
    }

    void RejectCopy(r::UpdateTicket copy) const noexcept {
        const auto original = copy;
        const auto retired = audit.retired;
        Check(r::CollectUpdate(*services.resources.store, copy).status == Status::Stale &&
                  copy.change == original.change && copy.replacement == original.replacement &&
                  audit.retired == retired,
              "stale collector");
    }

    void Collect(bool closed) noexcept {
        const auto original = ticket;
        auto wrong = original;
        ++wrong.change.base;
        RejectCopy(wrong);
        wrong = original;
        wrong.replacement = 0;
        RejectCopy(wrong);
        if (!closed) {
            audit.collecting = ticket;
        }
        auto& store = *services.resources.store;
        Check(r::CollectUpdate(store, ticket).status == Status::Ok && !ticket.change.serial && !ticket.replacement &&
                  audit.callbacks == (closed ? 0u : 1u),
              "collect once");
        audit.collecting = {};
        RejectCopy(original);
        Check(audit.oldRetired == (audit.published ? 1u : 0u) &&
                  audit.newRetired == (!audit.published || closed ? 1u : 0u),
              "retired only the discarded object");
        if (!closed) {
            Inspect();
        }
    }

    void Stop(bool snapshotFirst) noexcept {
        const auto runtime = services.runtime;
        Check(nova::RequestStop(runtime) == Status::Ok && nova::Pump(runtime) == Status::Pending, "readers block stop");
        auto& store = *services.resources.store;
        auto& worlds = *services.worlds.store;
        Snapshot();
        Readers(3);
        r::View pixels{};
        Check(r::Read(store, lease, pixels).status == Status::Ok && pixels.pixels && pixels.pixels[0] == 255,
              "detached");
        if (snapshotFirst) {
            Check(w::ReleaseSnapshot(worlds, snapshot).status == Status::Ok, "snapshot first");
        } else {
            Check(r::Release(store, lease).status == Status::Ok, "lease first");
        }
        Check(nova::Pump(runtime) == Status::Pending, "last reader");
        Readers(snapshotFirst ? 1u : 2u);
        if (snapshotFirst) {
            Check(r::Release(store, lease).status == Status::Ok, "lease last");
        } else {
            Snapshot();
            Check(w::ReleaseSnapshot(worlds, snapshot).status == Status::Ok, "snapshot last");
        }
        Readers(0);
        services.Finish();
        Check(audit.created == audit.retired && audit.oldRetired == 1 && audit.newRetired == audit.replacements &&
                  !audit.prior && !audit.candidate,
              "all objects retired");
    }

    void Run(Path path, const r::MountInput& p, const r::MountInput& q, const r::Digest& map) noexcept {
        Open(p);
        Prepare(q, map);
        if (path == Path::Cancel) {
            Check(r::CancelChange(*services.resources.store, ticket.change).status == Status::Ok, "cancel");
        } else if (path != Path::StopReady) {
            Publish();
        }
        // Deliberately pass another maintenance opportunity without collecting.
        Check(nova::Pump(services.runtime) == Status::Ok && !audit.oldRetired && !audit.newRetired,
              "deferred retirement");
        Inspect();
        if (path == Path::ClosePublished) {
            Check(w::CloseWorld(*services.worlds.store, pair.worlds[1]).status == Status::Ok && audit.newRetired == 1 &&
                      !audit.oldRetired,
                  "close before collection");
            Snapshot();
            Collect(true);
        } else if (path == Path::Cancel) {
            // A delayed collector must not discard a new private object in the same World slot.
            auto cancelled = ticket;
            Collect(false);
            Prepare(q, map);
            Check(ticket.replacement != cancelled.replacement && ticket.change != cancelled.change &&
                      r::CollectUpdate(*services.resources.store, cancelled).status != Status::Ok &&
                      audit.newRetired == 1 && audit.candidate,
                  "late collector after retry");
            Publish();
            // A new replacement id cannot make the previous change serial valid.
            cancelled.replacement = ticket.replacement;
            RejectCopy(cancelled);
            Inspect();
        } else if (path == Path::Collect) {
            Collect(false);
        }
        Stop(path == Path::StopReady || path == Path::Cancel);
    }
};
} // namespace

int main(int argc, char** argv) {
    if (argc != 13) {
        return 2;
    }
    sample::Files files[2]{};
    r::MountInput p{};
    r::MountInput q{};
    Check(sample::Parse(argv + 1, files[0], p) && sample::Parse(argv + 7, files[1], q), "arguments");
    const auto map = TargetMap(q);
    constexpr Path cases[]{Path::Collect, Path::Cancel, Path::StopReady, Path::StopPublished, Path::ClosePublished};
    for (const auto path : cases) {
        Test test{};
        test.Run(path, p, q, map);
        for (const auto& source : files) {
            Check(!source.refs.load() && source.retains.load() == source.releases.load(), "source balance");
        }
    }
    puts("update retirement ok: committed, cancelled, stop-ready, stop-published, close-before-collect");
    return 0;
}

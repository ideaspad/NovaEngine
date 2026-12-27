// A layout shares one preview template at sites 10 and 20. Only the live
// component under 20 may replace its image when Q is published.
#include "../app.hpp"
#include <nova/world_update_bridge.hpp>

#include <stdio.h>
#include <string.h>

namespace {
using namespace sample_app;
using nova::Stage;
using U64 = unsigned long long;

#define REQUIRE(...)                                                                                                   \
    do {                                                                                                               \
        if (!(__VA_ARGS__)) {                                                                                          \
            fprintf(stderr, "transaction failed at %d: %s\n", __LINE__, #__VA_ARGS__);                                 \
            return false;                                                                                              \
        }                                                                                                              \
    } while (false)
#define OK(...) REQUIRE((__VA_ARGS__).status == Status::Ok)

constexpr r::Key kGreen{0xc300000000000013ULL, 8, 1, r::Kind::Texture};
constexpr w::TextureKey kOld{kBlade.guid, kBlade.localId, 1};
constexpr w::TextureKey kNew{kGreen.guid, kGreen.localId, 1};
constexpr uint64_t kInitialBytes = 80 + 104 + 104 + 200; // red, main, preview and layout
constexpr uint64_t kCandidateBytes = 80 + 104 + 80;      // startup plus green, no unused prefab
constexpr uint64_t kDemandBytes = 80 + 80 + 104 + 200;   // pack header, green, preview and layout

struct Host {
    nova::RuntimeToken token{};
    r::ServiceConfig resources{};
    w::ServiceConfig worlds{};
    bool ownsResources = false;
    bool ownsWorlds = false;

    static Status Service(void* context, nova::RuntimeToken token, Stage stage) noexcept {
        auto& host = *static_cast<Host*>(context);
        if (stage == Stage::Start) {
            const auto status = r::ResourceService(&host.resources, token, stage, host.ownsResources);
            if (status != Status::Ok || !host.worlds.types) {
                return status;
            }
            return w::WorldService(&host.worlds, token, stage, host.ownsWorlds);
        }
        const Status scene =
            host.ownsWorlds ? w::WorldService(&host.worlds, token, stage, host.ownsWorlds) : Status::Ok;
        const Status assets =
            host.ownsResources ? r::ResourceService(&host.resources, token, stage, host.ownsResources) : Status::Ok;
        return scene == Status::Ok ? assets : scene;
    }

    bool Start(const r::MountInput& input, r::MountInfo& info) {
        resources.supports = sample::Supports;
        const nova::RuntimeConfig config{this, Service};
        REQUIRE(nova::CreateRuntime(nova::kRuntimeVersion, sizeof(config), &config, token) == Status::Ok);
        REQUIRE(nova::Start(token) == Status::Ok && resources.store);
        OK(r::Mount(*resources.store, input, info));
        return true;
    }
    bool Stop() {
        REQUIRE(nova::RequestStop(token) == Status::Ok && nova::Pump(token) == Status::Ok);
        REQUIRE(!resources.store && !worlds.store && !ownsResources && !ownsWorlds);
        REQUIRE(nova::Release(token) == Status::Ok);
        return true;
    }
};

w::Version Version(const r::MountInfo& info) {
    const auto& v = info.version;
    w::Version result{v.runtime, {}, v.mount, v.device};
    memcpy(result.revision, v.revision.bytes, sizeof(result.revision));
    return result;
}

struct Transaction {
    sample::Files files[2]{};
    r::MountInput input[2]{};
    Host host{};
    ScenePair scenes{};
    r::MountInfo p{};
    r::MountInfo q{};
    r::UpdateGate gate{1, 1, 0, 1};
    r::UpdateTicket ticket{};
    r::Revision receipt{};
    w::TextureUpdate original{};
    uint64_t mainRevision = 0;
    uint32_t frames = 0;
    r::Store& Assets() {
        return *host.resources.store;
    }
    w::Store& World() {
        return *host.worlds.store;
    }

    bool Start(const char* const* args) {
        REQUIRE(sample::Parse(args, files[0], input[0]) && sample::Parse(args + 6, files[1], input[1]));
        scenes.nested = true;
        scenes.ConfigureUpdate(host.worlds);
        host.worlds.resources = r::WorldResources(host.resources);
        host.resources.limits.payloadBytes = kInitialBytes + kCandidateBytes - 1;
        REQUIRE(host.Start(input[0], p) && host.worlds.store);
        OK(r::EnableChanges(Assets()));
        OK(r::IncludeWorlds(Assets(), host.worlds));
        // Authorize the target map with a separate store, never by switching
        // the running instance or accepting a digest from the change request.
        Host verifier;
        REQUIRE(verifier.Start(input[1], q) && verifier.Stop() && !files[1].refs);
        REQUIRE(p.buildId == q.buildId && p.version.revision != q.version.revision && p.sourceMap != q.sourceMap &&
                q.sourceMap != r::Digest{});
        REQUIRE(scenes.OpenUpdate(Assets(), World()));
        uint32_t states[3]{};
        REQUIRE(scenes.InspectUpdate(World(), original, states) && original.component == scenes.sprites[1] &&
                original.collection == scenes.collections[1] && original.siteCount == 1 && original.sites[0] == 20 &&
                original.before.key == kOld && original.after == kNew && original.before.lease);
        w::WorldInfo info{};
        OK(w::QueryWorld(World(), scenes.worlds[0], info));
        mainRevision = info.revision;
        REQUIRE(scenes.CaptureUpdate(World()));
        r::Stats stats{};
        OK(r::Inspect(Assets(), stats));
        REQUIRE(stats.active == kInitialBytes && stats.readers == 6);
        return Inspect(false);
    }

    bool Read(const w::Binding& binding, bool green, bool stale, const w::Version& active) {
        const auto& api = host.worlds.resources;
        REQUIRE(api.check(api.context, binding, active) == (stale ? Status::Stale : Status::Ok));
        w::TextureView pixels{};
        REQUIRE(api.read(api.context, binding, pixels) == Status::Ok && pixels.rgba && pixels.width == 2 &&
                pixels.height == 2 && !pixels.x && !pixels.y && pixels.sliceWidth == 1 && pixels.sliceHeight == 1 &&
                pixels.bytes == 16);
        for (uint32_t i = 0; i < 16; i += 4) {
            const bool changed = green && !i;
            REQUIRE(pixels.rgba[i] == (changed ? 0 : 255) && pixels.rgba[i + 1] == (changed ? 255 : 0) &&
                    !pixels.rgba[i + 2] && pixels.rgba[i + 3] == 255);
        }
        return true;
    }

    bool Inspect(bool published) {
        r::MountInfo current{};
        OK(r::Current(Assets(), current));
        const auto& expected = published ? q : p;
        REQUIRE(current.delivery == expected.delivery && current.sourceMap == expected.sourceMap &&
                current.version.revision == expected.version.revision && current.version.runtime == host.token &&
                current.version.mount == p.version.mount + uint64_t(published));
        r::Description greenEntry{};
        OK(r::Describe(Assets(), kGreen, greenEntry));
        REQUIRE(greenEntry.resident == published && greenEntry.pack == r::File::OnDemand && greenEntry.bytes == 80 &&
                !greenEntry.dependencies);
        w::TextureUpdate live{};
        uint32_t states[3]{};
        REQUIRE(scenes.InspectUpdate(World(), live, states));
        REQUIRE(states[0] == 0xa5010001u && states[1] == 0xa5010002u && states[2] == 0xa5010003u);
        REQUIRE(live.component == original.component && live.collection == original.collection &&
                live.revision == original.revision + uint64_t(published) &&
                live.before.lease == original.before.lease && live.before.key == (published ? kNew : kOld) &&
                live.siteCount == 1 && live.sites[0] == 20);
        const auto active = Version(current);
        if (published) {
            // The live serial survives, but a copy of the former full token
            // must not resolve against the new entry in the same reader slot.
            const auto& api = host.worlds.resources;
            w::TextureView expired{};
            REQUIRE(api.read(api.context, original.before, expired) == Status::Stale);
        }
        const w::ComponentRef refs[]{scenes.sprites[0], scenes.sprites[1], scenes.sibling};
        const uint64_t leases[]{scenes.leases[0], scenes.leases[1], scenes.siblingLease};
        for (uint32_t i = 0; i < 3; ++i) {
            w::ComponentView component{};
            OK(w::ReadComponent(World(), refs[i], component));
            REQUIRE(component.bindingCount == 1 && component.bindings[0].field == 1);
            const auto& binding = component.bindings[0].binding;
            const bool green = published && i == 1;
            REQUIRE(binding.lease == leases[i] && binding.version == active && binding.key == (green ? kNew : kOld));
            REQUIRE(Read(binding, green, false, active));
        }
        w::WorldInfo main{};
        OK(w::QueryWorld(World(), scenes.worlds[0], main));
        REQUIRE(main.revision == mainRevision && !main.advances);
        // Each read must come from its own retained snapshot, including the
        // offscreen sibling at site 10. Order of component slots is immaterial.
        uint32_t mask = 0;
        for (const auto& snapshot : scenes.snapshots) {
            w::SnapshotView frozen{};
            OK(w::ReadSnapshot(World(), snapshot, frozen));
            REQUIRE(frozen.info.revision == (snapshot.world == scenes.worlds[0] ? mainRevision : original.revision));
            for (uint32_t n = 0; n < frozen.info.components; ++n) {
                const auto& component = frozen.components[n];
                uint32_t i = 0;
                while (i < 3 && refs[i] != component.ref) {
                    ++i;
                }
                REQUIRE(i < 3 && !(mask & (1u << i)) && component.bindingCount == 1);
                REQUIRE(component.fieldCount == 2 && component.fields[0].id == 1 &&
                        component.fields[0].texture == kOld && component.fields[1].id == 2 &&
                        component.fields[1].integer == states[i]);
                mask |= 1u << i;
                const auto& binding = component.bindings[0].binding;
                REQUIRE(binding.lease != leases[i] && binding.version == Version(p) && binding.key == kOld);
                REQUIRE(Read(binding, false, published, active));
            }
        }
        REQUIRE(mask == 7);
        return true;
    }

    bool Queue() {
        REQUIRE(nova::SetSuspended(host.token, true) == Status::Ok);
        // Borrow the description only for this call. The application keeps
        // the authorization gate alive for the whole transaction.
        auto field = original;
        const r::UpdateSpec spec{&gate, gate, q.sourceMap, &field};
        OK(r::QueueUpdate(Assets(), p.version, input[1], spec, ticket));
        REQUIRE(ticket.change.serial && ticket.replacement);
        return true;
    }

    bool Prepare(r::Phase expected) {
        for (uint32_t n = 0; n < 4; ++n) {
            const auto status = nova::Pump(host.token);
            REQUIRE(status == Status::Ok || status == Status::Pending);
            OK(r::InspectChange(Assets(), ticket.change, receipt));
            REQUIRE(receipt.ticket == ticket.change && receipt.before == p.version && !receipt.after.mount &&
                    !receipt.effective.frameId);
            if (receipt.phase == expected) {
                r::Stats stats{};
                OK(r::Inspect(Assets(), stats));
                REQUIRE(stats.reserved == (expected == r::Phase::Ready ? kCandidateBytes : 0));
                return Inspect(false);
            }
            REQUIRE(receipt.phase == r::Phase::Startup || receipt.phase == r::Phase::OnDemand);
        }
        return false;
    }

    bool Frame(r::Phase expected) {
        REQUIRE(nova::SetSuspended(host.token, false) == Status::Ok);
        nova::FrameToken frame{};
        ++frames;
        REQUIRE(nova::BeginFrame(host.token, {frames}, frame) == Status::Ok && frame.frameId == frames);
        // Inspect both sides before any game callback or separate World edit.
        OK(r::InspectChange(Assets(), ticket.change, receipt));
        REQUIRE(receipt.ticket == ticket.change && receipt.phase == expected);
        r::MountInfo mounted{};
        OK(r::FrameMount(Assets(), frame, mounted));
        const bool published = expected == r::Phase::Published;
        REQUIRE(mounted.version == (published ? receipt.after : p.version));
        REQUIRE(receipt.effective == (published ? frame : nova::FrameToken{}));
        REQUIRE(Inspect(published));
        REQUIRE(nova::DispatchFrame(host.token, frame, {}) == Status::Ok);
        nova::FrameReport report{};
        REQUIRE(nova::EndFrame(host.token, frame, report) == Status::Ok && report.closed);
        return true;
    }

    bool Collect() {
        OK(r::CollectUpdate(Assets(), ticket));
        REQUIRE(ticket.change == r::Change{} && !ticket.replacement);
        return true;
    }

    bool Reject(bool budget) {
        REQUIRE(Queue() && Prepare(r::Phase::Rejected));
        const auto error = receipt.result;
        if (budget) {
            REQUIRE(error.status == Status::Capacity && error.fault == r::Fault::PayloadBudget && error.shortage == 1);
        } else {
            REQUIRE(error.status == Status::Unavailable && error.fault == r::Fault::Missing &&
                    error.file == r::File::OnDemand);
        }
        r::Stats stats{};
        OK(r::Inspect(Assets(), stats));
        REQUIRE(!stats.reserved && !stats.retired && stats.readers == 6 && !files[1].refs);
        REQUIRE(Frame(r::Phase::Rejected) && Collect());
        printf("transaction rejected=%s frame=%u mount=%llu shortage=%llu\n", budget ? "budget" : "onDemand", frames,
               U64(p.version.mount), U64(error.shortage));
        return true;
    }

    bool Compete(r::Phase phase) {
        const auto retained = files[1].retains.load();
        const r::UpdateSpec spec{&gate, gate, q.sourceMap, &original};
        r::UpdateTicket competing{};
        const auto result = r::QueueUpdate(Assets(), p.version, input[1], spec, competing);
        REQUIRE(result.status == Status::Conflict && result.fault == r::Fault::Held);
        REQUIRE(!competing.replacement && competing.change == r::Change{} && files[1].retains.load() == retained);
        r::Revision latest{};
        OK(r::InspectChange(Assets(), ticket.change, latest));
        return latest.ticket == ticket.change && latest.phase == phase && latest.before == p.version &&
               latest.after == r::Version{} && !latest.effective.frameId;
    }

    bool Conflicts(const char* const* args) {
        REQUIRE(Start(args) && Reject(true));
        r::Reclaimed released{};
        OK(r::Reclaim(Assets(), 1, released));
        REQUIRE(released.bytes && !released.shortage);
        // Each change between Ready and BeginFrame invalidates a different part
        // of the authorization. Neither the old nor a competing ticket may win.
        uint64_t* fields[]{&gate.session, &gate.generation, &gate.write};
        for (uint64_t* field : fields) {
            REQUIRE(Queue() && Compete(r::Phase::Directory) && Prepare(r::Phase::Ready));
            REQUIRE(Compete(r::Phase::Ready));
            const auto settled = ticket;
            ++*field;
            REQUIRE(Frame(r::Phase::Directory) && Prepare(r::Phase::Rejected));
            REQUIRE(receipt.result.status == Status::Conflict && receipt.result.fault == r::Fault::Version);
            REQUIRE(!files[1].refs && Collect() && Inspect(false));
            auto stale = settled;
            REQUIRE(r::CollectUpdate(Assets(), stale).status == Status::Stale);
        }
        REQUIRE(Queue() && Prepare(r::Phase::Ready) && Frame(r::Phase::Published));
        REQUIRE(Collect() && Inspect(true) && scenes.Release(World()));
        REQUIRE(nova::Pump(host.token) == Status::Ok);
        REQUIRE(scenes.Close(World()) && host.Stop());
        for (const auto& source : files) {
            REQUIRE(!source.refs && source.retains.load() == source.releases.load());
        }
        puts("transaction conflicts=3 competitors=6 recovery=published refs=0");
        return true;
    }

    bool Run(const char* const* args) {
        REQUIRE(Start(args) && Reject(true));
        r::Reclaimed released{};
        OK(r::Reclaim(Assets(), 1, released));
        REQUIRE(released.bytes && !released.shortage);
        files[1].missing = r::File::OnDemand;
        REQUIRE(Reject(false));
        files[1].missing = r::File::None;
        REQUIRE(Queue() && Prepare(r::Phase::Ready));
        REQUIRE(receipt.payload == kCandidateBytes && receipt.bindings == 3 && !receipt.placeholders);
        const auto firstRead = files[1].Count(r::File::OnDemand).bytes;
        REQUIRE(firstRead == kDemandBytes);

        // New reader and priority force reallocation. Removing just the
        // reader after the second Ready allows the validated bytes to survive.
        r::Batch extra{};
        OK(r::Track(Assets(), {kBlade, {}}, extra));
        OK(r::Prioritize(Assets(), kBlade, r::Priority::High));
        REQUIRE(Frame(r::Phase::Startup) && receipt.bindings == 4 && receipt.payload == kCandidateBytes);
        printf("transaction replan frame=%u bindings=%u payload=%llu\n", frames, receipt.bindings,
               U64(receipt.payload));
        REQUIRE(nova::SetSuspended(host.token, true) == Status::Ok && Prepare(r::Phase::Ready));
        const auto secondRead = files[1].Count(r::File::OnDemand).bytes;
        REQUIRE(secondRead == firstRead * 2 && receipt.bindings == 4);
        OK(r::Untrack(Assets(), extra));
        REQUIRE(Frame(r::Phase::Published) && receipt.bindings == 3 && !receipt.placeholders);
        REQUIRE(files[1].Count(r::File::OnDemand).bytes == secondRead);
        REQUIRE(Collect() && Inspect(true));

        REQUIRE(nova::Pump(host.token) == Status::Ok);
        r::Stats stats{};
        OK(r::Inspect(Assets(), stats));
        REQUIRE(!stats.reserved && stats.active == kCandidateBytes && stats.retired == 80 && stats.readers == 6);
        REQUIRE(scenes.Release(World()) && nova::Pump(host.token) == Status::Ok);
        OK(r::Inspect(Assets(), stats));
        REQUIRE(!stats.retired && stats.readers == 3);
        REQUIRE(scenes.Close(World()) && host.Stop());
        for (const auto& source : files) {
            REQUIRE(!source.refs && source.retains.load() == source.releases.load());
        }
        printf("transaction ok frame=%u mount=%llu lease=%llu sites=10:red,20:green main=red "
               "snapshots=3 demandBytes=%llu refs=0\n",
               frames, U64(receipt.after.mount), U64(original.before.lease), U64(secondRead));
        return true;
    }
};
} // namespace

int main(int argc, char** argv) {
    if (argc != 13) {
        return 2;
    }
    {
        Transaction conflict;
        if (!conflict.Conflicts(argv + 1)) {
            return 1;
        }
    }
    Transaction test;
    return test.Run(argv + 1) ? 0 : 1;
}

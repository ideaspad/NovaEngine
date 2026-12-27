// Independent CPU authorization of Q -> P. The sample command stays one-way.
// No green block is needed after the last site switches back to red, unless
// another reader or a carried priority still requests it.
#include "../app.hpp"

#include <nova/world_update_bridge.hpp>
#include <stdio.h>

namespace {
using namespace sample_app;
using U64 = unsigned long long;

#define REQUIRE(...)                                                                                                   \
    do {                                                                                                               \
        if (!(__VA_ARGS__)) {                                                                                          \
            fprintf(stderr, "return failed at %d: %s\n", __LINE__, #__VA_ARGS__);                                      \
            return false;                                                                                              \
        }                                                                                                              \
    } while (false)
#define OK(...) REQUIRE((__VA_ARGS__).status == Status::Ok)

constexpr w::TextureKey kRed{kBlade.guid, kBlade.localId, 1};
constexpr w::TextureKey kGreen{0xc300000000000013ULL, 8, 1};
constexpr r::Key kOther{kGreen.guid, kGreen.localId, 1, r::Kind::Texture};
constexpr uint64_t kStartup = 104 + 80; // main and red
constexpr uint64_t kWithGreen = kStartup + 80;
constexpr uint64_t kExact = kWithGreen + 80 + kStartup; // Q + first P's retained red + new P

enum class Case { Missing, Exact, Scene, Batch, High, Fixed, Tight };
enum class Failure { None, Missing, Budget };

constexpr bool Limited(Case mode) {
    return mode == Case::Exact || mode == Case::Tight;
}

struct Host {
    nova::RuntimeToken token{};
    w::ServiceConfig worlds{};
    r::ServiceConfig resources{};
    bool ownsWorld = false;
    bool ownsResources = false;

    static Status Life(void* context, nova::RuntimeToken runtime, nova::Stage stage) noexcept {
        auto& h = *static_cast<Host*>(context);
        if (stage == nova::Stage::Start) {
            const auto status = r::ResourceService(&h.resources, runtime, stage, h.ownsResources);
            if (status != Status::Ok || !h.worlds.types) {
                return status;
            }
            return w::WorldService(&h.worlds, runtime, stage, h.ownsWorld);
        }
        const auto scene = h.ownsWorld ? w::WorldService(&h.worlds, runtime, stage, h.ownsWorld) : Status::Ok;
        const auto assets =
            h.ownsResources ? r::ResourceService(&h.resources, runtime, stage, h.ownsResources) : Status::Ok;
        return scene == Status::Ok ? assets : scene;
    }
    bool Start(const r::MountInput& input, r::MountInfo& info) {
        resources.supports = sample::Supports;
        const nova::RuntimeConfig config{this, Life};
        REQUIRE(nova::CreateRuntime(nova::kRuntimeVersion, sizeof(config), &config, token) == Status::Ok);
        REQUIRE(nova::Start(token) == Status::Ok);
        OK(r::Mount(*resources.store, input, info));
        return true;
    }
    bool Stop() {
        REQUIRE(nova::RequestStop(token) == Status::Ok && nova::Pump(token) == Status::Ok && !resources.store &&
                !worlds.store);
        return nova::Release(token) == Status::Ok;
    }
};

struct ReturnTest {
    Host host{};
    sample::Files files[2]{};
    r::MountInput input[2]{};
    r::MountInfo verified[2]{};
    ScenePair pair{};
    r::Lease firstRed{};
    r::Batch batch{};
    w::WorldRef extra{};
    w::ComponentRef sprite{};
    r::UpdateGate gate{1, 1, 0, 1};
    uint64_t published = 0;

    r::Store& Assets() {
        return *host.resources.store;
    }
    w::Store& World() {
        return *host.worlds.store;
    }

    bool Start(const char* const* args, Case mode) {
        REQUIRE(sample::Parse(args, files[0], input[0]) && sample::Parse(args + 6, files[1], input[1]));
        Host verifier;
        REQUIRE(verifier.Start(input[1], verified[1]) && verifier.Stop());
        pair.nested = true;
        pair.ConfigureUpdate(host.worlds);
        host.worlds.resources = r::WorldResources(host.resources);
        host.resources.limits.readers = 8;
        if (Limited(mode)) {
            host.resources.limits.payloadBytes = mode == Case::Tight ? kExact - 1 : kExact;
        }
        REQUIRE(host.Start(input[0], verified[0]));
        REQUIRE(verified[0].buildId == verified[1].buildId && verified[0].sourceMap != verified[1].sourceMap);
        OK(r::EnableChanges(Assets()));
        OK(r::IncludeWorlds(Assets(), host.worlds));
        REQUIRE(pair.OpenUpdate(Assets(), World()));
        OK(r::Acquire(Assets(), kBlade, verified[0].version, firstRed));
        REQUIRE(firstRed.serial);
        if (Limited(mode)) {
            // Remove the three decoded prefab blocks before the first change.
            r::Reclaimed trim{};
            OK(r::Reclaim(Assets(), 104 + 104 + 200, trim));
            REQUIRE(trim.bytes == 408);
        }
        return true;
    }

    bool Live(r::MountInfo& current, w::TextureUpdate& field) {
        OK(r::Current(Assets(), current));
        const bool q = published == 1;
        const auto& info = verified[q ? 1 : 0];
        REQUIRE(current.version.runtime == host.token && current.version.revision == info.version.revision &&
                current.version.mount == verified[0].version.mount + published && current.delivery == info.delivery &&
                current.sourceMap == info.sourceMap);
        uint32_t states[3]{};
        REQUIRE(pair.InspectUpdate(World(), field, states));
        REQUIRE(states[0] == 0xa5010001u && states[1] == 0xa5010002u && states[2] == 0xa5010003u);
        REQUIRE(field.revision == 2 + published && field.before.lease == pair.leases[1] &&
                field.before.key == (q ? kGreen : kRed) && field.siteCount == 1 && field.sites[0] == 20);
        const w::ComponentRef refs[]{pair.sprites[0], pair.sprites[1], pair.sibling};
        for (uint32_t i = 0; i < 3; ++i) {
            w::ComponentView v{};
            OK(w::ReadComponent(World(), refs[i], v));
            REQUIRE(v.bindingCount == 1 && v.bindings[0].field == 1);
            const auto& b = v.bindings[0].binding;
            const bool green = q && i == 1;
            REQUIRE(b.key == (green ? kGreen : kRed) && b.version.mount == current.version.mount &&
                    b.lease == (i == 2 ? pair.siblingLease : pair.leases[i]));
            const auto& api = host.worlds.resources;
            w::TextureView view{};
            REQUIRE(api.read(api.context, b, view) == Status::Ok && view.rgba && view.rgba[0] == (green ? 0 : 255) &&
                    view.rgba[1] == (green ? 255 : 0));
        }
        return true;
    }

    bool Shift(bool liveGreen, Failure expect = Failure::None) {
        r::MountInfo before{};
        w::TextureUpdate target{};
        REQUIRE(Live(before, target));
        const uint32_t next = published ? 0u : 1u;
        target.after = next ? kGreen : kRed;
        ++gate.write;
        const r::UpdateSpec spec{&gate, gate, verified[next].sourceMap, &target};
        r::UpdateTicket ticket{};
        OK(r::QueueUpdate(Assets(), before.version, input[next], spec, ticket));
        r::Revision receipt{};
        for (uint32_t i = 0; i < 12; ++i) {
            const auto status = nova::Pump(host.token);
            REQUIRE(status == Status::Pending || status == Status::Ok);
            OK(r::InspectChange(Assets(), ticket.change, receipt));
            if (receipt.phase == r::Phase::Ready || receipt.phase == r::Phase::Rejected) {
                break;
            }
        }
        REQUIRE(receipt.before == before.version && !receipt.effective.frameId);
        if (receipt.phase == r::Phase::Ready) {
            REQUIRE(expect == Failure::None);
            if (!liveGreen) {
                r::Stats ready{};
                OK(r::Inspect(Assets(), ready));
                REQUIRE(ready.active == kWithGreen && ready.retired == (firstRed.serial ? 80u : 0u) &&
                        ready.reserved == kStartup);
            }
            nova::FrameReport report{};
            const nova::FrameWork work{nullptr, [](void*, const nova::FrameView&) noexcept { return Status::Ok; }};
            REQUIRE(nova::RunHeadlessFrame(host.token, {published + 1}, work, report) == Status::Ok && report.closed);
            OK(r::InspectChange(Assets(), ticket.change, receipt));
            REQUIRE(receipt.phase == r::Phase::Published && receipt.effective == report.token);
            ++published;
        }
        OK(r::CollectUpdate(Assets(), ticket));
        REQUIRE(nova::Pump(host.token) == Status::Ok);
        r::MountInfo after{};
        REQUIRE(Live(after, target));
        if (expect == Failure::Budget) {
            REQUIRE(receipt.phase == r::Phase::Rejected && receipt.result.status == Status::Capacity &&
                    receipt.result.fault == r::Fault::PayloadBudget && receipt.result.shortage == 1 &&
                    before.version == after.version && !receipt.after.mount);
        } else if (receipt.phase == r::Phase::Rejected) {
            if (expect != Failure::Missing) {
                fprintf(stderr, "unexpected rejection status=%u fault=%u payload=%llu shortage=%llu\n",
                        unsigned(receipt.result.status), unsigned(receipt.result.fault), U64(receipt.payload),
                        U64(receipt.result.shortage));
            }
            REQUIRE(expect == Failure::Missing && receipt.result.status == Status::Unavailable &&
                    receipt.result.fault == r::Fault::Missing && receipt.result.file == r::File::OnDemand &&
                    before.version == after.version);
        } else {
            REQUIRE(expect == Failure::None && receipt.phase == r::Phase::Published && receipt.after == after.version);
        }
        r::Stats stats{};
        OK(r::Inspect(Assets(), stats));
        REQUIRE(stats.active == (liveGreen ? kWithGreen : kStartup) && !stats.reserved && !stats.work &&
                !stats.receipts && stats.retired == (firstRed.serial ? 80u : 0u));
        REQUIRE(receipt.payload == (expect == Failure::Budget ? 0 : stats.active));
        r::Description green{};
        OK(r::Describe(Assets(), kOther, green));
        REQUIRE(green.resident == liveGreen);
        if (!firstRed.serial) {
            return true;
        }
        r::View old{};
        OK(r::Read(Assets(), firstRed, old));
        REQUIRE(old.pixels && old.pixels[0] == 255 && old.pixels[1] == 0 &&
                r::Check(Assets(), firstRed, after.version).status == Status::Stale);
        return true;
    }

    bool KeepGreen(Case mode) {
        if (mode == Case::Batch) {
            OK(r::Track(Assets(), {kOther}, batch));
        } else if (mode == Case::High || mode == Case::Fixed) {
            OK(r::Prioritize(Assets(), kOther, mode == Case::High ? r::Priority::High : r::Priority::Fixed));
        } else if (mode == Case::Scene) {
            // A second component has the same exact slice as the old target.
            OK(w::OpenWorld(World(), extra));
            w::Edit edit{};
            w::Draft collection{};
            w::Draft entity{};
            w::Draft component{};
            OK(w::Begin(World(), extra, edit));
            OK(w::StageCollection(World(), edit, 0xc300000000000022ULL, collection));
            OK(w::StageEntity(World(), edit, {{{}, collection}}, entity));
            const w::Field image{1, w::FieldKind::Texture, 0, kGreen};
            OK(w::StageComponent(World(), edit, {{{}, entity}, host.worlds.types[0].type, 11, &image, 1}, component));
            w::Published created[3]{};
            uint32_t count = 0;
            OK(w::Commit(World(), edit, created, 3, count));
            REQUIRE(count == 3);
            sprite = created[2].component;
        }
        return true;
    }
    bool CheckOther(Case mode) {
        r::MountInfo active{};
        OK(r::Current(Assets(), active));
        if (mode == Case::Scene) {
            w::ComponentView cv{};
            OK(w::ReadComponent(World(), sprite, cv));
            REQUIRE(cv.bindingCount == 1 && cv.bindings[0].binding.key == kGreen &&
                    cv.bindings[0].binding.version.mount == active.version.mount);
        } else if (mode == Case::Batch) {
            r::Selection selected{};
            OK(r::Selected(Assets(), batch, selected));
            REQUIRE(!selected.placeholder && selected.actual == kOther && selected.version == active.version);
        } else if (mode == Case::Fixed) {
            r::Stats stats{};
            OK(r::Inspect(Assets(), stats));
            REQUIRE(stats.fixed == 80);
        }
        r::Lease lease{};
        OK(r::Acquire(Assets(), kOther, active.version, lease));
        r::View view{};
        OK(r::Read(Assets(), lease, view));
        const bool green = view.pixels && !view.pixels[0] && view.pixels[1] == 255;
        OK(r::Release(Assets(), lease));
        return green;
    }

    bool Run(Case mode) {
        REQUIRE(Shift(true));
        const bool keep = mode != Case::Missing && !Limited(mode);
        REQUIRE(KeepGreen(mode));
        const auto prior = files[0].Count(r::File::OnDemand);
        if (!Limited(mode)) {
            files[0].missing = r::File::OnDemand;
        }
        if (keep) {
            REQUIRE(Shift(true, Failure::Missing) && CheckOther(mode));
            files[0].missing = r::File::None;
        } else if (mode == Case::Tight) {
            // Keep Q live on failure. Retry on the same mount after dropping only the first P lease.
            REQUIRE(Shift(true, Failure::Budget));
            OK(r::Release(Assets(), firstRed));
            REQUIRE(!firstRed.serial && nova::Pump(host.token) == Status::Ok);
        }
        REQUIRE(Shift(keep));
        const auto now = files[0].Count(r::File::OnDemand);
        if (keep) {
            REQUIRE(now.bytes > prior.bytes && CheckOther(mode));
        } else {
            REQUIRE(now.sizes == prior.sizes && now.reads == prior.reads && now.bytes == prior.bytes);
        }
        r::Stats stats{};
        OK(r::Inspect(Assets(), stats));
        REQUIRE(published == 2 && (mode != Case::Exact || stats.peak == kExact));
        REQUIRE(mode != Case::Tight || stats.peak < kExact);
        return true;
    }
    bool Stop() {
        if (batch.serial) {
            OK(r::Untrack(Assets(), batch));
        }
        if (extra.generation) {
            OK(w::CloseWorld(World(), extra));
        }
        if (firstRed.serial) {
            OK(r::Release(Assets(), firstRed));
        }
        REQUIRE(pair.Close(World()) && nova::Pump(host.token) == Status::Ok);
        r::Stats stats{};
        OK(r::Inspect(Assets(), stats));
        REQUIRE(!stats.readers && !stats.retired && !stats.reserved && !stats.work && !stats.receipts && host.Stop());
        for (auto& f : files) {
            REQUIRE(!f.refs && f.retains.load() == f.releases.load());
        }
        return true;
    }
};
} // namespace

int main(int argc, char** argv) {
    if (argc != 13) {
        return 2;
    }
    constexpr Case modes[]{Case::Missing, Case::Exact, Case::Scene, Case::Batch, Case::High, Case::Fixed, Case::Tight};
    bool passed = true;
    for (const auto mode : modes) {
        ReturnTest test;
        if (!test.Start(argv + 1, mode)) {
            return 1;
        }
        const bool ok = test.Run(mode);
        if (!test.Stop()) {
            return 1;
        }
        if (!ok) {
            fprintf(stderr, "return case=%u failed\n", unsigned(mode));
            passed = false;
        }
    }
    if (!passed) {
        return 1;
    }
    printf("return budget=527 shortage=1 retry=448 exact=528\n");
    printf("return ok P-Q-P readers=0 retained=80 budget=528 green=scene,batch,high,fixed\n");
    return 0;
}

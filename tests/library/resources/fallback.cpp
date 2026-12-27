#include "project/io.hpp"

#include <nova/resources_change.hpp>

#include <stdio.h>

namespace nova::resources {
namespace {
#define NOVA_REQUIRE(expr)                                                                                             \
    do {                                                                                                               \
        if (!(expr)) {                                                                                                 \
            fprintf(stderr, "fallback.cpp(%d): %s\n", __LINE__, #expr);                                                \
            return false;                                                                                              \
        }                                                                                                              \
    } while (false)

enum Sample : uint32_t { Base, Zero, Green, Empty, Demand, Count };
struct Input {
    sample::Files files{};
    MountInput mount{};
};

struct Host {
    ServiceConfig service{};
    bool owns = false;

    static Status Lifecycle(void* context, RuntimeToken token, Stage stage) noexcept {
        auto& host = *static_cast<Host*>(context);
        return ResourceService(&host.service, token, stage, host.owns);
    }
};

constexpr uint64_t kBlade = 0xc300000000000012ULL;
constexpr Key kWhole{kBlade, 0, 0, Kind::Texture};
constexpr Key kZero{kBlade, 0, 1, Kind::Texture};
constexpr Key kTip{kBlade, 7, 1, Kind::Texture};
constexpr Key kAbsent{kBlade, 8, 1, Kind::Texture};
// All three selections share one NBL1 block but must resolve independently.
constexpr Choice kChoices[] = {{kTip, kZero}, {kTip, kWhole}, {kZero, kTip}};
constexpr uint32_t kBindings = sizeof(kChoices) / sizeof(kChoices[0]);

bool Expect(Result result, Status status = Status::Ok, Fault fault = Fault::None, File file = File::None) noexcept {
    if (result.status == status && result.fault == fault && result.file == file) {
        return true;
    }
    fprintf(stderr, "status/fault/file=%u/%u/%u expected=%u/%u/%u guid=%llx offset=%llu\n",
            static_cast<unsigned>(result.status), static_cast<unsigned>(result.fault),
            static_cast<unsigned>(result.file), static_cast<unsigned>(status), static_cast<unsigned>(fault),
            static_cast<unsigned>(file), static_cast<unsigned long long>(result.guid),
            static_cast<unsigned long long>(result.offset));
    return false;
}

bool Pixel(const View& view, Key key, bool green) noexcept {
    const uint32_t size = key.hasLocalId ? 1 : 2;
    return view.data && view.bytes == 80 && view.width == 2 && view.height == 2 && !view.x && !view.y &&
           view.sliceWidth == size && view.sliceHeight == size && view.pixels && view.pixels[0] == (green ? 0 : 255) &&
           view.pixels[1] == (green ? 255 : 0) && !view.pixels[2] && view.pixels[3] == 255;
}

struct Scene {
    Store& store;
    RuntimeToken runtime;
    Input* inputs;
    MountInfo current{};
    Batch batches[kBindings]{};
    Sample active = Base;
    uint64_t clock = 0;

    bool Verify() const noexcept {
        const bool zero = active == Zero;
        const Key expected[] = {zero ? kZero : kTip, zero ? kWhole : kTip, zero ? kZero : kTip};
        const uint8_t* block = nullptr;
        for (uint32_t i = 0; i < kBindings; ++i) {
            Selection info{};
            NOVA_REQUIRE(Expect(Selected(store, batches[i], info)));
            NOVA_REQUIRE(info.choice.requested == kChoices[i].requested &&
                         info.choice.fallback == kChoices[i].fallback);
            NOVA_REQUIRE(info.actual == expected[i] && info.placeholder == (expected[i] != kChoices[i].requested));
            NOVA_REQUIRE(info.version == current.version);
            Lease lease{};
            NOVA_REQUIRE(Expect(AcquireBatch(store, batches[i], lease)));
            View view{};
            const bool valid = lease.key == expected[i] && lease.version == info.version &&
                               Expect(Check(store, lease, current.version)) && Expect(Read(store, lease, view)) &&
                               Pixel(view, expected[i], active == Green) && (!block || block == view.data);
            // The tracked batch still holds the block when this independent reader is returned.
            block = view.data;
            NOVA_REQUIRE(Expect(Release(store, lease)) && valid);
        }
        return true;
    }

    bool Advance(Sample next, Status status = Status::Ok, Fault fault = Fault::None, File file = File::None) noexcept {
        const Version before = current.version;
        const MountInput& input = inputs[next].mount;
        Change ticket{};
        NOVA_REQUIRE(Expect(QueueChange(store, before, input, ticket)));
        Revision receipt{};
        // Directory, startup, optional demand pack. Preparation cannot change a live batch.
        for (uint32_t step = 0; step < 6; ++step) {
            const Status pumped = Pump(runtime);
            NOVA_REQUIRE(pumped == Status::Ok || pumped == Status::Pending);
            NOVA_REQUIRE(Expect(InspectChange(store, ticket, receipt)) && receipt.ticket == ticket);
            NOVA_REQUIRE(receipt.before == before && receipt.after == Version{} && receipt.effective == FrameToken{});
            MountInfo unchanged{};
            NOVA_REQUIRE(Expect(Current(store, unchanged)) && unchanged.version == before && Verify());
            if (receipt.phase == Phase::Ready || receipt.phase == Phase::Rejected) {
                NOVA_REQUIRE(pumped == Status::Ok);
                break;
            }
            NOVA_REQUIRE(pumped == Status::Pending && receipt.result.status == Status::Pending);
        }
        const bool publish = status == Status::Ok;
        NOVA_REQUIRE(Expect(receipt.result, status, fault, file));
        NOVA_REQUIRE(receipt.phase == (publish ? Phase::Ready : Phase::Rejected));
        if (file == File::Catalog) {
            NOVA_REQUIRE(receipt.result.guid == kBlade);
        }
        FrameReport frame{};
        NOVA_REQUIRE(RunHeadlessFrame(runtime, {++clock}, {}, frame) == Status::Ok && frame.closed);
        MountInfo visible{};
        NOVA_REQUIRE(Expect(FrameMount(store, frame.token, visible)) && Expect(Current(store, current)));
        NOVA_REQUIRE(visible.version == current.version && visible.delivery == current.delivery);
        NOVA_REQUIRE(Expect(InspectChange(store, ticket, receipt)) && receipt.before == before);
        NOVA_REQUIRE(Expect(receipt.result, status, fault, file));
        if (publish) {
            NOVA_REQUIRE(receipt.phase == Phase::Published && receipt.effective == frame.token);
            NOVA_REQUIRE(receipt.after == current.version && current.version.mount != before.mount);
            NOVA_REQUIRE(current.delivery == input.delivery && receipt.bindings == kBindings);
            NOVA_REQUIRE(receipt.placeholders == (next == Zero ? 2u : 1u));
            // OnlyDemand needs just one 80-byte texture. Other inputs also start the 104-byte main prefab.
            NOVA_REQUIRE(receipt.payload == (next == Demand ? 80u : 184u));
            active = next;
        } else {
            NOVA_REQUIRE(receipt.phase == Phase::Rejected && receipt.after == Version{} &&
                         receipt.effective == FrameToken{});
            NOVA_REQUIRE(current.version == before && current.delivery == inputs[active].mount.delivery);
            NOVA_REQUIRE(!inputs[next].files.refs);
        }
        return Verify();
    }

    bool RejectMissingSlice(Choice choice) noexcept {
        Batch guard{};
        NOVA_REQUIRE(Expect(Track(store, choice, guard)));
        NOVA_REQUIRE(Advance(Zero, Status::Invalid, Fault::LocalId, File::Catalog));
        Selection original{};
        NOVA_REQUIRE(Expect(Selected(store, guard, original)) && original.actual == kTip && !original.placeholder);
        const Batch old = guard;
        NOVA_REQUIRE(Expect(Untrack(store, guard)) && guard == Batch{});
        NOVA_REQUIRE(Expect(Selected(store, old, original), Status::Stale, Fault::Expired));
        return true;
    }

    bool RejectChoice(Choice choice, Fault fault) const noexcept {
        Batch out{};
        const Result rejected = Track(store, choice, out);
        NOVA_REQUIRE(Expect(rejected, Status::Invalid, fault, File::Catalog));
        NOVA_REQUIRE(rejected.guid == kBlade && out == Batch{});
        return true;
    }

    bool Run() noexcept {
        NOVA_REQUIRE(Expect(Mount(store, inputs[Base].mount, current)) && Expect(EnableChanges(store)));
        NOVA_REQUIRE(RejectChoice({kZero, {}}, Fault::LocalId));
        NOVA_REQUIRE(RejectChoice({kZero, kAbsent}, Fault::LocalId));
        // A valid fallback cannot repair a malformed request.
        NOVA_REQUIRE(RejectChoice({{kBlade, 0, 0, Kind::Prefab}, kTip}, Fault::Type));
        NOVA_REQUIRE(RejectChoice({{kBlade, 0, 0, Kind::Texture, 1}, kTip}, Fault::Variant));
        NOVA_REQUIRE(RejectChoice({{kBlade, 7, 0, Kind::Texture}, kTip}, Fault::LocalId));
        for (uint32_t i = 0; i < kBindings; ++i) {
            NOVA_REQUIRE(Expect(Track(store, kChoices[i], batches[i])));
        }
        Stats stats{};
        NOVA_REQUIRE(Expect(Inspect(store, stats)) && stats.readers == kBindings);
        NOVA_REQUIRE(Verify());
        // An earlier matching batch must not lend its placeholder to a required or unresolvable one.
        NOVA_REQUIRE(RejectMissingSlice({kTip, {}}));
        NOVA_REQUIRE(RejectMissingSlice({kTip, kAbsent}));
        NOVA_REQUIRE(Advance(Zero));
        NOVA_REQUIRE(Advance(Empty, Status::Invalid, Fault::Key, File::Catalog));

        sample::Files& source = inputs[Demand].files;
        source.missing = File::OnDemand;
        NOVA_REQUIRE(Advance(Demand, Status::Unavailable, Fault::Missing, File::OnDemand));
        NOVA_REQUIRE(source.Count(File::OnDemand).sizes && !source.Count(File::OnDemand).reads);
        source.missing = File::None;
        // The final byte belongs to the unrelated preview prefab. An otherwise usable
        // texture must not bypass the integrity check of the complete on-demand pack.
        source.at = 367;
        source.corrupt = File::OnDemand;
        NOVA_REQUIRE(Advance(Demand, Status::Invalid, Fault::Digest, File::OnDemand));
        NOVA_REQUIRE(source.Count(File::OnDemand).bytes >= 368);
        source.corrupt = File::None;
        source.at = UINT64_MAX;

        Lease old{};
        NOVA_REQUIRE(Expect(AcquireBatch(store, batches[0], old)));
        View previous{};
        const bool restored = old.key == kZero && Advance(Green) &&
                              Check(store, old, current.version).status == Status::Stale &&
                              Expect(Read(store, old, previous)) && Pixel(previous, kZero, false);
        NOVA_REQUIRE(Expect(Release(store, old)) && restored);
        NOVA_REQUIRE(Advance(Demand));
        Description texture{};
        NOVA_REQUIRE(Expect(Describe(store, kTip, texture)) && texture.pack == File::OnDemand && texture.resident);
        NOVA_REQUIRE(Advance(Base));
        for (Batch& batch : batches) {
            NOVA_REQUIRE(Expect(Untrack(store, batch)) && batch == Batch{});
        }
        NOVA_REQUIRE(Expect(Inspect(store, stats)) && !stats.readers && !stats.reserved && !stats.scratch);
        return true;
    }
};

bool Test(const char* const* args) noexcept {
    Input inputs[Count]{};
    for (uint32_t i = 0; i < Count; ++i) {
        NOVA_REQUIRE(sample::Parse(args + i * 6, inputs[i].files, inputs[i].mount));
    }
    Host host{};
    host.service.supports = sample::Supports;
    const RuntimeConfig config{&host, Host::Lifecycle};
    RuntimeToken runtime{};
    NOVA_REQUIRE(CreateRuntime(kRuntimeVersion, sizeof(config), &config, runtime) == Status::Ok);
    const bool passed = Start(runtime) == Status::Ok && host.owns && host.service.store &&
                        Scene{*host.service.store, runtime, inputs}.Run();
    NOVA_REQUIRE(RequestStop(runtime) == Status::Ok && Pump(runtime) == Status::Ok && !host.owns &&
                 !host.service.store);
    NOVA_REQUIRE(nova::Release(runtime) == Status::Ok);
    for (const Input& input : inputs) {
        NOVA_REQUIRE(!input.files.refs && input.files.retains.load() == input.files.releases.load());
    }
    return passed;
}
} // namespace
} // namespace nova::resources

int main(int argc, char** argv) {
    if (argc != 31) {
        fprintf(stderr, "Expected v05, v05zero, v05B, empty and onlyDemand delivery arguments\n");
        return 2;
    }
    if (!nova::resources::Test(argv + 1)) {
        fprintf(stderr, "fallback failed for %s\n", argv[1]);
        return 1;
    }
    puts("fallback=ok");
    return 0;
}

#include "project/io.hpp"
#include <nova/resources_change.hpp>
#include <stdio.h>
#include <stdlib.h>

namespace {
using namespace nova;
using namespace nova::resources;

void Require(bool valid, int line, const char* test) noexcept {
    if (!valid) {
        fprintf(stderr, "stopping.cpp:%d failed %s\n", line, test);
        exit(1);
    }
}
#define NOVA_REQUIRE(call) Require((call), __LINE__, #call)

constexpr Key kSample{0xd800000000000001ull, 7, 1, Kind::Texture};
constexpr Key kBlade{0xc300000000000012ull, 7, 1, Kind::Texture};
enum class KindOfRun {
    Uninterrupted,
    FirstRead,
    FirstSize,
    FirstRetain,
    FirstPackage,
    FirstType,
    DuringPump,
    DuringOpen,
    DuringWork,
    BeforeDrain,
    AfterDrain
};

struct Host {
    ServiceConfig config{};
    RuntimeToken token{};
    bool owns = false;
    sample::Files files{};
    MountInput input{};
    MountInfo current{};
    Source original{};
    Lease reader{};
    RequestToken request{};
    Ticket ticket{};
    KindOfRun mode = KindOfRun::Uninterrupted;
    uint32_t validate = 0;
    uint32_t extraTypes = 0;
    uint32_t extraSizes = 0;
    uint32_t callbacks = 0;
    uint32_t settled = 0;
    uint32_t cancelled = 0;
    uint32_t drains = 0;
    uint32_t cleaned = 0;
    uint32_t entered = 0;
    uint32_t stopCalls = 0;
    uint32_t extraReads = 0;
    bool rejected = false;
    Store& Data() noexcept {
        NOVA_REQUIRE(owns && config.store);
        return *config.store;
    }

    static Status Life(void* p, RuntimeToken runtime, Stage stage) noexcept {
        auto& h = *static_cast<Host*>(p);
        h.cancelled += stage == Stage::Cancel;
        h.drains += stage == Stage::Drain;
        h.cleaned += stage == Stage::Cleanup;
        return ResourceService(&h.config, runtime, stage, h.owns);
    }

    static Status OnDeliver(void* p, RequestToken, const Notice&) noexcept {
        ++static_cast<Host*>(p)->callbacks;
        return Status::Ok;
    }

    static void OnSettle(void* p, RequestToken t, Status status) noexcept {
        auto& h = *static_cast<Host*>(p);
        NOVA_REQUIRE(t == h.request && status == Status::Cancelled && ++h.settled == 1);
        NOVA_REQUIRE(Pump(h.token) == Status::Reentrant);
        NOVA_REQUIRE(Cancel(h.Data(), t).status == Status::Reentrant);
        NOVA_REQUIRE(RunWork(h.Data(), h.ticket).status == Status::Reentrant);
    }

    static void OnCancel(void* p, uint64_t job) noexcept {
        auto& h = *static_cast<Host*>(p);
        NOVA_REQUIRE(job == h.ticket.serial && !h.settled && ++h.entered == 1);
        NOVA_REQUIRE(Pump(h.token) == Status::Reentrant);
        NOVA_REQUIRE(RequestStop(h.token) == Status::Ok);
        NOVA_REQUIRE(Cancel(h.Data(), h.request).status == Status::Reentrant);
        NOVA_REQUIRE(Release(h.Data(), h.reader).status == Status::Ok && h.reader == Lease{});
        NOVA_REQUIRE(RunWork(h.Data(), h.ticket).status == Status::Reentrant);
    }

    void StopFromSource(bool duringMaintenance) noexcept {
        NOVA_REQUIRE(++stopCalls == 1);
        MountInfo none{};
        none.entries = 9876;
        NOVA_REQUIRE(Current(Data(), none).status == Status::Reentrant && none.entries == 9876);
        NOVA_REQUIRE(RequestStop(token) == Status::Ok);
        NOVA_REQUIRE(Pump(token) == (duringMaintenance ? Status::Reentrant : Status::Pending));
        NOVA_REQUIRE(owns && config.store);
        if (mode == KindOfRun::DuringWork) {
            NOVA_REQUIRE(settled == 1 && entered == 1 && !callbacks);
        }
    }

    static bool Supports(void* p, uint64_t guid, const FieldSpec* fields, uint32_t count) noexcept {
        auto& h = *static_cast<Host*>(p);
        ++h.validate;
        const bool ok = sample::Supports(nullptr, guid, fields, count);
        NOVA_REQUIRE(ok);
        if (h.stopCalls) {
            ++h.extraTypes;
        } else if (h.mode == KindOfRun::DuringPump || h.mode == KindOfRun::DuringOpen ||
                   h.mode == KindOfRun::FirstType) {
            h.StopFromSource(h.mode != KindOfRun::FirstType);
        }
        return ok && !h.rejected;
    }

    static Status Retain(void* p) noexcept {
        auto& h = *static_cast<Host*>(static_cast<sample::Files*>(p)->hookContext);
        const Status result = h.original.retain(p);
        if (result == Status::Ok && h.mode == KindOfRun::FirstRetain) {
            h.StopFromSource(false);
        }
        return result;
    }

    static Status Size(void* p, File file, uint64_t& out) noexcept {
        auto& h = *static_cast<Host*>(static_cast<sample::Files*>(p)->hookContext);
        if (h.stopCalls) {
            ++h.extraSizes;
        } else if (h.mode == KindOfRun::FirstSize) {
            h.StopFromSource(false);
        }
        return h.original.size(p, file, out);
    }

    static void OnRead(void* p, File file, uint64_t job, uint64_t, uint32_t) noexcept {
        auto& h = *static_cast<Host*>(p);
        if (h.stopCalls) {
            ++h.extraReads;
        } else if (h.mode == KindOfRun::FirstRead || (h.mode == KindOfRun::FirstPackage && file == File::Startup) ||
                   (h.mode == KindOfRun::DuringWork && job)) {
            h.StopFromSource(false);
        }
    }

    void Init(const char* const* args) noexcept {
        NOVA_REQUIRE(sample::Parse(args, files, input));
        files.hookContext = this;
        files.beforeRead = OnRead;
        files.onCancel = OnCancel;
        original = input.source;
        input.source.size = Size;
        input.source.retain = Retain;
        config.context = this;
        config.supports = Supports;
        const RuntimeConfig cfg{this, Life};
        NOVA_REQUIRE(CreateRuntime(kRuntimeVersion, sizeof(cfg), &cfg, token) == Status::Ok);
        NOVA_REQUIRE(Start(token) == Status::Ok && owns);
    }

    void MountBase() noexcept {
        NOVA_REQUIRE(Mount(Data(), input, current).status == Status::Ok);
        NOVA_REQUIRE(EnableChanges(Data(), 1).status == Status::Ok);
    }

    void Finish() noexcept {
        NOVA_REQUIRE(RequestStop(token) == Status::Ok && Pump(token) == Status::Ok);
        RuntimeInfo state{};
        NOVA_REQUIRE(QueryRuntime(token, state) == Status::Ok && state.state == RuntimeState::Stopped);
        NOVA_REQUIRE(state.firstError == Status::Ok && state.cleanupError == Status::Ok);
        NOVA_REQUIRE(!owns && !config.store && files.refs == 0 && files.retains == files.releases);
        NOVA_REQUIRE(cancelled == 1 && cleaned == 1 && drains >= 1);
        NOVA_REQUIRE(nova::Release(token) == Status::Ok);
        NOVA_REQUIRE(RequestStop(token) == Status::Stale);
    }

    void ProbeMount(KindOfRun which) noexcept {
        mode = which;
        current.entries = 999;
        const Result result = Mount(Data(), input, current);
        NOVA_REQUIRE(result.status == Status::Cancelled && current.entries == 999 && files.refs == 0);
        NOVA_REQUIRE(stopCalls == 1);
        Finish();
        NOVA_REQUIRE(!extraReads && !extraSizes && !extraTypes);
    }

    void ProbeType(KindOfRun which, bool reject) noexcept {
        MountBase();
        const uint32_t baseline = validate;
        NOVA_REQUIRE(baseline > 1);
        mode = which;
        rejected = reject;
        Change change{};
        NOVA_REQUIRE(QueueChange(Data(), current.version, input, change).status == Status::Ok);
        FrameToken frame{};
        const Status result = which == KindOfRun::DuringOpen ? BeginFrame(token, {100}, frame) : Pump(token);
        NOVA_REQUIRE(result == Status::Cancelled && frame == FrameToken{});
        printf("candidate baseline=%u invoked=%u afterStopType=%u afterStopSize=%u afterStopRead=%u\n", baseline,
               validate - baseline, extraTypes, extraSizes, extraReads);
        NOVA_REQUIRE(stopCalls == 1 && !extraTypes && !extraReads && !extraSizes && validate == baseline + 1);
        Revision revision{};
        NOVA_REQUIRE(InspectChange(Data(), change, revision).status == Status::Ok &&
                     revision.phase == Phase::Cancelled && revision.result.status == Status::Cancelled);
        NOVA_REQUIRE(revision.effective == FrameToken{} && revision.after == Version{} && files.refs == 1);
        MountInfo now{};
        NOVA_REQUIRE(Current(Data(), now).status == Status::Ok && now.version == current.version);
        Finish();
        printf("supports path=%s value=%d baseline=%u entered=1 next=0 publication=0 cleanup=1\n",
               which == KindOfRun::DuringOpen ? "begin" : "pump", static_cast<int>(!reject), baseline);
    }

    void ProbeWork(KindOfRun which, Ticket previous) noexcept {
        MountBase();
        mode = which;
        NOVA_REQUIRE(Acquire(Data(), kBlade, current.version, reader).status == Status::Ok);
        const Listener listener{this, 4, 9, nullptr, OnDeliver, OnSettle};
        NOVA_REQUIRE(Request(Data(), kSample, listener, request).status == Status::Ok);
        NOVA_REQUIRE(TakeWork(Data(), ticket).status == Status::Ok);
        if (previous.serial) {
            NOVA_REQUIRE(previous.runtime.id == token.id && previous.runtime.generation != token.generation);
            NOVA_REQUIRE(previous.serial == ticket.serial && previous.mount == ticket.mount);
            NOVA_REQUIRE(RunWork(Data(), previous).status == Status::Stale);
        }
        {
            if (which == KindOfRun::BeforeDrain || which == KindOfRun::AfterDrain) {
                NOVA_REQUIRE(RequestStop(token) == Status::Ok);
                ++stopCalls;
                RequestToken after{};
                NOVA_REQUIRE(Request(Data(), kSample, listener, after).status == Status::Stale &&
                             after == RequestToken{});
                Ticket another{};
                NOVA_REQUIRE(TakeWork(Data(), another).status == Status::Stale && another == Ticket{});
                if (which == KindOfRun::AfterDrain) {
                    NOVA_REQUIRE(Pump(token) == Status::Pending && settled == 1 && !entered);
                }
            }
            NOVA_REQUIRE(RunWork(Data(), ticket).status == Status::Ok);
            if (which == KindOfRun::BeforeDrain) {
                NOVA_REQUIRE(Pump(token) == Status::Pending && !entered && reader.serial);
                NOVA_REQUIRE(Release(Data(), reader).status == Status::Ok);
            } else if (which == KindOfRun::AfterDrain) {
                NOVA_REQUIRE(!extraSizes && !extraReads && !entered && reader.serial);
                NOVA_REQUIRE(Release(Data(), reader).status == Status::Ok);
            }
        }
        NOVA_REQUIRE(RunWork(Data(), ticket).status == Status::Stale);
        uint32_t count = 0;
        NOVA_REQUIRE(PumpReads(Data(), 1, count).status == Status::Ok &&
                     count == (which == KindOfRun::BeforeDrain ? 0u : 1u));
        Stats stats{};
        NOVA_REQUIRE(Inspect(Data(), stats).status == Status::Ok && !stats.receipts && !stats.readers && !stats.work &&
                     !stats.scratch && stats.late == 1 && stats.cancels == 1);
        NOVA_REQUIRE(settled == 1 && !callbacks);
        Finish();
    }
};
} // namespace

int main(int argc, char** argv) {
    NOVA_REQUIRE(argc == 13);
    constexpr KindOfRun initial[] = {KindOfRun::FirstRetain, KindOfRun::FirstSize, KindOfRun::FirstRead,
                                     KindOfRun::FirstType, KindOfRun::FirstPackage};
    for (KindOfRun trigger : initial) {
        Host host{};
        host.Init(argv + 1);
        host.ProbeMount(trigger);
    }
    Host negative{};
    negative.Init(argv + 1);
    negative.rejected = true;
    negative.ProbeMount(KindOfRun::FirstType);
    for (int reject = 0; reject < 2; ++reject) {
        for (int begin = 0; begin < 2; ++begin) {
            Host candidate{};
            candidate.Init(argv + 1);
            candidate.ProbeType(begin ? KindOfRun::DuringOpen : KindOfRun::DuringPump, reject != 0);
        }
    }
    Ticket previous{};
    constexpr KindOfRun work[] = {KindOfRun::DuringWork, KindOfRun::BeforeDrain, KindOfRun::AfterDrain};
    for (KindOfRun trigger : work) {
        Host host{};
        host.Init(argv + 7);
        host.ProbeWork(trigger, previous);
        previous = host.ticket;
    }
    Host retry{};
    retry.Init(argv + 7);
    retry.files.failRetain = true;
    NOVA_REQUIRE(Mount(retry.Data(), retry.input, retry.current).status == Status::Failed);
    NOVA_REQUIRE(!retry.files.refs && !retry.files.releases && !retry.files.retains);
    retry.files.failRetain = false;
    retry.MountBase();
    FrameReport report{};
    NOVA_REQUIRE(RunHeadlessFrame(retry.token, {1}, {}, report) == Status::Ok && report.closed);
    NOVA_REQUIRE(RunWork(retry.Data(), previous).status == Status::Stale);
    retry.Finish();
    puts("stopping=ok");
}

#include <kernel.hpp>
#include <new>
#include <stdio.h>
#include <utility>

namespace {
using namespace nova;

#define REQUIRE(condition)                                                                                             \
    do {                                                                                                               \
        if (!(condition)) {                                                                                            \
            fprintf(stderr, "C04 failure line %d: %s\n", __LINE__, #condition);                                         \
            return false;                                                                                              \
        }                                                                                                              \
    } while (0)

enum Point : unsigned {
    First, Decision, Prepare, Motion, Structural, Hierarchy, Gather, Simulate, Apply,
    PostA, PostB, Seal, Commit, Undo, Update, Extract, Render, Last, NoFault
};
const Error kFirstError{ErrorCode::IOError, "C04", "first", 71};
const Error kSecondError{ErrorCode::InvalidHandle, "C04", "second", 93};

struct World {
    uint64_t tick = 0;
    uint64_t rng = 7;
    uint32_t input = 0;
    uint32_t entities = 3;
    uint32_t matrix = 0;
    uint32_t camera = 0;
    uint32_t visibility = 0;
    uint32_t score = 0;
    bool operator==(const World&) const = default;
};

struct Driver {
    EngineApp* app = nullptr;
    StringName pulse{};
    World published{};
    World candidate{};
    World snapshots[4]{};
    unsigned sequence[96]{};
    unsigned used = 0;
    unsigned where = NoFault;
    unsigned tick = 0;
    unsigned effects = 0;
    unsigned undos = 0;
    unsigned rejectedFollowerCalls = 0;
    bool invalid = false;
    bool shutdownAtSeal = false;
    void Record(unsigned point) {
        if (used < 96) {
            sequence[used++] = point;
        } else {
            invalid = true;
        }
    }
    void StageCall(unsigned point) {
        Record(point);
        if (point < Seal) {
            invalid |= app->CommittedTick() != published.tick || app->CurrentTick() != published.tick + 1;
            switch (point) {
                case First:
                    candidate = published;
                    ++candidate.tick;
                    ++candidate.input;
                    break;
                case Decision: candidate.rng = candidate.rng * 31u + candidate.input; break;
                case Prepare: candidate.score += candidate.input; break;
                case Motion: ++candidate.matrix; break;
                case Structural: candidate.entities += 2; break;
                case Hierarchy: candidate.matrix *= candidate.entities; break;
                case Gather: candidate.camera += candidate.matrix; break;
                case Simulate: candidate.visibility = candidate.matrix ^ candidate.camera; break;
                case Apply: candidate.score += candidate.visibility; break;
                case PostA: ++candidate.score; break;
                case PostB: candidate.score *= 3; break;
                default: invalid = true; break;
            }
        } else {
            invalid |= published != candidate || app->CurrentTick() != published.tick;
        }
        if (where == point && app->CurrentTick() == tick) {
            // Re-enter control dispatch while a simulation callback is active.
            // A later subscriber must not act after the first subscriber fails.
            if (point == Motion) {
                app->Emit(pulse);
            } else {
                app->AbortFrame(kFirstError);
            }
            app->AbortFrame(kSecondError);
        }
    }
};

struct Plugin final : IPlugin {
    struct Hook {
        Driver* driver;
        unsigned point;
    };
    Hook hooks[NoFault]{};
    Driver& driver;
    explicit Plugin(Driver& state) : driver(state) {}
    StringView Name() const override { return "C04"; }
    Result<void> Build(PluginContext& ctx) override {
        auto add = [&](unsigned point, Stage stage) -> Result<void> {
            hooks[point] = {&driver, point};
            Callback<void(float)> cb{[](void* raw, float) {
                auto& hook = *static_cast<Hook*>(raw);
                hook.driver->StageCall(hook.point);
            }, &hooks[point]};
            if (stage == Stage::FixedUpdate) {
                return ctx.RegisterFixedSystem(static_cast<FixedPhase>(point - Decision), "fixed", std::move(cb));
            }
            return ctx.RegisterStageSystem(stage, "stage", std::move(cb));
        };
        Result<void> status = add(First, Stage::First);
        // Deliberately register subphases backwards. PostA/PostB tie and must
        // retain registration order ahead of the unique owner confirmation.
        for (unsigned p = Apply; status && p >= Decision; --p) {
            status = add(p, Stage::FixedUpdate);
        }
        if (status) status = add(PostA, Stage::PostUpdate);
        if (status) status = add(PostB, Stage::PostUpdate);
        if (status) status = add(Update, Stage::Update);
        if (status) status = add(Extract, Stage::Extract);
        if (status) status = add(Render, Stage::Render);
        if (status) status = add(Last, Stage::Last);
        if (!status) return status;
        status = ctx.SubscribeControlEvent(driver.pulse, {[](void* raw, Span<const uint8_t>) {
            static_cast<Driver*>(raw)->app->AbortFrame(kFirstError);
        }, &driver});
        if (!status) return status;
        status = ctx.SubscribeControlEvent(driver.pulse, {[](void* raw, Span<const uint8_t>) {
            ++static_cast<Driver*>(raw)->rejectedFollowerCalls;
        }, &driver});
        if (!status) return status;
        status = ctx.RegisterFixedStepCommit(
            {[](void* raw, uint64_t tick) {
                auto& d = *static_cast<Driver*>(raw);
                d.Record(Commit);
                d.invalid |= !d.app->InCommitBoundary() || d.app->CommittedTick() != tick ||
                             d.app->CurrentTick() != tick || d.candidate.tick != tick || tick > 3;
                d.published = d.candidate;
                if (tick <= 3) d.snapshots[tick] = d.published;
                ++d.effects;
                d.app->AbortFrame(kSecondError);
            }, &driver},
            {[](void* raw, uint64_t tick, Stage, Error error) {
                auto& d = *static_cast<Driver*>(raw);
                d.Record(Undo);
                d.invalid |= !d.app->InCommitBoundary() || d.app->CurrentTick() != tick ||
                             d.app->CommittedTick() != tick || d.published.tick != tick ||
                             error.code != kFirstError.code || error.position != kFirstError.position;
                d.candidate = d.published;
                ++d.undos;
                d.app->AbortFrame(kSecondError);
            }, &driver},
            {[](void* raw, uint64_t tick) -> Result<void> {
                auto& d = *static_cast<Driver*>(raw);
                d.Record(Seal);
                d.invalid |= !d.app->InCommitBoundary() || d.app->CurrentTick() != tick ||
                             d.app->CommittedTick() + 1 != tick || d.published.tick + 1 != tick;
                if (d.shutdownAtSeal && tick == d.tick) d.app->Shutdown();
                if (d.where == Seal && tick == d.tick) return kFirstError;
                return {};
            }, &driver});
        if (!status) return status;
        // A second owner could reject after the first owner has accepted.
        // Reject the entire registration and leave the first triple untouched.
        Callback<Result<void>(uint64_t)> secondSeal{[](void* raw, uint64_t) -> Result<void> {
            static_cast<Driver*>(raw)->invalid = true;
            return kSecondError;
        }, &driver};
        const auto duplicate = ctx.RegisterFixedStepCommit(
            {[](void* raw, uint64_t) { static_cast<Driver*>(raw)->invalid = true; }, &driver},
            {[](void* raw, uint64_t, Stage, Error) { static_cast<Driver*>(raw)->invalid = true; }, &driver},
            std::move(secondSeal));
        if (secondSeal || duplicate.Code() != ErrorCode::AlreadyExists) return kSecondError;
        return {};
    }
};

struct Control final : pal::ILifecycle {
    EngineApp* app = nullptr;
    bool refuse = false;
    pal::CapabilityInfo Query(pal::Capability) const override { return {}; }
    void PumpControl() override {
        if (refuse) {
            app->AbortFrame(kFirstError);
            app->Shutdown();
        }
    }
    bool Paused() const override { return false; }
    uint64_t Revision() const override { return 0; }
};

bool CheckTrace(const Driver& d, unsigned commits, unsigned fault) {
    unsigned index = 0;
    for (unsigned i = 0; i < commits; ++i) {
        for (unsigned point = First; point <= Commit; ++point) {
            REQUIRE(d.sequence[index++] == point);
        }
    }
    if (fault <= Seal) {
        for (unsigned point = First; point <= fault; ++point) {
            REQUIRE(d.sequence[index++] == point);
        }
        REQUIRE(d.sequence[index++] == Undo);
    } else {
        const unsigned end = fault == NoFault ? Last : fault;
        for (unsigned point = Update; point <= end; ++point) {
            REQUIRE(d.sequence[index++] == point);
        }
    }
    REQUIRE(index == d.used);
    return true;
}

bool Run(pal::HeadlessHost& host, StringName pulse, bool realtime, unsigned fault, unsigned tick,
         World* reference, bool stop = false, bool refusePump = false) {
    Driver d{};
    d.pulse = pulse;
    d.where = fault;
    d.tick = tick;
    d.shutdownAtSeal = stop;
    EngineConfig cfg{};
    cfg.fixedDeltaSeconds = 0.01;
    EngineApp app(cfg);
    d.app = &app;
    Control control;
    control.app = &app;
    control.refuse = refusePump;
    auto services = host.Services();
    services.lifecycle = &control;
    REQUIRE(app.Inject(services));
    void* storage = host.heap.Allocate(sizeof(Plugin), alignof(Plugin));
    REQUIRE(storage);
    Unique<IPlugin> plugin(::new (storage) Plugin(d), [](IPlugin* ptr, void* raw) noexcept {
        auto* typed = static_cast<Plugin*>(ptr);
        typed->~Plugin();
        (void)static_cast<HeapAllocator*>(raw)->Deallocate(typed, sizeof(Plugin), alignof(Plugin));
    }, &host.heap);
    REQUIRE(app.AddPlugin(std::move(plugin)) && app.Initialize());
    const auto bytes = host.heap.ActiveBytes();
    const auto result = realtime ? app.Tick(0.03) : app.StepFixedTicks(3);
    const auto report = app.LastFrameReport();
    REQUIRE(!d.invalid && !d.rejectedFollowerCalls && host.heap.ActiveBytes() == bytes);
    if (refusePump) {
        REQUIRE(result.Code() == ErrorCode::IOError && report.firstError.position == 71);
        REQUIRE(!d.used && !report.inputTicks && !report.committedSteps && !report.endAccumulatorTicks);
    } else if (stop) {
        const bool rejected = fault == Seal;
        REQUIRE(!app.Published() && !app.InCommitBoundary());
        REQUIRE(result.Code() == (rejected ? ErrorCode::IOError : ErrorCode::Canceled));
        REQUIRE(d.effects == (rejected ? 0u : 1u) && d.undos == (rejected ? 1u : 0u));
        REQUIRE(report.committedSteps == d.effects && report.sealRejected == rejected);
        REQUIRE(report.endAccumulatorTicks == (3u - d.effects) * app.FixedStepTicks());
    } else if (fault == NoFault) {
        REQUIRE(result && d.effects == 3 && !report.hasError && CheckTrace(d, 3, NoFault));
        for (unsigned i = 0; i <= 3; ++i) reference[i] = d.snapshots[i];
    } else {
        const bool fixed = fault <= Seal;
        const unsigned prefix = fixed ? tick - 1 : 3;
        const Stage expected = fault == First ? Stage::First : fault <= Apply ? Stage::FixedUpdate :
                               fixed ? Stage::PostUpdate : fault == Update ? Stage::Update :
                               fault == Extract ? Stage::Extract : fault == Render ? Stage::Render : Stage::Last;
        REQUIRE(result.Code() == ErrorCode::IOError && result.GetError().position == 71);
        REQUIRE(report.hasError && report.firstError.code == ErrorCode::IOError && report.firstError.position == 71);
        REQUIRE(report.failedStage == expected && report.failedAttemptTick == tick);
        REQUIRE(report.sealRejected == (fault == Seal) && (report.failedRegistration == 0) == (fault == Seal));
        if (expected == Stage::FixedUpdate) REQUIRE(static_cast<unsigned>(report.failedPhase) == fault - Decision);
        REQUIRE(report.committedSteps == prefix && report.endTick == prefix && app.CommittedTick() == prefix);
        REQUIRE(report.endAccumulatorTicks == (realtime ? (3u - prefix) * app.FixedStepTicks() : 0u));
        REQUIRE(!report.substepDroppedTicks && !report.clampDroppedTicks);
        REQUIRE(d.published == reference[prefix] && d.candidate == d.published);
        REQUIRE(d.effects == prefix && d.undos == (fixed ? 1u : 0u) && CheckTrace(d, prefix, fault));
        d.used = 0;
        d.where = NoFault;
        REQUIRE(realtime ? app.Tick(0.0) : app.StepFixedTicks(3u - prefix));
        REQUIRE(CheckTrace(d, 3u - prefix, NoFault));
        REQUIRE(d.effects == 3 && !d.invalid && !app.PendingBacklogTicks() && !app.LastFrameReport().hasError);
        for (unsigned i = 1; i <= 3; ++i) REQUIRE(d.snapshots[i] == reference[i]);
    }
    app.Shutdown();
    REQUIRE(app.Stopped());
    return true;
}
} // namespace

int main() {
    pal::HeadlessHost host;
    {
        StringInternTable table(host.heap.Context());
        StringName pulse;
        if (!table.TryIntern("fixed.failure", pulse)) return 1;
        for (unsigned mode = 0; mode < 2; ++mode) {
            World reference[4]{};
            if (!Run(host, pulse, mode != 0, NoFault, 0, reference)) return 1;
            for (unsigned point = First; point <= Seal; ++point) {
                for (unsigned tick = 1; tick <= 3; ++tick) {
                    if (!Run(host, pulse, mode != 0, point, tick, reference)) return 1;
                }
            }
            for (unsigned point = Update; point <= Last; ++point) {
                if (!Run(host, pulse, mode != 0, point, 3, reference)) return 1;
            }
        }
        World reference[4]{};
        if (!Run(host, pulse, true, NoFault, 1, reference, true) ||
            !Run(host, pulse, true, Seal, 1, reference, true) ||
            !Run(host, pulse, true, NoFault, 1, reference, false, true)) return 1;
    }
    if (host.heap.ActiveCount() || host.heap.InvalidDeallocationCount()) return 1;
    puts("PASS C04 fixed=72 display=8 reference=2 shutdown=3");
    return 0;
}

// Kernel CORE-07 (atomic TimeScale/Hitstop fixed-step rollback) and CORE-30 (K-D1 mid-frame
// hitstop substep drop accounting + deterministic 30/60/120 FPS replay) regression suite.
// Strict ADR-0012 zero-STL C++20 compliance.

#include <kernel.hpp>

#include <math.h>
#include <new>
#include <stdint.h>
#include <stdio.h>
#include <utility>

namespace {
using namespace nova;

uint64_t g_checks = 0;
uint64_t g_failures = 0;

#define REQUIRE(cond, msg)                                                                                             \
    do {                                                                                                               \
        ++g_checks;                                                                                                    \
        if (!(cond)) {                                                                                                 \
            ++g_failures;                                                                                              \
            fprintf(stderr, "FAIL [%s:%d] %s (%s)\n", __FILE__, __LINE__, msg, #cond);                                 \
            return false;                                                                                              \
        }                                                                                                              \
    } while (0)

template <class T, class... Args>
Unique<IPlugin> MakePlugin(HeapAllocator& heap, Args&&... args) {
    void* storage = heap.Allocate(sizeof(T), alignof(T));
    if (!storage) {
        return {};
    }
    T* obj = ::new (storage) T(std::forward<Args>(args)...);
    return Unique<IPlugin>(
        obj,
        [](IPlugin* ptr, void* raw) noexcept {
            auto* typed = static_cast<T*>(ptr);
            typed->~T();
            (void)static_cast<HeapAllocator*>(raw)->Deallocate(typed, sizeof(T), alignof(T));
        },
        &heap);
}

bool CheckConservation(const EngineApp& app, const FrameReport& rep) noexcept {
    if (!rep.realtime || rep.suppressed || rep.droppedOverflowSeconds > 0.0) {
        return true;
    }
    if (rep.appliedTimeScale == 0.0) {
        return rep.committedSteps == 0u && rep.endTick == rep.startTick &&
               rep.endAccumulatorTicks == rep.beginAccumulatorTicks && rep.substepDroppedTicks == 0u &&
               rep.endAccumulatorTicks == app.PendingBacklogTicks();
    }
    if (rep.appliedTimeScale != 1.0) {
        return (rep.endTick - rep.startTick) == rep.committedSteps &&
               rep.endAccumulatorTicks == app.PendingBacklogTicks();
    }
    const uint64_t lhs = rep.beginAccumulatorTicks + rep.inputTicks;
    const uint64_t rhs = static_cast<uint64_t>(rep.committedSteps) * app.FixedStepTicks() + rep.endAccumulatorTicks +
                         rep.clampDroppedTicks + rep.substepDroppedTicks;
    return lhs == rhs && (rep.endTick - rep.startTick) == rep.committedSteps &&
           rep.endAccumulatorTicks == app.PendingBacklogTicks();
}

uint64_t StepDigest(uint64_t acc, uint64_t tick) noexcept {
    return (acc ^ (tick * UINT64_C(0x9E3779B97F4A7C15))) * UINT64_C(6364136223846793005) + UINT64_C(1442695040888963407);
}

// ============================================================================
// Suite 1: CORE-30 K-D1 — Mid-frame hitstop substep drop accounting & conservation
// ============================================================================
bool TestKd1MidFrameHitstopAccounting(HeapAllocator& heap) {
    struct Kd1State {
        EngineApp* app = nullptr;
        uint64_t triggerAtTick = 15;
        double hitstopSec = 0.100;
        bool triggerInCommit = false;
        bool triggered = false;
        uint64_t digest = UINT64_C(0xCAFEBABE12345678);
        uint64_t stepDigests[128]{};
        uint64_t committedCount = 0;
    };

    class Kd1Plugin final : public IPlugin {
    public:
        explicit Kd1Plugin(Kd1State& s) noexcept : m_s(s) {}
        StringView Name() const override { return "Core30.KD1"; }
        Result<void> Build(PluginContext& ctx) override {
            Result<void> r = ctx.RegisterFixedSystem(
                FixedPhase::Decision, "KD1.Fixed",
                {[](void* raw, float) {
                     auto* s = static_cast<Kd1State*>(raw);
                     const uint64_t t = s->app->CurrentTick();
                     if (!s->triggerInCommit && !s->triggered && t == s->triggerAtTick) {
                         s->triggered = true;
                         (void)s->app->TriggerHitstop(s->hitstopSec, HitstopPolicy::Replace);
                     }
                 },
                 &m_s});
            if (!r) {
                return r;
            }
            return ctx.RegisterFixedStepCommit(
                {[](void* raw, uint64_t tick) {
                     auto* s = static_cast<Kd1State*>(raw);
                     s->digest = StepDigest(s->digest, tick);
                     if (tick > 0 && tick <= 128) {
                         s->stepDigests[tick - 1] = s->digest;
                     }
                     s->committedCount = tick;
                     if (s->triggerInCommit && !s->triggered && tick == s->triggerAtTick) {
                         s->triggered = true;
                         (void)s->app->TriggerHitstop(s->hitstopSec, HitstopPolicy::Replace);
                     }
                 },
                 &m_s});
        }

    private:
        Kd1State& m_s;
    };

    // 1A. Exact CORE-30 T4c counterexample: fixedDt=1/60s, total=1.2s at 30/60/120 FPS,
    //     FixedUpdate triggers 100ms hitstop at odd tick=15 (30 FPS frame 8, substep 1 of 2).
    const unsigned fpsList[3] = {30u, 60u, 120u};
    const uint64_t expectedTicks[3] = {65u, 66u, 66u};
    Kd1State states[3]{};
    double finalDroppedSec[3]{};

    for (unsigned fi = 0; fi < 3; ++fi) {
        const uint64_t baseAllocs = heap.ActiveCount();
        {
            pal::HeadlessHost host;
            pal::PlatformHostServices hs = host.Services();
            hs.memory = &heap;
            EngineConfig cfg{};
            cfg.fixedDeltaSeconds = 1.0 / 60.0;
            cfg.maxFrameDelta = 0.25;
            cfg.maxSubSteps = 4;
            cfg.headless = true;

            EngineApp app(cfg);
            states[fi].app = &app;
            REQUIRE(app.Inject(hs).IsOk(), "K-D1 T4c Inject");
            REQUIRE(app.AddPlugin(MakePlugin<Kd1Plugin>(heap, states[fi])).IsOk(), "K-D1 T4c AddPlugin");
            REQUIRE(app.Initialize().IsOk(), "K-D1 T4c Initialize");

            const uint64_t hotAllocsBefore = heap.TotalAllocationCount();
            const unsigned fps = fpsList[fi];
            const unsigned frames = (fps * 12u) / 10u; // exact 1.2s: 36, 72, 144 frames
            const double frameDt = 1.0 / static_cast<double>(fps);
            double uiSum = 0.0;
            bool observedTriggerFrame = false;

            for (unsigned f = 0; f < frames; ++f) {
                REQUIRE(app.Tick(frameDt).IsOk(), "K-D1 T4c Tick");
                const FrameReport& rep = app.LastFrameReport();
                const FrameTimeView ft = app.CurrentFrameTime();
                REQUIRE(CheckConservation(app, rep), "K-D1 T4c integer conservation holds on every frame");
                uiSum += static_cast<double>(ft.uiUnscaledDt);

                if (fps == 30u && f == 7u) {
                    // Frame 8 (0-based 7): substep 1/2 executes tick 15 & triggers 100ms hitstop.
                    // The unexecuted 2nd substep (1 * stepTicks = 2.4e12) MUST be accounted as dropped!
                    observedTriggerFrame = true;
                    REQUIRE(rep.committedSteps == 1u && rep.wasHitstop, "K-D1 30fps frame 8 commits 1 & halts");
                    REQUIRE(rep.substepDroppedTicks == app.FixedStepTicks(),
                            "K-D1 30fps frame 8 records exact 1 step in substepDroppedTicks");
                    REQUIRE(app.PendingBacklogTicks() == 0u, "K-D1 30fps frame 8 remainder == 0");
                    REQUIRE(fabs(app.DroppedBacklogSeconds() - (1.0 / 60.0)) < 1e-12,
                            "K-D1 30fps frame 8 DroppedBacklogSeconds == 1/60s");
                    REQUIRE(ft.hitstopActive && ft.visualDt == 0.0f, "K-D1 30fps frame 8 FrameTimeView frozen");
                }
            }

            if (fps == 30u) {
                REQUIRE(observedTriggerFrame, "K-D1 30fps trigger frame checked");
            }
            REQUIRE(heap.TotalAllocationCount() == hotAllocsBefore, "K-D1 T4c 0 hot-path heap allocations");
            REQUIRE(app.CurrentTick() == expectedTicks[fi] && states[fi].committedCount == expectedTicks[fi],
                    "K-D1 T4c exact committed tick count");
            REQUIRE(fabs(uiSum - 1.2) < 1e-4, "K-D1 T4c uiUnscaledDt sums to 1.2s across all refresh rates");
            finalDroppedSec[fi] = app.DroppedBacklogSeconds();
            app.Shutdown();
            REQUIRE(app.Stopped(), "K-D1 T4c Shutdown");
        }
        REQUIRE(heap.ActiveCount() == baseAllocs, "K-D1 T4c 0 leaks");
    }

    REQUIRE(fabs(finalDroppedSec[0] - (1.0 / 60.0)) < 1e-12, "K-D1 30fps total dropped == exact 1 step");
    REQUIRE(finalDroppedSec[1] == 0.0 && finalDroppedSec[2] == 0.0, "K-D1 60/120fps total dropped == 0");
    // Common prefix ticks 1..65 MUST be bit-exact across 30/60/120 FPS!
    for (uint64_t t = 0; t < 65u; ++t) {
        REQUIRE(states[0].stepDigests[t] == states[1].stepDigests[t] &&
                    states[1].stepDigests[t] == states[2].stepDigests[t],
                "K-D1 T4c common prefix digest bit-exact across 30/60/120 FPS");
    }

    // 1B. Combined clamp drop + mid-frame hitstop drop:
    //     h=10ms, L=95ms, maxSubSteps=4, dt=120ms -> clampDrop=25ms, 1 step committed (10ms),
    //     remaining 85ms => substepDrop=80ms, remainder=5ms, totalDropped=105ms, exact conservation!
    {
        const uint64_t baseAllocs = heap.ActiveCount();
        {
            pal::HeadlessHost host;
            pal::PlatformHostServices hs = host.Services();
            hs.memory = &heap;
            EngineConfig cfg{};
            cfg.fixedDeltaSeconds = 0.010;
            cfg.maxFrameDelta = 0.095;
            cfg.maxSubSteps = 4;
            cfg.headless = true;

            EngineApp app(cfg);
            Kd1State st{};
            st.app = &app;
            st.triggerAtTick = 1;
            st.hitstopSec = 0.040;
            REQUIRE(app.Inject(hs).IsOk(), "K-D1 1B Inject");
            REQUIRE(app.AddPlugin(MakePlugin<Kd1Plugin>(heap, st)).IsOk(), "K-D1 1B AddPlugin");
            REQUIRE(app.Initialize().IsOk(), "K-D1 1B Initialize");

            REQUIRE(app.Tick(0.120).IsOk(), "K-D1 1B Tick(120ms)");
            const FrameReport& rep = app.LastFrameReport();
            REQUIRE(rep.committedSteps == 1u && rep.wasHitstop, "K-D1 1B 1 step committed & hitstop halted");
            REQUIRE(rep.clampDroppedTicks == UINT64_C(3600000000000), "K-D1 1B clampDrop == 25ms");
            REQUIRE(rep.substepDroppedTicks == UINT64_C(11520000000000), "K-D1 1B substepDrop == 80ms");
            REQUIRE(app.PendingBacklogTicks() == UINT64_C(720000000000), "K-D1 1B remainder == 5ms");
            REQUIRE(fabs(app.DroppedBacklogSeconds() - 0.105) < 1e-12, "K-D1 1B totalDropped == 105ms");
            REQUIRE(CheckConservation(app, rep), "K-D1 1B combined clamp+hitstop conservation exact");
            app.Shutdown();
        }
        REQUIRE(heap.ActiveCount() == baseAllocs, "K-D1 1B 0 leaks");
    }

    // 1C. Mid-frame hitstop triggered inside onCommit (Wave 13 deferred commit path) during 3-step frame (30ms @ 10ms):
    //     commits 1 step, drops 20ms in substepDroppedTicks & DroppedBacklogSeconds, exact conservation!
    {
        const uint64_t baseAllocs = heap.ActiveCount();
        {
            pal::HeadlessHost host;
            pal::PlatformHostServices hs = host.Services();
            hs.memory = &heap;
            EngineConfig cfg{};
            cfg.fixedDeltaSeconds = 0.010;
            cfg.maxFrameDelta = 0.250;
            cfg.maxSubSteps = 4;
            cfg.headless = true;

            EngineApp app(cfg);
            Kd1State st{};
            st.app = &app;
            st.triggerAtTick = 1;
            st.hitstopSec = 0.050;
            st.triggerInCommit = true;
            REQUIRE(app.Inject(hs).IsOk(), "K-D1 1C Inject");
            REQUIRE(app.AddPlugin(MakePlugin<Kd1Plugin>(heap, st)).IsOk(), "K-D1 1C AddPlugin");
            REQUIRE(app.Initialize().IsOk(), "K-D1 1C Initialize");

            REQUIRE(app.Tick(0.030).IsOk(), "K-D1 1C Tick(30ms)");
            const FrameReport& rep = app.LastFrameReport();
            REQUIRE(rep.committedSteps == 1u && rep.wasHitstop, "K-D1 1C onCommit hitstop halts remaining 2 steps");
            REQUIRE(rep.substepDroppedTicks == 2u * app.FixedStepTicks(), "K-D1 1C substepDrop == 20ms");
            REQUIRE(fabs(app.DroppedBacklogSeconds() - 0.020) < 1e-12, "K-D1 1C DroppedBacklogSeconds == 20ms");
            REQUIRE(app.PendingBacklogTicks() == 0u, "K-D1 1C remainder == 0");
            REQUIRE(CheckConservation(app, rep), "K-D1 1C conservation exact");
            app.Shutdown();
        }
        REQUIRE(heap.ActiveCount() == baseAllocs, "K-D1 1C 0 leaks");
    }

    return true;
}

// ============================================================================
// Suite 2: CORE-07 Kernel — Atomic TimeScale / Hitstop rollback on step failure
// ============================================================================
bool TestCore07TimeScaleHitstopRollback(HeapAllocator& heap) {
    enum class FaultPoint : uint8_t {
        None = 0,
        First,
        FixedUpdate,
        PostUpdate,
        Seal,
        MidStepShutdown,
        Render,
    };

    struct RollbackHarness {
        EngineApp* app = nullptr;
        FaultPoint fault = FaultPoint::None;
        uint64_t faultAtTick = 0;
        bool mutateTime = false;
        bool mutateInFirst = false;
        bool clearInsteadOfTrigger = false;
        double targetScale = 0.5;
        double targetHitstop = 0.100;
        double targetMaxHitstop = 1.0;

        // Multi-step scenario: commit distinct scale on step 1, fail on step 2
        bool step1CommitScale = false;
        double step1Scale = 0.75;

        uint32_t commitCount = 0;
        uint32_t rollbackCount = 0;
        double rollbackObservedScale = -1.0;
        double rollbackObservedHitstop = -1.0;
        uint64_t rollbackObservedTriggers = 9999u;
        double rollbackObservedFrameScale = -1.0;
        bool rollbackObservedFrameHitstop = true;
    };

    class Core07Plugin final : public IPlugin {
    public:
        explicit Core07Plugin(RollbackHarness& h) noexcept : m_h(h) {}
        StringView Name() const override { return "Core07.TimeRollback"; }
        Result<void> Build(PluginContext& ctx) override {
            Result<void> r = ctx.RegisterStageSystem(
                Stage::First, "C07.First",
                {[](void* raw, float) {
                     auto* h = static_cast<RollbackHarness*>(raw);
                     const uint64_t t = h->app->CurrentTick();
                     if (h->mutateInFirst && h->mutateTime && (h->faultAtTick == 0 || t == h->faultAtTick)) {
                         (void)h->app->SetMaxHitstopSeconds(h->targetMaxHitstop);
                         (void)h->app->SetTimeScale(h->targetScale);
                         (void)h->app->TriggerHitstop(h->targetHitstop, HitstopPolicy::Replace);
                     }
                     if (h->fault == FaultPoint::First && t == h->faultAtTick) {
                         h->app->AbortFrame(Error{ErrorCode::IOError, "Core07", "first-fail", 11u});
                     }
                 },
                 &m_h});
            if (!r) {
                return r;
            }
            r = ctx.RegisterFixedSystem(
                FixedPhase::Decision, "C07.Fixed",
                {[](void* raw, float) {
                     auto* h = static_cast<RollbackHarness*>(raw);
                     const uint64_t t = h->app->CurrentTick();
                     if (h->step1CommitScale && t == 1u) {
                         (void)h->app->SetTimeScale(h->step1Scale);
                     } else if (!h->mutateInFirst && h->mutateTime && (h->faultAtTick == 0 || t == h->faultAtTick)) {
                         if (h->clearInsteadOfTrigger) {
                             (void)h->app->SetTimeScale(h->targetScale);
                             (void)h->app->SetMaxHitstopSeconds(h->targetMaxHitstop);
                             h->app->ClearHitstop();
                         } else {
                             (void)h->app->SetMaxHitstopSeconds(h->targetMaxHitstop);
                             (void)h->app->SetTimeScale(h->targetScale);
                             (void)h->app->TriggerHitstop(h->targetHitstop, HitstopPolicy::Replace);
                         }
                     }
                     if (h->fault == FaultPoint::FixedUpdate && t == h->faultAtTick) {
                         h->app->AbortFrame(Error{ErrorCode::InternalError, "Core07", "fixed-fail", 22u});
                     }
                 },
                 &m_h});
            if (!r) {
                return r;
            }
            r = ctx.RegisterStageSystem(
                Stage::PostUpdate, "C07.Post",
                {[](void* raw, float) {
                     auto* h = static_cast<RollbackHarness*>(raw);
                     const uint64_t t = h->app->CurrentTick();
                     if (t == h->faultAtTick) {
                         if (h->fault == FaultPoint::PostUpdate) {
                             h->app->AbortFrame(Error{ErrorCode::InternalError, "Core07", "post-fail", 33u});
                         } else if (h->fault == FaultPoint::MidStepShutdown) {
                             h->app->Shutdown();
                         }
                     }
                 },
                 &m_h});
            if (!r) {
                return r;
            }
            r = ctx.RegisterStageSystem(
                Stage::Render, "C07.Render",
                {[](void* raw, float) {
                     auto* h = static_cast<RollbackHarness*>(raw);
                     if (h->fault == FaultPoint::Render) {
                         h->app->AbortFrame(Error{ErrorCode::DeviceLost, "Core07", "render-fail", 88u});
                     }
                 },
                 &m_h});
            if (!r) {
                return r;
            }
            return ctx.RegisterFixedStepCommit(
                {[](void* raw, uint64_t) { ++static_cast<RollbackHarness*>(raw)->commitCount; }, &m_h},
                {[](void* raw, uint64_t, Stage, Error) {
                     auto* h = static_cast<RollbackHarness*>(raw);
                     ++h->rollbackCount;
                     h->rollbackObservedScale = h->app->TimeScale();
                     h->rollbackObservedHitstop = h->app->HitstopRemainingSeconds();
                     h->rollbackObservedTriggers = h->app->TimeScaleController().HitstopTriggerCount();
                     const FrameTimeView ft = h->app->CurrentFrameTime();
                     h->rollbackObservedFrameScale = ft.timeScale;
                     h->rollbackObservedFrameHitstop = ft.hitstopActive;
                 },
                 &m_h},
                {[](void* raw, uint64_t attemptTick) -> Result<void> {
                     auto* h = static_cast<RollbackHarness*>(raw);
                     if (h->fault == FaultPoint::Seal && attemptTick == h->faultAtTick) {
                         return Error{ErrorCode::VersionMismatch, "Core07", "seal-fail", 55u};
                     }
                     return {};
                 },
                 &m_h});
        }

    private:
        RollbackHarness& m_h;
    };

    // 2A. Default initial state (1.0, 0.0s, max=5.0s, triggers=0) across ALL step failure points:
    //     First, FixedUpdate, PostUpdate, Seal, and MidStepShutdown.
    const FaultPoint faultPoints[5] = {
        FaultPoint::First,
        FaultPoint::FixedUpdate,
        FaultPoint::PostUpdate,
        FaultPoint::Seal,
        FaultPoint::MidStepShutdown,
    };
    for (unsigned fi = 0; fi < 5; ++fi) {
        const uint64_t baseAllocs = heap.ActiveCount();
        {
            pal::HeadlessHost host;
            pal::PlatformHostServices hs = host.Services();
            hs.memory = &heap;
            EngineApp app(EngineConfig{.fixedDeltaSeconds = 1.0 / 60.0, .maxFrameDelta = 0.25, .maxSubSteps = 4});
            RollbackHarness h{};
            h.app = &app;
            h.fault = faultPoints[fi];
            h.faultAtTick = 1u;
            h.mutateTime = true;
            h.mutateInFirst = (faultPoints[fi] == FaultPoint::First);

            REQUIRE(app.Inject(hs).IsOk(), "CORE-07 2A Inject");
            REQUIRE(app.AddPlugin(MakePlugin<Core07Plugin>(heap, h)).IsOk(), "CORE-07 2A AddPlugin");
            REQUIRE(app.Initialize().IsOk(), "CORE-07 2A Initialize");

            const uint64_t hotAllocs = heap.TotalAllocationCount();
            const Result<void> failRes = app.StepFixedTicks(1u);
            REQUIRE(failRes.IsErr(), "CORE-07 2A failing step returns Err");
            REQUIRE(heap.TotalAllocationCount() == hotAllocs, "CORE-07 2A rollback performs 0 heap allocations");
            REQUIRE(app.CurrentTick() == 0u && app.CommittedTick() == 0u, "CORE-07 2A tick rolled back");
            REQUIRE(h.commitCount == 0u && h.rollbackCount == 1u, "CORE-07 2A onRollback called once");
            REQUIRE(app.TimeScale() == 1.0 && !app.IsHitstopActive() && app.HitstopRemainingTicks() == 0u &&
                        app.TimeScaleController().HitstopTriggerCount() == 0u &&
                        fabs(app.TimeScaleController().MaxHitstopSeconds() - 5.0) < 1e-12,
                    "CORE-07 2A TimeScale/Hitstop/MaxHitstop/Triggers fully rolled back");
            REQUIRE(h.rollbackObservedScale == 1.0 && h.rollbackObservedHitstop == 0.0 &&
                        h.rollbackObservedTriggers == 0u && h.rollbackObservedFrameScale == 1.0 &&
                        !h.rollbackObservedFrameHitstop,
                    "CORE-07 2A onRollback hook already observed rolled-back time state");
            REQUIRE(app.CurrentFrameTime().timeScale == 1.0 && !app.CurrentFrameTime().hitstopActive,
                    "CORE-07 2A CurrentFrameTime reflects rolled-back state");

            if (faultPoints[fi] != FaultPoint::MidStepShutdown) {
                // Idle next valid step runs with pre-failure (1.0, 0.0s), zero residual slow-mo or hitstop.
                h.fault = FaultPoint::None;
                h.faultAtTick = 0u;
                h.mutateTime = false;
                REQUIRE(app.StepFixedTicks(1u).IsOk(), "CORE-07 2A idle next step succeeds");
                REQUIRE(app.CurrentTick() == 1u && app.TimeScale() == 1.0 && !app.IsHitstopActive() &&
                            app.TimeScaleController().HitstopTriggerCount() == 0u,
                        "CORE-07 2A idle next step sees zero residual time mutation");

                // Next valid step with mutation applies cleanly ONCE and refreshes FrameTimeView.hitstopActive.
                h.mutateTime = true;
                h.mutateInFirst = false;
                REQUIRE(app.StepFixedTicks(1u).IsOk(), "CORE-07 2A valid mutating step succeeds");
                REQUIRE(app.CurrentTick() == 2u && app.TimeScale() == 0.5 && app.IsHitstopActive() &&
                            fabs(app.HitstopRemainingSeconds() - 0.100) < 1e-9 &&
                            app.TimeScaleController().HitstopTriggerCount() == 1u &&
                            app.CurrentFrameTime().timeScale == 0.5 && app.CurrentFrameTime().hitstopActive,
                        "CORE-07 2A valid mutating step applies once and updates FrameTimeView");
            }
            app.Shutdown();
            REQUIRE(app.Stopped(), "CORE-07 2A Shutdown");
        }
        REQUIRE(heap.ActiveCount() == baseAllocs, "CORE-07 2A 0 leaks");
    }

    // 2B. Non-default initial state (0.75, 0.040s, triggers=1) — exact CORE-07 K4a counterexample,
    //     testing BOTH overwrite-failure (PostUpdate) AND ClearHitstop+SetMaxHitstop failure (FixedUpdate).
    {
        const uint64_t baseAllocs = heap.ActiveCount();
        {
            pal::HeadlessHost host;
            pal::PlatformHostServices hs = host.Services();
            hs.memory = &heap;
            EngineApp app(EngineConfig{.fixedDeltaSeconds = 1.0 / 60.0, .maxFrameDelta = 0.25, .maxSubSteps = 4});
            RollbackHarness h{};
            h.app = &app;
            REQUIRE(app.Inject(hs).IsOk(), "CORE-07 2B Inject");
            REQUIRE(app.AddPlugin(MakePlugin<Core07Plugin>(heap, h)).IsOk(), "CORE-07 2B AddPlugin");
            REQUIRE(app.Initialize().IsOk(), "CORE-07 2B Initialize");

            REQUIRE(app.SetTimeScale(0.75).IsOk() && app.TriggerHitstop(0.040).IsOk(), "CORE-07 2B seed non-default");
            const uint64_t triggersBefore = app.TimeScaleController().HitstopTriggerCount();
            REQUIRE(triggersBefore == 1u, "CORE-07 2B initial trigger count == 1");

            // Failure 1: direct FixedUpdate SetTimeScale(0.5) + TriggerHitstop(0.100), PostUpdate AbortFrame
            h.fault = FaultPoint::PostUpdate;
            h.faultAtTick = 1u;
            h.mutateTime = true;
            h.clearInsteadOfTrigger = false;
            REQUIRE(app.StepFixedTicks(1u).IsErr(), "CORE-07 2B K4a PostUpdate fail");
            REQUIRE(app.CurrentTick() == 0u && app.CommittedTick() == 0u, "CORE-07 2B K4a tick == 0");
            REQUIRE(fabs(app.TimeScale() - 0.75) < 1e-12 && app.IsHitstopActive() &&
                        fabs(app.HitstopRemainingSeconds() - 0.040) < 1e-9 &&
                        app.TimeScaleController().HitstopTriggerCount() == triggersBefore &&
                        fabs(app.TimeScaleController().MaxHitstopSeconds() - 5.0) < 1e-12,
                    "CORE-07 2B K4a preserves non-default (0.75, 0.040s, max=5.0, triggers=1)");
            REQUIRE(fabs(h.rollbackObservedScale - 0.75) < 1e-12 && fabs(h.rollbackObservedHitstop - 0.040) < 1e-9 &&
                        h.rollbackObservedTriggers == triggersBefore && h.rollbackObservedFrameHitstop,
                    "CORE-07 2B K4a onRollback observes non-default restored state");

            // Failure 2: FixedUpdate calls ClearHitstop() + SetMaxHitstopSeconds(0.01) + SetTimeScale(2.0), then fails
            h.fault = FaultPoint::FixedUpdate;
            h.faultAtTick = 1u;
            h.clearInsteadOfTrigger = true;
            h.targetScale = 2.0;
            h.targetMaxHitstop = 0.01;
            REQUIRE(app.StepFixedTicks(1u).IsErr(), "CORE-07 2B ClearHitstop FixedUpdate fail");
            REQUIRE(fabs(app.TimeScale() - 0.75) < 1e-12 && app.IsHitstopActive() &&
                        fabs(app.HitstopRemainingSeconds() - 0.040) < 1e-9 &&
                        fabs(app.TimeScaleController().MaxHitstopSeconds() - 5.0) < 1e-12 &&
                        app.TimeScaleController().HitstopTriggerCount() == triggersBefore,
                    "CORE-07 2B ClearHitstop/SetMaxHitstop rolled back cleanly");

            // Retry with fault cleared applies (0.5, 0.100s) EXACTLY ONCE
            h.fault = FaultPoint::None;
            h.faultAtTick = 0u;
            h.clearInsteadOfTrigger = false;
            h.targetScale = 0.5;
            h.targetHitstop = 0.100;
            h.targetMaxHitstop = 5.0;
            REQUIRE(app.StepFixedTicks(1u).IsOk(), "CORE-07 2B retry succeeds");
            REQUIRE(app.CurrentTick() == 1u && fabs(app.TimeScale() - 0.5) < 1e-12 && app.IsHitstopActive() &&
                        fabs(app.HitstopRemainingSeconds() - 0.100) < 1e-9 &&
                        app.TimeScaleController().HitstopTriggerCount() == triggersBefore + 1u,
                    "CORE-07 2B retry applies (0.5, 0.100s) exactly once");
            app.Shutdown();
        }
        REQUIRE(heap.ActiveCount() == baseAllocs, "CORE-07 2B 0 leaks");
    }

    // 2C. Realtime Tick(1/60) failure + unblocked next valid step (NOT frozen by leaked hitstop!)
    {
        const uint64_t baseAllocs = heap.ActiveCount();
        {
            pal::HeadlessHost host;
            pal::PlatformHostServices hs = host.Services();
            hs.memory = &heap;
            EngineApp app(EngineConfig{.fixedDeltaSeconds = 1.0 / 60.0, .maxFrameDelta = 0.25, .maxSubSteps = 4});
            RollbackHarness h{};
            h.app = &app;
            h.fault = FaultPoint::PostUpdate;
            h.faultAtTick = 1u;
            h.mutateTime = true;
            REQUIRE(app.Inject(hs).IsOk(), "CORE-07 2C Inject");
            REQUIRE(app.AddPlugin(MakePlugin<Core07Plugin>(heap, h)).IsOk(), "CORE-07 2C AddPlugin");
            REQUIRE(app.Initialize().IsOk(), "CORE-07 2C Initialize");

            const Result<void> failTick = app.Tick(1.0 / 60.0);
            REQUIRE(failTick.IsErr(), "CORE-07 2C realtime Tick fails at PostUpdate");
            REQUIRE(app.CurrentTick() == 0u && app.LastFrameReport().committedSteps == 0u &&
                        !app.LastFrameReport().wasHitstop && app.TimeScale() == 1.0 && !app.IsHitstopActive() &&
                        app.PendingBacklogTicks() == app.FixedStepTicks() && app.DroppedBacklogSeconds() == 0.0,
                    "CORE-07 2C realtime rollback leaves 0 hitstop, 1.0 scale, 1 pending step");
            REQUIRE(CheckConservation(app, app.LastFrameReport()), "CORE-07 2C conservation on realtime fail");

            // Next valid Tick(0.0) MUST drain pending step cleanly (NOT frozen at 0 steps by leaked hitstop!)
            h.fault = FaultPoint::None;
            h.faultAtTick = 0u;
            h.mutateTime = false;
            REQUIRE(app.Tick(0.0).IsOk(), "CORE-07 2C recovery Tick(0.0) succeeds");
            REQUIRE(app.CurrentTick() == 1u && app.LastFrameReport().committedSteps == 1u &&
                        !app.LastFrameReport().wasHitstop && app.PendingBacklogTicks() == 0u &&
                        app.TimeScale() == 1.0 && !app.IsHitstopActive(),
                    "CORE-07 2C next valid step executes with pre-failure time state (not frozen)");

            // Next valid realtime Tick(1/60) with mutation commits (0.5, 0.100s) and drains cleanly over 2x50ms
            h.mutateTime = true;
            REQUIRE(app.Tick(1.0 / 60.0).IsOk(), "CORE-07 2C valid mutating Tick(1/60)");
            REQUIRE(app.CurrentTick() == 2u && app.TimeScale() == 0.5 && app.IsHitstopActive() &&
                        app.TimeScaleController().HitstopTriggerCount() == 1u,
                    "CORE-07 2C valid mutating Tick applies (0.5, 0.100s) once");
            h.mutateTime = false;
            REQUIRE(app.Tick(0.050).IsOk() && app.CurrentTick() == 2u && app.IsHitstopActive() &&
                        app.CurrentFrameTime().visualDt == 0.0f &&
                        fabs(app.CurrentFrameTime().uiUnscaledDt - 0.050f) < 1e-6f,
                    "CORE-07 2C hitstop frame 1 freezes visualDt while uiUnscaledDt advances");
            REQUIRE(app.Tick(0.050).IsOk() && app.CurrentTick() == 2u && !app.IsHitstopActive() &&
                        app.CurrentFrameTime().visualDt == 0.0f &&
                        fabs(app.CurrentFrameTime().uiUnscaledDt - 0.050f) < 1e-6f,
                    "CORE-07 2C hitstop expiry frame has zero catch-up burst");
            REQUIRE(app.Tick(1.0 / 60.0).IsOk() && app.CurrentTick() == 2u &&
                        fabs(app.InterpolationAlpha() - 0.5f) < 1e-5f,
                    "CORE-07 2C post-hitstop resumes at 0.5x slow-mo (0.5 step)");
            REQUIRE(app.Tick(1.0 / 60.0).IsOk() && app.CurrentTick() == 3u && app.InterpolationAlpha() == 0.0f,
                    "CORE-07 2C post-hitstop 2nd frame completes 1 step at 0.5x");
            app.Shutdown();
        }
        REQUIRE(heap.ActiveCount() == baseAllocs, "CORE-07 2C 0 leaks");
    }

    // 2D. Multi-step realtime Tick(0.030) at 10ms fixed:
    //     Step 1 commits SetTimeScale(0.75); Step 2 mutates (0.5, 0.100s) and fails in PostUpdate.
    //     Step 1's committed 0.75 MUST be preserved while Step 2's (0.5, 0.100s) rolls back!
    {
        const uint64_t baseAllocs = heap.ActiveCount();
        {
            pal::HeadlessHost host;
            pal::PlatformHostServices hs = host.Services();
            hs.memory = &heap;
            EngineApp app(EngineConfig{.fixedDeltaSeconds = 0.010, .maxFrameDelta = 0.250, .maxSubSteps = 4});
            RollbackHarness h{};
            h.app = &app;
            h.step1CommitScale = true;
            h.step1Scale = 0.75;
            h.fault = FaultPoint::PostUpdate;
            h.faultAtTick = 2u;
            h.mutateTime = true;
            REQUIRE(app.Inject(hs).IsOk(), "CORE-07 2D Inject");
            REQUIRE(app.AddPlugin(MakePlugin<Core07Plugin>(heap, h)).IsOk(), "CORE-07 2D AddPlugin");
            REQUIRE(app.Initialize().IsOk(), "CORE-07 2D Initialize");

            REQUIRE(app.Tick(0.030).IsErr(), "CORE-07 2D step 2 fails");
            REQUIRE(app.CurrentTick() == 1u && app.LastFrameReport().committedSteps == 1u &&
                        app.PendingBacklogTicks() == 2u * app.FixedStepTicks(),
                    "CORE-07 2D step 1 committed and 20ms backlog retained");
            REQUIRE(fabs(app.TimeScale() - 0.75) < 1e-12 && !app.IsHitstopActive() &&
                        app.TimeScaleController().HitstopTriggerCount() == 0u,
                    "CORE-07 2D step 1 committed 0.75 preserved; step 2 (0.5, 0.100s) rolled back");
            REQUIRE(CheckConservation(app, app.LastFrameReport()), "CORE-07 2D conservation holds");

            h.fault = FaultPoint::None;
            h.faultAtTick = 0u;
            h.mutateTime = false;
            h.step1CommitScale = false;
            REQUIRE(app.Tick(0.0).IsOk(), "CORE-07 2D drain remaining 20ms");
            REQUIRE(app.CurrentTick() == 3u && app.PendingBacklogTicks() == 0u &&
                        fabs(app.TimeScale() - 0.75) < 1e-12 && !app.IsHitstopActive(),
                    "CORE-07 2D remaining steps complete cleanly with committed 0.75 scale");
            app.Shutdown();
        }
        REQUIRE(heap.ActiveCount() == baseAllocs, "CORE-07 2D 0 leaks");
    }

    // 2E. Stage::Render failure AFTER fixed step commits (0.5, 0.100s) MUST preserve committed time state!
    {
        const uint64_t baseAllocs = heap.ActiveCount();
        {
            pal::HeadlessHost host;
            pal::PlatformHostServices hs = host.Services();
            hs.memory = &heap;
            EngineApp app(EngineConfig{.fixedDeltaSeconds = 0.010, .maxFrameDelta = 0.250, .maxSubSteps = 4});
            RollbackHarness h{};
            h.app = &app;
            h.fault = FaultPoint::Render;
            h.mutateTime = true;
            REQUIRE(app.Inject(hs).IsOk(), "CORE-07 2E Inject");
            REQUIRE(app.AddPlugin(MakePlugin<Core07Plugin>(heap, h)).IsOk(), "CORE-07 2E AddPlugin");
            REQUIRE(app.Initialize().IsOk(), "CORE-07 2E Initialize");

            const Result<void> renderFail = app.StepFixedTicks(1u);
            REQUIRE(renderFail.IsErr() && renderFail.Code() == ErrorCode::DeviceLost, "CORE-07 2E Render fails");
            REQUIRE(app.CurrentTick() == 1u && app.CommittedTick() == 1u && h.commitCount == 1u &&
                        h.rollbackCount == 0u && fabs(app.TimeScale() - 0.5) < 1e-12 && app.IsHitstopActive() &&
                        fabs(app.HitstopRemainingSeconds() - 0.100) < 1e-9 &&
                        app.TimeScaleController().HitstopTriggerCount() == 1u,
                    "CORE-07 2E Render failure preserves committed fixed-step time state");
            app.Shutdown();
        }
        REQUIRE(heap.ActiveCount() == baseAllocs, "CORE-07 2E 0 leaks");
    }

    return true;
}

// ============================================================================
// Suite 3: CORE-30 Multi-Refresh-Rate Deterministic Replay (30 / 60 / 120 FPS)
// ============================================================================
bool TestCore30MultiRefreshReplay(HeapAllocator& heap) {
    struct ReplayState {
        uint64_t digest = UINT64_C(0x13579BDF2468ACE0);
        uint64_t stepDigests[128]{};
        uint64_t committed = 0;
    };

    class ReplayPlugin final : public IPlugin {
    public:
        explicit ReplayPlugin(ReplayState& s) noexcept : m_s(s) {}
        StringView Name() const override { return "Core30.Replay"; }
        Result<void> Build(PluginContext& ctx) override {
            return ctx.RegisterFixedStepCommit(
                {[](void* raw, uint64_t tick) {
                     auto* s = static_cast<ReplayState*>(raw);
                     s->digest = StepDigest(s->digest, tick);
                     if (tick > 0 && tick <= 128) {
                         s->stepDigests[tick - 1] = s->digest;
                     }
                     s->committed = tick;
                 },
                 &m_s});
        }

    private:
        ReplayState& m_s;
    };

    enum class Scenario : uint8_t {
        T1_Normal = 0,
        T2a_SlowMo,
        T3b_PauseReset,
        T4a_AlignedHitstop,
        T5a_SubstepCap,
        T5b_ClampAndSubstep,
        T6b_CombinedAligned,
    };

    const Scenario scenarios[7] = {
        Scenario::T1_Normal,         Scenario::T2a_SlowMo,  Scenario::T3b_PauseReset,
        Scenario::T4a_AlignedHitstop, Scenario::T5a_SubstepCap, Scenario::T5b_ClampAndSubstep,
        Scenario::T6b_CombinedAligned,
    };
    const uint64_t expectedTicks[7] = {60u, 30u, 60u, 66u, 46u, 46u, 40u};
    const unsigned fpsList[3] = {30u, 60u, 120u};

    for (unsigned si = 0; si < 7; ++si) {
        const Scenario sc = scenarios[si];
        ReplayState out[3]{};
        double droppedOut[3]{};
        double uiOut[3]{};
        double visOut[3]{};

        for (unsigned fi = 0; fi < 3; ++fi) {
            const uint64_t baseAllocs = heap.ActiveCount();
            {
                pal::HeadlessHost host;
                pal::PlatformHostServices hs = host.Services();
                hs.memory = &heap;
                EngineConfig cfg{};
                cfg.fixedDeltaSeconds = 1.0 / 60.0;
                cfg.maxFrameDelta = 0.25;
                cfg.maxSubSteps = 4;
                cfg.headless = true;

                EngineApp app(cfg);
                REQUIRE(app.Inject(hs).IsOk(), "CORE-30 replay Inject");
                REQUIRE(app.AddPlugin(MakePlugin<ReplayPlugin>(heap, out[fi])).IsOk(), "CORE-30 replay AddPlugin");
                REQUIRE(app.Initialize().IsOk(), "CORE-30 replay Initialize");

                const unsigned fps = fpsList[fi];
                const double frameDt = 1.0 / static_cast<double>(fps);
                auto runFrames = [&](unsigned count, double dt) -> bool {
                    for (unsigned i = 0; i < count; ++i) {
                        REQUIRE(app.Tick(dt).IsOk(), "CORE-30 replay Tick");
                        const FrameReport& rep = app.LastFrameReport();
                        if (app.TimeScale() == 1.0 && rep.appliedTimeScale == 1.0) {
                            REQUIRE(CheckConservation(app, rep), "CORE-30 replay conservation");
                        }
                        const FrameTimeView ft = app.CurrentFrameTime();
                        uiOut[fi] += static_cast<double>(ft.uiUnscaledDt);
                        visOut[fi] += static_cast<double>(ft.visualDt);
                    }
                    return true;
                };

                switch (sc) {
                    case Scenario::T1_Normal:
                        if (!runFrames(fps, frameDt)) return false;
                        break;
                    case Scenario::T2a_SlowMo:
                        REQUIRE(app.SetTimeScale(0.5).IsOk(), "T2a SetTimeScale(0.5)");
                        if (!runFrames(fps, frameDt)) return false;
                        break;
                    case Scenario::T3b_PauseReset:
                        if (!runFrames(fps / 2u, frameDt)) return false;
                        host.NotifyPause(true);
                        if (!runFrames((fps * 2u) / 10u, frameDt)) return false;
                        host.NotifyPause(false);
                        if (!runFrames(1u, 0.0)) return false; // explicit baseline reset
                        if (!runFrames(fps / 2u, frameDt)) return false;
                        break;
                    case Scenario::T4a_AlignedHitstop:
                        if (!runFrames(fps / 2u, frameDt)) return false;
                        REQUIRE(app.TriggerHitstop(0.100, HitstopPolicy::Replace).IsOk(), "T4a TriggerHitstop");
                        if (!runFrames((fps * 7u) / 10u, frameDt)) return false;
                        break;
                    case Scenario::T5a_SubstepCap:
                        if (!runFrames((fps * 2u) / 10u, frameDt)) return false;
                        if (!runFrames(1u, 0.120)) return false;
                        if (!runFrames(fps / 2u, frameDt)) return false;
                        break;
                    case Scenario::T5b_ClampAndSubstep:
                        if (!runFrames((fps * 2u) / 10u, frameDt)) return false;
                        if (!runFrames(1u, 0.500)) return false;
                        if (!runFrames(fps / 2u, frameDt)) return false;
                        break;
                    case Scenario::T6b_CombinedAligned:
                        if (!runFrames((fps * 2u) / 10u, frameDt)) return false; // 0.2s @ 1.0x -> 12
                        REQUIRE(app.SetTimeScale(0.5).IsOk(), "T6b 0.5x");
                        if (!runFrames((fps * 2u) / 10u, frameDt)) return false; // 0.2s @ 0.5x -> +6 (18)
                        REQUIRE(app.TriggerHitstop(0.100, HitstopPolicy::Replace).IsOk(), "T6b hitstop");
                        if (!runFrames((fps * 1u) / 10u, frameDt)) return false; // 0.1s frozen -> +0 (18)
                        REQUIRE(app.SetTimeScale(1.0).IsOk(), "T6b 1.0x");
                        host.NotifyPause(true);
                        if (!runFrames((fps * 2u) / 10u, frameDt)) return false; // 0.2s paused -> +0 (18)
                        host.NotifyPause(false);
                        if (!runFrames(1u, 0.0)) return false;
                        if (!runFrames(1u, 0.120)) return false; // 120ms -> +4 (22), drop 50ms, rem 3.333ms
                        if (!runFrames((fps * 3u) / 10u, frameDt)) return false; // 0.3s -> +18 (40)
                        break;
                }

                droppedOut[fi] = app.DroppedBacklogSeconds();
                app.Shutdown();
                REQUIRE(app.Stopped(), "CORE-30 replay Shutdown");
            }
            REQUIRE(heap.ActiveCount() == baseAllocs, "CORE-30 replay 0 leaks");
        }

        // Verify bit-exact match across 30/60/120 FPS for every scenario!
        REQUIRE(out[0].committed == expectedTicks[si], "CORE-30 expected ticks match");
        REQUIRE(out[0].committed == out[1].committed && out[1].committed == out[2].committed,
                "CORE-30 30/60/120 FPS identical total committed ticks");
        REQUIRE(out[0].digest == out[1].digest && out[1].digest == out[2].digest,
                "CORE-30 30/60/120 FPS bit-exact final digest");
        REQUIRE(fabs(droppedOut[0] - droppedOut[1]) < 1e-12 && fabs(droppedOut[1] - droppedOut[2]) < 1e-12,
                "CORE-30 30/60/120 FPS identical dropped time");
        REQUIRE(fabs(uiOut[0] - uiOut[1]) < 1e-4 && fabs(uiOut[1] - uiOut[2]) < 1e-4,
                "CORE-30 30/60/120 FPS identical uiUnscaledDt sum");
        REQUIRE(fabs(visOut[0] - visOut[1]) < 1e-4 && fabs(visOut[1] - visOut[2]) < 1e-4,
                "CORE-30 30/60/120 FPS identical visualDt sum");
        for (uint64_t t = 0; t < out[0].committed && t < 128u; ++t) {
            REQUIRE(out[0].stepDigests[t] == out[1].stepDigests[t] &&
                        out[1].stepDigests[t] == out[2].stepDigests[t],
                    "CORE-30 30/60/120 FPS zero per-tick digest divergence");
        }
    }

    return true;
}

} // namespace

int main() {
    HeapAllocator heap;
    if (!TestKd1MidFrameHitstopAccounting(heap)) {
        fprintf(stderr, "FAIL: TestKd1MidFrameHitstopAccounting\n");
        return 1;
    }
    if (!TestCore07TimeScaleHitstopRollback(heap)) {
        fprintf(stderr, "FAIL: TestCore07TimeScaleHitstopRollback\n");
        return 1;
    }
    if (!TestCore30MultiRefreshReplay(heap)) {
        fprintf(stderr, "FAIL: TestCore30MultiRefreshReplay\n");
        return 1;
    }
    if (heap.ActiveCount() != 0u || heap.ActiveBytes() != 0u || heap.InvalidDeallocationCount() != 0u) {
        fprintf(stderr, "FAIL: memory leak active=%llu bytes=%llu invalid=%llu\n",
                static_cast<unsigned long long>(heap.ActiveCount()),
                static_cast<unsigned long long>(heap.ActiveBytes()),
                static_cast<unsigned long long>(heap.InvalidDeallocationCount()));
        return 1;
    }
    printf("PASS CORE07_CORE30_KERNEL checks=%llu failures=%llu leaks=0\n",
           static_cast<unsigned long long>(g_checks), static_cast<unsigned long long>(g_failures));
    return 0;
}

#include <limits>
#include <math.h>
#include <stdint.h>
#include <stdio.h>

#include <foundation.hpp>
#include "tween.hpp"

namespace {

using namespace nova;
using namespace nova::tween;

int g_failures = 0;

void CheckCond(bool cond, const char* expr, int line) noexcept {
    if (!cond) {
        printf("[FAIL] line %d: %s\n", line, expr);
        ++g_failures;
    }
}

void CheckNear(double actual, double expected, double eps, const char* expr, int line) noexcept {
    const double diff = fabs(actual - expected);
    if (!isfinite(actual) || diff > eps) {
        printf("[FAIL] line %d: %s (actual=%.12f expected=%.12f diff=%.12f eps=%.12f)\n",
               line, expr, actual, expected, diff, eps);
        ++g_failures;
    }
}

#define CHECK(expr) CheckCond((expr), #expr, __LINE__)
#define CHECK_NEAR(a, e, eps) CheckNear((a), (e), (eps), #a " ~= " #e, __LINE__)

// Allocation-counting wrapper around HeapAllocator to prove 0 heap allocations in hot loop & 0 leaks.
class CountingAllocator {
public:
    CountingAllocator() noexcept : m_innerCtx(m_heap.Context()), m_instanceId(NextAllocatorInstanceId()) {}

    [[nodiscard]] AllocatorContext Context() noexcept {
        return AllocatorContext{this, &AllocThunk, &DeallocThunk, m_instanceId};
    }

    [[nodiscard]] uint64_t AllocCalls() const noexcept { return m_allocCalls; }
    [[nodiscard]] uint64_t DeallocCalls() const noexcept { return m_deallocCalls; }
    [[nodiscard]] size_t ActiveCount() const noexcept { return m_heap.ActiveCount(); }
    [[nodiscard]] size_t ActiveBytes() const noexcept { return m_heap.ActiveBytes(); }

private:
    static void* AllocThunk(void* state, size_t sizeBytes, size_t alignment) noexcept {
        auto* self = static_cast<CountingAllocator*>(state);
        ++self->m_allocCalls;
        return self->m_innerCtx.AllocateRaw(sizeBytes, alignment);
    }

    static bool DeallocThunk(void* state, void* ptr, size_t sizeBytes, size_t alignment) noexcept {
        auto* self = static_cast<CountingAllocator*>(state);
        ++self->m_deallocCalls;
        return self->m_innerCtx.DeallocateRaw(ptr, sizeBytes, alignment);
    }

    HeapAllocator m_heap;
    AllocatorContext m_innerCtx{};
    uint64_t m_instanceId = 0;
    uint64_t m_allocCalls = 0;
    uint64_t m_deallocCalls = 0;
};

struct MockPropertySlot {
    uint64_t entityRaw = 0;
    uint64_t componentKey = 0;
    uint32_t fieldId = 0;
    uint32_t layoutGen = 1;
    uint64_t activeLeaseGen = 1;
    PropertyValue absoluteBase{};
    PropertyValue composedValue{};
    uint64_t writeCount = 0;
};

class MockPropertyBridge final : public IPropertyBridge {
public:
    explicit MockPropertyBridge(AllocatorContext alloc) noexcept : m_slots(alloc) {}

    [[nodiscard]] bool Reserve(size_t cap) noexcept { return m_slots.Reserve(cap); }

    [[nodiscard]] PropertyBindingKey RegisterProperty(uint64_t entityRaw, uint64_t compKey, uint32_t fieldId,
                                                      PropertyValueType type, uint8_t mask, PropertyValue initial,
                                                      uint16_t flags = 0, uint32_t layoutGen = 1,
                                                      uint64_t leaseGen = 1) noexcept {
        MockPropertySlot slot{};
        slot.entityRaw = entityRaw;
        slot.componentKey = compKey;
        slot.fieldId = fieldId;
        slot.layoutGen = layoutGen;
        slot.activeLeaseGen = leaseGen;
        slot.absoluteBase = initial;
        slot.composedValue = initial;
        (void)m_slots.TryPushBack(slot);

        PropertyBindingKey key{};
        key.target = TargetKey{entityRaw, compKey, leaseGen};
        key.fieldId = fieldId;
        key.layoutGeneration = layoutGen;
        key.channelMask = mask;
        key.valueType = type;
        key.flags = flags;
        return key;
    }

    MockPropertySlot* FindSlot(uint64_t entityRaw, uint64_t compKey, uint32_t fieldId) noexcept {
        for (size_t i = 0; i < m_slots.Size(); ++i) {
            if (m_slots[i].entityRaw == entityRaw && m_slots[i].componentKey == compKey &&
                m_slots[i].fieldId == fieldId) {
                return &m_slots[i];
            }
        }
        return nullptr;
    }

    const MockPropertySlot* FindSlot(uint64_t entityRaw, uint64_t compKey, uint32_t fieldId) const noexcept {
        for (size_t i = 0; i < m_slots.Size(); ++i) {
            if (m_slots[i].entityRaw == entityRaw && m_slots[i].componentKey == compKey &&
                m_slots[i].fieldId == fieldId) {
                return &m_slots[i];
            }
        }
        return nullptr;
    }

    [[nodiscard]] ErrorCode ValidateTarget(const PropertyBindingKey& binding) const noexcept override {
        const MockPropertySlot* s =
            FindSlot(binding.target.entityHandleRaw, binding.target.componentStableKey, binding.fieldId);
        if (s == nullptr || s->activeLeaseGen != binding.target.leaseGeneration) {
            return ErrorCode::StaleLease;
        }
        if (s->layoutGen != binding.layoutGeneration) {
            return ErrorCode::VersionMismatch;
        }
        return ErrorCode::Ok;
    }

    [[nodiscard]] ErrorCode ReadAbsolute(const PropertyBindingKey& binding,
                                         PropertyValue& outValue) const noexcept override {
        const MockPropertySlot* s =
            FindSlot(binding.target.entityHandleRaw, binding.target.componentStableKey, binding.fieldId);
        if (s == nullptr || s->activeLeaseGen != binding.target.leaseGeneration) {
            return ErrorCode::StaleLease;
        }
        if (s->layoutGen != binding.layoutGeneration) {
            return ErrorCode::VersionMismatch;
        }
        outValue = s->absoluteBase;
        return ErrorCode::Ok;
    }

    [[nodiscard]] ErrorCode ApplyWrites(Span<const PropertyWriteItem> writes) noexcept override {
        for (size_t i = 0; i < writes.Size(); ++i) {
            const PropertyWriteItem& w = writes[i];
            MockPropertySlot* s =
                FindSlot(w.binding.target.entityHandleRaw, w.binding.target.componentStableKey, w.binding.fieldId);
            if (s == nullptr) {
                continue;
            }
            for (uint8_t ch = 0; ch < 4; ++ch) {
                if (((w.binding.channelMask >> ch) & 1u) != 0u) {
                    if (w.writesAbsolute) {
                        s->absoluteBase.c[ch] = w.absoluteBase.c[ch];
                    }
                    s->composedValue.c[ch] = w.value.c[ch];
                }
            }
            ++s->writeCount;
            ++m_totalWrites;
        }
        return ErrorCode::Ok;
    }

    [[nodiscard]] uint64_t TotalWrites() const noexcept { return m_totalWrites; }

private:
    Array<MockPropertySlot> m_slots;
    uint64_t m_totalWrites = 0;
};

class RecordingSink final : public INotificationSink {
public:
    explicit RecordingSink(AllocatorContext alloc) noexcept : events(alloc) {}

    [[nodiscard]] bool Reserve(size_t cap) noexcept { return events.Reserve(cap); }

    [[nodiscard]] ErrorCode OnTweenNotification(const NotificationEvent& event) noexcept override {
        (void)events.TryPushBack(event);
        return ErrorCode::Ok;
    }

    [[nodiscard]] uint32_t CountTag(uint64_t tag) const noexcept {
        uint32_t count = 0;
        for (size_t i = 0; i < events.Size(); ++i) {
            if (events[i].callbackTag == tag) {
                ++count;
            }
        }
        return count;
    }

    Array<NotificationEvent> events;
};

[[nodiscard]] double ParametricBezier1D(double p1, double p2, double u) noexcept {
    const double inv = 1.0 - u;
    return 3.0 * inv * inv * u * p1 + 3.0 * inv * u * u * p2 + u * u * u;
}

// ============================================================================
// T01: Cubic-Bezier Easing Accuracy, Clamping, Bisection Fallback & Fail-Closed
// ============================================================================
void TestCubicBezierEasing() {
    printf("--- T01: Cubic-Bezier Easing Accuracy, Clamping & Fail-Closed ---\n");

    const double kNan = std::numeric_limits<double>::quiet_NaN();
    const double kInf = std::numeric_limits<double>::infinity();

    // Fail-closed rejection of invalid control points (x1/x2 outside [0,1], NaN, Inf) and non-finite t.
    CHECK(!IsValidCubicBezierEase(-0.01, 0.0, 1.0, 1.0));
    CHECK(!IsValidCubicBezierEase(1.01, 0.0, 1.0, 1.0));
    CHECK(!IsValidCubicBezierEase(0.0, 0.0, -0.01, 1.0));
    CHECK(!IsValidCubicBezierEase(0.0, 0.0, 1.01, 1.0));
    CHECK(!IsValidCubicBezierEase(kNan, 0.0, 1.0, 1.0));
    CHECK(!IsValidCubicBezierEase(0.0, kNan, 1.0, 1.0));
    CHECK(!IsValidCubicBezierEase(0.0, 0.0, kInf, 1.0));
    CHECK(!IsValidCubicBezierEase(0.0, 0.0, 1.0, -kInf));

    CHECK(EvaluateCubicBezierEase(-0.1, 0.0, 1.0, 1.0, 0.5).Code() == ErrorCode::InvalidArgument);
    CHECK(EvaluateCubicBezierEase(0.2, 0.0, 1.1, 1.0, 0.5).Code() == ErrorCode::InvalidArgument);
    CHECK(EvaluateCubicBezierEase(kNan, 0.0, 0.5, 1.0, 0.5).Code() == ErrorCode::InvalidArgument);
    CHECK(EvaluateCubicBezierEase(0.2, kInf, 0.5, 1.0, 0.5).Code() == ErrorCode::InvalidArgument);
    CHECK(EvaluateCubicBezierEase(0.25, 0.1, 0.25, 1.0, kNan).Code() == ErrorCode::InvalidArgument);
    CHECK(EvaluateCubicBezierEase(0.25, 0.1, 0.25, 1.0, kInf).Code() == ErrorCode::InvalidArgument);
    CHECK(EvaluateCubicBezierEase(0.25, 0.1, 0.25, 1.0, -kInf).Code() == ErrorCode::InvalidArgument);

    // Exact endpoint & out-of-range clamping for finite t.
    const CubicBezierEaseParams cssEase = CubicBezierEaseParams::Ease();
    CHECK(EvaluateCubicBezierEase(cssEase, 0.0).Value() == 0.0);
    CHECK(EvaluateCubicBezierEase(cssEase, 1.0).Value() == 1.0);
    CHECK(EvaluateCubicBezierEase(cssEase, -0.5).Value() == 0.0);
    CHECK(EvaluateCubicBezierEase(cssEase, -100.0).Value() == 0.0);
    CHECK(EvaluateCubicBezierEase(cssEase, 1.5).Value() == 1.0);
    CHECK(EvaluateCubicBezierEase(cssEase, 100.0).Value() == 1.0);

    // Linear fast-path identity.
    for (int i = 0; i <= 20; ++i) {
        const double t = static_cast<double>(i) / 20.0;
        CHECK_NEAR(EvaluateCubicBezierEase(0.0, 0.0, 1.0, 1.0, t).Value(), t, 1e-12);
        CHECK_NEAR(EvaluateCubicBezierEase(0.3, 0.3, 0.7, 0.7, t).Value(), t, 1e-12);
    }

    // Parametric ground-truth verification across CSS presets, overshoot curves, and zero-derivative bisection cases.
    const CubicBezierEaseParams testCurves[] = {
        CubicBezierEaseParams::Ease(),
        CubicBezierEaseParams::EaseIn(),
        CubicBezierEaseParams::EaseOut(),
        CubicBezierEaseParams::EaseInOut(),
        CubicBezierEaseParams{0.34, 1.56, 0.64, 1.0},  // Overshoot y > 1
        CubicBezierEaseParams{0.68, -0.6, 0.32, 1.6},  // Anticipation y < 0 and overshoot y > 1
        CubicBezierEaseParams{1.0, 0.0, 0.0, 1.0},     // Zero derivative X'(0.5) == 0 -> bisection fallback!
        CubicBezierEaseParams{0.0, 1.0, 1.0, 0.0},     // Vertical tangents at endpoints -> bisection fallback!
        CubicBezierEaseParams{0.0, 0.0, 0.0, 1.0},     // Steep near u=0
        CubicBezierEaseParams{1.0, 0.0, 1.0, 1.0},     // Steep near u=1
    };

    for (size_t c = 0; c < sizeof(testCurves) / sizeof(testCurves[0]); ++c) {
        const CubicBezierEaseParams& p = testCurves[c];
        CHECK(p.IsValid());
        // Check exact recovery at parametric u samples: EvaluateCubicBezierEase(X(u)) == Y(u).
        for (int k = 1; k < 40; ++k) {
            const double u = static_cast<double>(k) / 40.0;
            const double x = ParametricBezier1D(p.x1, p.x2, u);
            const double expectedY = ParametricBezier1D(p.y1, p.y2, u);
            const Result<double> res = EvaluateCubicBezierEase(p, x);
            CHECK(res.IsOk());
            CHECK_NEAR(res.Value(), expectedY, 1e-7);
        }
    }

    // Symmetry check for EaseInOut(0.42, 0, 0.58, 1): f(0.5) == 0.5 and f(t) + f(1 - t) == 1.
    const CubicBezierEaseParams eio = CubicBezierEaseParams::EaseInOut();
    CHECK_NEAR(EvaluateCubicBezierEase(eio, 0.5).Value(), 0.5, 1e-10);
    for (int k = 1; k < 20; ++k) {
        const double t = static_cast<double>(k) / 20.0;
        const double a = EvaluateCubicBezierEase(eio, t).Value();
        const double b = EvaluateCubicBezierEase(eio, 1.0 - t).Value();
        CHECK_NEAR(a + b, 1.0, 1e-9);
    }

    // Verify overshoot actually exceeds 1.0 on (0.34, 1.56, 0.64, 1.0).
    CHECK(EvaluateCubicBezierEase(0.34, 1.56, 0.64, 1.0, 0.6).Value() > 1.0);
    // Verify anticipation actually goes below 0.0 on (0.68, -0.6, 0.32, 1.6).
    CHECK(EvaluateCubicBezierEase(0.68, -0.6, 0.32, 1.6, 0.2).Value() < 0.0);

    // Verify integration inside TweenSequencePlan + TweenEngine (including fail-closed rejection on bad spec).
    CountingAllocator alloc;
    {
        MockPropertyBridge bridge(alloc.Context());
        CHECK(bridge.Reserve(4));
        const PropertyBindingKey prop =
            bridge.RegisterProperty(1, 1, 1, PropertyValueType::Scalar, 0x1u, PropertyValue::Scalar(0.0f));

        TweenSequencePlan badSeq(alloc.Context());
        TweenSegmentSpec badSpec = TweenSegmentSpec::FromToCubicBezier(
            prop, PropertyValue::Scalar(0.0f), PropertyValue::Scalar(100.0f), MillisecondsToNs(100),
            CubicBezierEaseParams{-0.2, 0.0, 0.8, 1.0});
        CHECK(badSeq.Append(badSpec).Code() == ErrorCode::InvalidArgument);
        CHECK(badSeq.SegmentCount() == 0);
        CHECK(badSeq.DurationNs() == 0);

        TweenSequencePlan seq(alloc.Context());
        const CubicBezierEaseParams curve{0.25, 0.1, 0.25, 1.0};
        CHECK(seq.Append(TweenSegmentSpec::FromToCubicBezier(prop, PropertyValue::Scalar(0.0f),
                                                             PropertyValue::Scalar(100.0f), MillisecondsToNs(100),
                                                             curve))
                  .IsOk());
        CHECK(seq.Seal().IsOk());

        TweenEngine engine;
        TweenEngineConfig cfg{};
        cfg.maxRoots = 8;
        cfg.maxSegments = 16;
        cfg.maxBindings = 16;
        cfg.maxNotificationsPerStep = 16;
        cfg.maxWritesPerStep = 16;
        cfg.maxCommandsPerQueue = 16;
        cfg.maxRequestReceipts = 16;
        CHECK(engine.Initialize(cfg, alloc.Context()).IsOk());

        const auto ticket = engine.SubmitSequence(seq, SubmitOptions{});
        CHECK(ticket.IsOk());

        StepClock clk{};
        clk.updateSequence = 1;
        clk.visualDtNs = 0;
        CHECK(engine.Step(clk, bridge, nullptr).error.IsOk());
        CHECK_NEAR(bridge.FindSlot(1, 1, 1)->composedValue.c[0], 0.0, 1e-5);

        clk.updateSequence = 2;
        clk.visualDtNs = MillisecondsToNs(25);
        CHECK(engine.Step(clk, bridge, nullptr).error.IsOk());
        const double expectedAt25 = 100.0 * EvaluateCubicBezierEase(curve, 0.25).Value();
        CHECK_NEAR(bridge.FindSlot(1, 1, 1)->composedValue.c[0], expectedAt25, 1e-4);

        clk.updateSequence = 3;
        clk.visualDtNs = MillisecondsToNs(75);
        CHECK(engine.Step(clk, bridge, nullptr).error.IsOk());
        CHECK_NEAR(bridge.FindSlot(1, 1, 1)->composedValue.c[0], 100.0, 1e-5);

        engine.Shutdown();
    }
    CHECK(alloc.ActiveCount() == 0);
    CHECK(alloc.ActiveBytes() == 0);
}

// ============================================================================
// T02: Repeat / Loop / Ping-Pong (Yoyo & Rewind), SetPlaybackRate, Seek, Reverse
//      and Zero-Step / Redraw-Only Invariance
// ============================================================================
void TestLoopYoyoReverseSeekAndRedrawInvariance() {
    printf("--- T02: Loop / Ping-Pong / Yoyo / SetPlaybackRate / Seek / Reverse & Redraw Invariance ---\n");

    // RepeatConfig validation tests.
    CHECK(RepeatConfig::Once().IsValid());
    CHECK(RepeatConfig::Loop(3).IsValid());
    CHECK(RepeatConfig::LoopInfinite().IsValid());
    CHECK(RepeatConfig::PingPong(4).IsValid());
    CHECK(RepeatConfig::PingPongInfinite().IsValid());
    CHECK(RepeatConfig::Yoyo(2).IsValid());
    CHECK(RepeatConfig::YoyoInfinite().IsValid());

    CHECK(!(RepeatConfig{LoopMode::Restart, 0, false}).IsValid());
    CHECK(!(RepeatConfig{LoopMode::Restart, kMaxBoundedRepeatCount + 1u, false}).IsValid());
    CHECK(!(RepeatConfig{LoopMode::Once, 2, false}).IsValid());
    CHECK(!(RepeatConfig{LoopMode::Once, 0, true}).IsValid());
    CHECK(!(RepeatConfig{LoopMode::Incremental, 0, true}).IsValid());

    CountingAllocator alloc;
    {
        MockPropertyBridge bridge(alloc.Context());
        CHECK(bridge.Reserve(8));
        RecordingSink sink(alloc.Context());
        CHECK(sink.Reserve(64));

        const PropertyBindingKey pA =
            bridge.RegisterProperty(10, 1, 1, PropertyValueType::Scalar, 0x1u, PropertyValue::Scalar(0.0f));
        const PropertyBindingKey pB =
            bridge.RegisterProperty(10, 1, 2, PropertyValueType::Scalar, 0x1u, PropertyValue::Scalar(0.0f));
        const PropertyBindingKey pInf =
            bridge.RegisterProperty(11, 1, 1, PropertyValueType::Scalar, 0x1u, PropertyValue::Scalar(0.0f));

        TweenEngine engine;
        TweenEngineConfig cfg{};
        cfg.maxRoots = 16;
        cfg.maxSegments = 64;
        cfg.maxBindings = 64;
        cfg.maxNotificationsPerStep = 64;
        cfg.maxWritesPerStep = 64;
        cfg.maxCommandsPerQueue = 64;
        cfg.maxRequestReceipts = 64;
        CHECK(engine.Initialize(cfg, alloc.Context()).IsOk());

        // 2-segment sequence [0..100ms pA: 0->10] -> [100..200ms pB: 0->20] with PingPong(3) => 600ms total.
        TweenSequencePlan pingPongSeq(alloc.Context());
        CHECK(pingPongSeq.Append(TweenSegmentSpec::FromTo(pA, PropertyValue::Scalar(0.0f), PropertyValue::Scalar(10.0f),
                                                          MillisecondsToNs(100), EaseType::Linear))
                  .IsOk());
        CHECK(pingPongSeq.Append(TweenSegmentSpec::FromTo(pB, PropertyValue::Scalar(0.0f), PropertyValue::Scalar(20.0f),
                                                          MillisecondsToNs(100), EaseType::Linear))
                  .IsOk());
        CHECK(pingPongSeq.SetRepeat(RepeatConfig::PingPong(3)).IsOk());
        CHECK(pingPongSeq.Seal().IsOk());

        SubmitOptions opt{};
        opt.onStartTag = 1001;
        opt.onCompleteTag = 1002;
        const auto ticket = engine.SubmitSequence(pingPongSeq, opt);
        CHECK(ticket.IsOk());

        // Activate at seq=1, dt=0.
        StepClock clk{};
        clk.updateSequence = 1;
        clk.visualDtNs = 0;
        CHECK(engine.Step(clk, bridge, &sink).error.IsOk());
        const TweenHandle h = engine.Resolve(ticket.Value()).handle;
        CHECK(h.IsValid());
        CHECK(sink.CountTag(1001) == 1);

        // Advance to t=150ms (cycle 0 forward: pA==10, pB==10).
        clk.updateSequence = 2;
        clk.visualDtNs = MillisecondsToNs(150);
        CHECK(engine.Step(clk, bridge, &sink).error.IsOk());
        CHECK_NEAR(bridge.FindSlot(10, 1, 1)->composedValue.c[0], 10.0, 1e-5);
        CHECK_NEAR(bridge.FindSlot(10, 1, 2)->composedValue.c[0], 10.0, 1e-5);

        // Advance +100ms -> t=250ms (cycle 1 ODD ping-pong reversed: local=200-50=150ms => pA==10, pB==10).
        clk.updateSequence = 3;
        clk.visualDtNs = MillisecondsToNs(100);
        CHECK(engine.Step(clk, bridge, &sink).error.IsOk());
        CHECK_NEAR(bridge.FindSlot(10, 1, 1)->composedValue.c[0], 10.0, 1e-5);
        CHECK_NEAR(bridge.FindSlot(10, 1, 2)->composedValue.c[0], 10.0, 1e-5);

        // Advance +100ms -> t=350ms (cycle 1 ODD ping-pong reversed: local=200-150=50ms => pA==5, pB==0).
        clk.updateSequence = 4;
        clk.visualDtNs = MillisecondsToNs(100);
        CHECK(engine.Step(clk, bridge, &sink).error.IsOk());
        CHECK_NEAR(bridge.FindSlot(10, 1, 1)->composedValue.c[0], 5.0, 1e-5);
        CHECK_NEAR(bridge.FindSlot(10, 1, 2)->composedValue.c[0], 0.0, 1e-5);

        // Zero-step & Redraw-Only Invariance tests right here at t=350ms!
        const uint64_t writesBefore = bridge.TotalWrites();
        const size_t eventsBefore = sink.events.Size();

        // 1) Duplicate updateSequence (seq=4) -> skippedDuplicateSequence, 0 writes, 0 callbacks, cursor unchanged.
        clk.visualDtNs = MillisecondsToNs(50);
        const StepReport dupRep = engine.Step(clk, bridge, &sink);
        CHECK(dupRep.error.IsOk());
        CHECK(dupRep.skippedDuplicateSequence);
        CHECK(dupRep.writtenProperties == 0);
        CHECK(bridge.TotalWrites() == writesBefore);
        CHECK(sink.events.Size() == eventsBefore);
        CHECK(engine.Inspect(h).Value().totalTimeNs == MillisecondsToNs(350));

        // 2) Redraw-only frame on new sequence (seq=5) -> skipped, does NOT even consume queued commands!
        clk.updateSequence = 5;
        clk.isRedrawOnly = true;
        clk.visualDtNs = MillisecondsToNs(50);
        const StepReport redrawRep = engine.Step(clk, bridge, &sink);
        CHECK(redrawRep.error.IsOk());
        CHECK(redrawRep.skippedDuplicateSequence);
        CHECK(bridge.TotalWrites() == writesBefore);
        CHECK(engine.Inspect(h).Value().totalTimeNs == MillisecondsToNs(350));

        // 3) Zero-dt normal frame (seq=5, isRedrawOnly=false, dt=0) -> invariant!
        clk.isRedrawOnly = false;
        clk.visualDtNs = 0;
        const StepReport zeroRep = engine.Step(clk, bridge, &sink);
        CHECK(zeroRep.error.IsOk());
        CHECK(!zeroRep.skippedDuplicateSequence);
        CHECK(zeroRep.writtenProperties == 0);
        CHECK(bridge.TotalWrites() == writesBefore);
        CHECK(engine.Inspect(h).Value().totalTimeNs == MillisecondsToNs(350));

        // Explicit SetPlaybackRate: reject invalid negative/NaN/Inf fail-closed.
        const double kNan = std::numeric_limits<double>::quiet_NaN();
        CHECK(engine.SetPlaybackRate(h, -1.0).Code() == ErrorCode::InvalidArgument);
        CHECK(engine.SetPlaybackRate(h, kNan).Code() == ErrorCode::InvalidArgument);
        CHECK(engine.SetPlaybackRate(h, std::numeric_limits<double>::infinity()).Code() == ErrorCode::InvalidArgument);

        // SetPlaybackRate(2.0x): stepping 25ms advances by 50ms -> t=400ms (start of cycle 2: pA==0, pB==0).
        CHECK(engine.SetPlaybackRate(h, 2.0).IsOk());
        clk.updateSequence = 6;
        clk.visualDtNs = MillisecondsToNs(25);
        CHECK(engine.Step(clk, bridge, &sink).error.IsOk());
        CHECK(engine.Inspect(h).Value().totalTimeNs == MillisecondsToNs(400));
        CHECK(engine.Inspect(h).Value().lapIndex == 2);
        CHECK_NEAR(bridge.FindSlot(10, 1, 1)->composedValue.c[0], 0.0, 1e-5);
        CHECK_NEAR(bridge.FindSlot(10, 1, 2)->composedValue.c[0], 0.0, 1e-5);

        // SetPlaybackRate(0.0): stepping 50ms produces 0 movement (zero-rate invariance).
        CHECK(engine.SetPlaybackRate(h, 0.0).IsOk());
        clk.updateSequence = 7;
        clk.visualDtNs = MillisecondsToNs(50);
        CHECK(engine.Step(clk, bridge, &sink).error.IsOk());
        CHECK(engine.Inspect(h).Value().totalTimeNs == MillisecondsToNs(400));

        // Reverse at t=400ms with rate=1.0x: stepping 50ms moves backward to t=350ms (cycle 1: pA==5, pB==0).
        CHECK(engine.SetPlaybackRate(h, 1.0).IsOk());
        CHECK(engine.Reverse(h).IsOk());
        clk.updateSequence = 8;
        clk.visualDtNs = MillisecondsToNs(50);
        CHECK(engine.Step(clk, bridge, &sink).error.IsOk());
        CHECK(engine.Inspect(h).Value().totalTimeNs == MillisecondsToNs(350));
        CHECK(engine.Inspect(h).Value().direction == PlaybackDirection::Reverse);
        CHECK_NEAR(bridge.FindSlot(10, 1, 1)->composedValue.c[0], 5.0, 1e-5);
        CHECK_NEAR(bridge.FindSlot(10, 1, 2)->composedValue.c[0], 0.0, 1e-5);

        // Reverse back to Forward and Seek directly to 550ms (cycle 2: local=150ms => pA==10, pB==10), silent!
        CHECK(engine.Reverse(h).IsOk());
        CHECK(engine.Seek(h, MillisecondsToNs(550)).IsOk());
        const size_t evBeforeSeek = sink.events.Size();
        clk.updateSequence = 9;
        clk.visualDtNs = 0;
        CHECK(engine.Step(clk, bridge, &sink).error.IsOk());
        CHECK(sink.events.Size() == evBeforeSeek);
        CHECK_NEAR(bridge.FindSlot(10, 1, 1)->composedValue.c[0], 10.0, 1e-5);
        CHECK_NEAR(bridge.FindSlot(10, 1, 2)->composedValue.c[0], 10.0, 1e-5);

        // Step final 50ms -> completes at 600ms (pA==10, pB==20) and retires!
        clk.updateSequence = 10;
        clk.visualDtNs = MillisecondsToNs(50);
        CHECK(engine.Step(clk, bridge, &sink).error.IsOk());
        CHECK_NEAR(bridge.FindSlot(10, 1, 1)->composedValue.c[0], 10.0, 1e-5);
        CHECK_NEAR(bridge.FindSlot(10, 1, 2)->composedValue.c[0], 20.0, 1e-5);
        CHECK(sink.CountTag(1002) == 1);
        CHECK(!engine.IsAlive(h));

        // Infinite PingPong test + Silent Seek right after CommitPending (before any Step).
        TweenSequencePlan infSeq(alloc.Context());
        CHECK(infSeq.Append(TweenSegmentSpec::FromTo(pInf, PropertyValue::Scalar(0.0f), PropertyValue::Scalar(100.0f),
                                                     MillisecondsToNs(100), EaseType::InQuad))
                  .IsOk());
        CHECK(infSeq.SetRepeat(RepeatConfig::YoyoInfinite()).IsOk());
        CHECK(infSeq.Seal().IsOk());

        SubmitOptions infOpt{};
        infOpt.onStartTag = 2001;
        const auto infTicket = engine.SubmitSequence(infSeq, infOpt);
        CHECK(infTicket.IsOk());
        CHECK(engine.CommitPending(bridge).IsOk());
        const TweenHandle hInf = engine.Resolve(infTicket.Value()).handle;
        CHECK(hInf.IsValid());
        CHECK(engine.Inspect(hInf).Value().IsInfinite());
        CHECK(engine.Complete(hInf).Code() == ErrorCode::InvalidState); // Infinite cannot Complete().

        // Silent Seek on committed-but-unstepped root: cycle 1 (odd Yoyo) at 125ms => 100 + (0-100)*0.25^2 = 93.75, 0 callbacks!
        CHECK(engine.Seek(hInf, MillisecondsToNs(125)).IsOk());
        const size_t evBeforeInfSeek = sink.events.Size();
        clk.updateSequence = 11;
        clk.visualDtNs = 0;
        CHECK(engine.Step(clk, bridge, &sink).error.IsOk());
        CHECK(sink.events.Size() == evBeforeInfSeek);
        CHECK_NEAR(bridge.FindSlot(11, 1, 1)->composedValue.c[0], 93.75, 1e-4);

        // Advance 10 full cycles (1000ms) -> still alive, lapIndex == 11 (odd Yoyo at 25ms -> 93.75).
        clk.updateSequence = 12;
        clk.visualDtNs = MillisecondsToNs(1000);
        CHECK(engine.Step(clk, bridge, &sink).error.IsOk());
        CHECK(engine.IsAlive(hInf));
        CHECK(engine.Inspect(hInf).Value().lapIndex == 11);
        CHECK_NEAR(bridge.FindSlot(11, 1, 1)->composedValue.c[0], 93.75, 1e-4);

        engine.Shutdown();
    }
    CHECK(alloc.ActiveCount() == 0);
    CHECK(alloc.ActiveBytes() == 0);
}

// ============================================================================
// T03: Composed Nested Sequences & Parallel Groups + Zero Hot-Loop Allocations
// ============================================================================
void TestNestedSequencesGroupsAndZeroHotLoopAllocs() {
    printf("--- T03: Nested TweenSequencePlan + TweenGroup & Zero Hot-Loop Allocations ---\n");

    CountingAllocator engineAlloc;
    CountingAllocator planAlloc;
    {
        MockPropertyBridge bridge(planAlloc.Context());
        CHECK(bridge.Reserve(16));
        RecordingSink sink(planAlloc.Context());
        CHECK(sink.Reserve(128));

        const PropertyBindingKey pPos = bridge.RegisterProperty(
            20, 1, 1, PropertyValueType::Vec2, 0x3u, PropertyValue::Vec2Val(0.0f, 0.0f));
        const PropertyBindingKey pScale =
            bridge.RegisterProperty(20, 1, 2, PropertyValueType::Scalar, 0x1u, PropertyValue::Scalar(1.0f));
        const PropertyBindingKey pAlpha =
            bridge.RegisterProperty(20, 1, 3, PropertyValueType::Scalar, 0x1u, PropertyValue::Scalar(0.0f));
        const PropertyBindingKey pGlow =
            bridge.RegisterProperty(20, 1, 4, PropertyValueType::Scalar, 0x1u, PropertyValue::Scalar(0.0f));

        // Build a nested parallel TweenGroup (duration 100ms):
        //   - pPos moves (0,0) -> (100, 50) over 100ms
        //   - pScale scales 1 -> 2 over 80ms
        TweenGroup introGroup(planAlloc.Context(), TimeDomain::WorldVisual);
        CHECK(introGroup.Join(TweenSegmentSpec::FromTo(pPos, PropertyValue::Vec2Val(0.0f, 0.0f),
                                                       PropertyValue::Vec2Val(100.0f, 50.0f), MillisecondsToNs(100)))
                  .IsOk());
        CHECK(introGroup.Join(TweenSegmentSpec::FromTo(pScale, PropertyValue::Scalar(1.0f), PropertyValue::Scalar(2.0f),
                                                       MillisecondsToNs(80)))
                  .IsOk());
        CHECK(introGroup.At(MillisecondsToNs(50), 3001).IsOk());
        CHECK(introGroup.DurationNs() == MillisecondsToNs(100));

        // Build a nested repeating PingPong child sequence for pGlow:
        //   - 0 -> 10 over 50ms, PingPong(2) => 100ms total (0->10->0).
        TweenSequencePlan glowPulse(planAlloc.Context(), TimeDomain::WorldVisual);
        CHECK(glowPulse.Append(TweenSegmentSpec::FromTo(pGlow, PropertyValue::Scalar(0.0f), PropertyValue::Scalar(10.0f),
                                                        MillisecondsToNs(50), EaseType::InQuad))
                  .IsOk());
        CHECK(glowPulse.SetRepeat(RepeatConfig::PingPong(2)).IsOk());

        // Compose master sequence:
        //   [0..100ms]: introGroup (pPos + pScale in parallel, marker 3001 at 50ms)
        //   [0..100ms]: Join pAlpha 0 -> 1 over 100ms (parallel with introGroup!)
        //   [100..150ms]: AppendInterval(50ms) pause
        //   [150ms]: AppendCallback(3002)
        //   [150..250ms]: Append glowPulse (PingPong(2), 0->10->0 over 100ms)
        //                 Join pScale 2 -> 1 over 100ms (parallel with glowPulse!)
        TweenSequencePlan master(planAlloc.Context(), TimeDomain::WorldVisual);
        CHECK(master.Append(introGroup).IsOk());
        CHECK(master.Join(TweenSegmentSpec::FromTo(pAlpha, PropertyValue::Scalar(0.0f), PropertyValue::Scalar(1.0f),
                                                   MillisecondsToNs(100)))
                  .IsOk());
        CHECK(master.AppendInterval(MillisecondsToNs(50)).IsOk());
        CHECK(master.AppendCallback(3002).IsOk());
        CHECK(master.Append(glowPulse).IsOk());
        CHECK(master.Join(TweenSegmentSpec::FromTo(pScale, PropertyValue::Scalar(2.0f), PropertyValue::Scalar(1.0f),
                                                   MillisecondsToNs(100)))
                  .IsOk());
        CHECK(master.DurationNs() == MillisecondsToNs(250));
        CHECK(master.Seal().IsOk());

        // Also seal introGroup standalone to verify SubmitGroup().
        CHECK(introGroup.Seal().IsOk());

        // Initialize TweenEngine using dedicated engineAlloc so we can assert STRICTLY 0 heap allocs in hot loop!
        TweenEngine engine;
        TweenEngineConfig cfg{};
        cfg.maxRoots = 16;
        cfg.maxSegments = 64;
        cfg.maxBindings = 64;
        cfg.maxNotificationsPerStep = 64;
        cfg.maxWritesPerStep = 64;
        cfg.maxCommandsPerQueue = 64;
        cfg.maxRequestReceipts = 64;
        CHECK(engine.Initialize(cfg, engineAlloc.Context()).IsOk());

        // Snapshot allocation counters BEFORE entering the hot submit + step loop!
        const uint64_t allocsBeforeHotLoop = engineAlloc.AllocCalls();
        const uint64_t deallocsBeforeHotLoop = engineAlloc.DeallocCalls();

        SubmitOptions opt{};
        opt.onStartTag = 3000;
        opt.onCompleteTag = 3003;
        const auto ticket = engine.SubmitSequence(master, opt);
        CHECK(ticket.IsOk());

        StepClock clk{};
        clk.updateSequence = 1;
        clk.visualDtNs = 0;
        CHECK(engine.Step(clk, bridge, &sink).error.IsOk());
        const TweenHandle h = engine.Resolve(ticket.Value()).handle;
        CHECK(h.IsValid());

        // Tick in 25ms increments across the entire 250ms timeline (10 steps).
        for (int step = 1; step <= 10; ++step) {
            clk.updateSequence = static_cast<uint64_t>(step + 1);
            clk.visualDtNs = MillisecondsToNs(25);
            const StepReport rep = engine.Step(clk, bridge, &sink);
            CHECK(rep.error.IsOk());

            const int tMs = step * 25;
            if (tMs == 50) {
                CHECK_NEAR(bridge.FindSlot(20, 1, 1)->composedValue.c[0], 50.0, 1e-4);
                CHECK_NEAR(bridge.FindSlot(20, 1, 1)->composedValue.c[1], 25.0, 1e-4);
                CHECK_NEAR(bridge.FindSlot(20, 1, 2)->composedValue.c[0], 1.625, 1e-4);
                CHECK_NEAR(bridge.FindSlot(20, 1, 3)->composedValue.c[0], 0.5, 1e-4);
                CHECK(sink.CountTag(3001) == 1);
            } else if (tMs == 125) {
                // Inside AppendInterval [100..150ms]: previous values held, glow still 0, marker 3002 not yet fired.
                CHECK_NEAR(bridge.FindSlot(20, 1, 1)->composedValue.c[0], 100.0, 1e-4);
                CHECK_NEAR(bridge.FindSlot(20, 1, 2)->composedValue.c[0], 2.0, 1e-4);
                CHECK_NEAR(bridge.FindSlot(20, 1, 3)->composedValue.c[0], 1.0, 1e-4);
                CHECK_NEAR(bridge.FindSlot(20, 1, 4)->composedValue.c[0], 0.0, 1e-4);
                CHECK(sink.CountTag(3002) == 0);
            } else if (tMs == 175) {
                // 25ms into glowPulse cycle 0 (u=0.5, InQuad=0.25 -> 2.5); pScale at 25% of [2->1] -> 1.75.
                CHECK(sink.CountTag(3002) == 1);
                CHECK_NEAR(bridge.FindSlot(20, 1, 4)->composedValue.c[0], 2.5, 1e-4);
                CHECK_NEAR(bridge.FindSlot(20, 1, 2)->composedValue.c[0], 1.75, 1e-4);
            } else if (tMs == 200) {
                // Peak of glowPulse (50ms) -> 10.0; pScale at 50% -> 1.5.
                CHECK_NEAR(bridge.FindSlot(20, 1, 4)->composedValue.c[0], 10.0, 1e-4);
                CHECK_NEAR(bridge.FindSlot(20, 1, 2)->composedValue.c[0], 1.5, 1e-4);
            } else if (tMs == 225) {
                // 25ms into glowPulse cycle 1 (ODD Rewind: local u = 1 - 0.5 = 0.5, InQuad(0.5)=0.25 -> 2.5!).
                CHECK_NEAR(bridge.FindSlot(20, 1, 4)->composedValue.c[0], 2.5, 1e-4);
                CHECK_NEAR(bridge.FindSlot(20, 1, 2)->composedValue.c[0], 1.25, 1e-4);
            } else if (tMs == 250) {
                // End of master sequence: glow back to 0.0, pScale back to 1.0, OnComplete fired once.
                CHECK_NEAR(bridge.FindSlot(20, 1, 4)->composedValue.c[0], 0.0, 1e-4);
                CHECK_NEAR(bridge.FindSlot(20, 1, 2)->composedValue.c[0], 1.0, 1e-4);
                CHECK(sink.CountTag(3003) == 1);
            }
        }
        CHECK(!engine.IsAlive(h));

        // Verify exact SubmitGroup() + direct Seek parity, still with ZERO heap allocations!
        const auto grpTicket = engine.SubmitGroup(introGroup, SubmitOptions{});
        CHECK(grpTicket.IsOk());
        CHECK(engine.CommitPending(bridge).IsOk());
        const TweenHandle hGrp = engine.Resolve(grpTicket.Value()).handle;
        CHECK(hGrp.IsValid());
        CHECK(engine.Seek(hGrp, MillisecondsToNs(40)).IsOk());
        clk.updateSequence = 20;
        clk.visualDtNs = 0;
        CHECK(engine.Step(clk, bridge, &sink).error.IsOk());
        CHECK_NEAR(bridge.FindSlot(20, 1, 1)->composedValue.c[0], 40.0, 1e-4);
        CHECK_NEAR(bridge.FindSlot(20, 1, 1)->composedValue.c[1], 20.0, 1e-4);
        CHECK_NEAR(bridge.FindSlot(20, 1, 2)->composedValue.c[0], 1.5, 1e-4);

        // STRICT ZERO HEAP ALLOCATIONS IN HOT UPDATE LOOP!
        CHECK(engineAlloc.AllocCalls() == allocsBeforeHotLoop);
        CHECK(engineAlloc.DeallocCalls() == deallocsBeforeHotLoop);

        engine.Shutdown();
    }
    CHECK(engineAlloc.ActiveCount() == 0);
    CHECK(engineAlloc.ActiveBytes() == 0);
    CHECK(planAlloc.ActiveCount() == 0);
    CHECK(planAlloc.ActiveBytes() == 0);
}

// ============================================================================
// T04: Bounded Capacity Fail-Closed, Atomic Rollback & Zero Leaks
// ============================================================================
void TestCapacityCapsAtomicRollbackAndLeaks() {
    printf("--- T04: Bounded Capacity Fail-Closed, Atomic Rollback & Zero Leaks ---\n");

    CountingAllocator alloc;
    {
        MockPropertyBridge bridge(alloc.Context());
        CHECK(bridge.Reserve(16));

        const PropertyBindingKey p1 =
            bridge.RegisterProperty(30, 1, 1, PropertyValueType::Scalar, 0x1u, PropertyValue::Scalar(0.0f));
        const PropertyBindingKey p2 =
            bridge.RegisterProperty(30, 1, 2, PropertyValueType::Scalar, 0x1u, PropertyValue::Scalar(0.0f));
        const PropertyBindingKey p3 =
            bridge.RegisterProperty(30, 1, 3, PropertyValueType::Scalar, 0x1u, PropertyValue::Scalar(0.0f));
        const PropertyBindingKey p4 =
            bridge.RegisterProperty(30, 1, 4, PropertyValueType::Scalar, 0x1u, PropertyValue::Scalar(0.0f));

        // 1) TweenSequencePlan segment & event capacity limits + atomic rollback on failure.
        PlanLimits tightLimits{};
        tightLimits.maxSegments = 2;
        tightLimits.maxEvents = 2;
        tightLimits.maxSubsequenceDepth = 1;
        tightLimits.maxSingleDurationNs = MillisecondsToNs(500);

        TweenSequencePlan seq(alloc.Context(), TimeDomain::WorldVisual, tightLimits);
        CHECK(seq.Append(TweenSegmentSpec::FromTo(p1, PropertyValue::Scalar(0.0f), PropertyValue::Scalar(1.0f),
                                                  MillisecondsToNs(100)))
                  .IsOk());
        CHECK(seq.At(MillisecondsToNs(50), 4001).IsOk());
        CHECK(seq.SegmentCount() == 1);
        CHECK(seq.EventCount() == 1);
        CHECK(seq.DurationNs() == MillisecondsToNs(100));

        // Invalid segment with 2 events (exceeds maxEvents == 2) must fail closed & roll back atomically!
        TweenSegmentSpec tooManyEvents = TweenSegmentSpec::FromTo(p2, PropertyValue::Scalar(0.0f),
                                                                  PropertyValue::Scalar(1.0f), MillisecondsToNs(100));
        tooManyEvents.onStartTag = 4002;
        tooManyEvents.onCompleteTag = 4003;
        CHECK(seq.Append(tooManyEvents).Code() == ErrorCode::OutOfCapacity);
        CHECK(seq.SegmentCount() == 1);
        CHECK(seq.EventCount() == 1);
        CHECK(seq.DurationNs() == MillisecondsToNs(100));

        // Duration overflow > maxSingleDurationNs must fail closed & roll back atomically!
        CHECK(seq.AppendInterval(MillisecondsToNs(450)).Code() == ErrorCode::Overflow);
        CHECK(seq.DurationNs() == MillisecondsToNs(100));
        CHECK(seq.AppendInterval(-1).Code() == ErrorCode::InvalidArgument);
        CHECK(seq.DurationNs() == MillisecondsToNs(100));

        // Self-attachment cycle rejected!
        CHECK(seq.Append(seq).Code() == ErrorCode::CyclicDependency);
        CHECK(seq.Join(seq).Code() == ErrorCode::CyclicDependency);

        // Domain mismatch child rejected!
        TweenGroup uiGroup(alloc.Context(), TimeDomain::UiUnscaled, tightLimits);
        CHECK(uiGroup.Join(TweenSegmentSpec::FromTo(p2, PropertyValue::Scalar(0.0f), PropertyValue::Scalar(1.0f),
                                                    MillisecondsToNs(50)))
                  .IsOk());
        CHECK(seq.Append(uiGroup).Code() == ErrorCode::InvalidArgument);
        CHECK(seq.SegmentCount() == 1);

        // Infinite child rejected!
        TweenSequencePlan infChild(alloc.Context(), TimeDomain::WorldVisual, tightLimits);
        CHECK(infChild.Append(TweenSegmentSpec::FromTo(p2, PropertyValue::Scalar(0.0f), PropertyValue::Scalar(1.0f),
                                                       MillisecondsToNs(50)))
                  .IsOk());
        CHECK(infChild.SetRepeat(RepeatConfig::LoopInfinite()).IsOk());
        CHECK(seq.Append(infChild).Code() == ErrorCode::InvalidArgument);
        CHECK(seq.SegmentCount() == 1);

        // Repeating child whose expanded segment count (2*1 = 2) + existing (1) > maxSegments (2) rejected atomically!
        TweenSequencePlan repChild(alloc.Context(), TimeDomain::WorldVisual, tightLimits);
        CHECK(repChild.Append(TweenSegmentSpec::FromTo(p2, PropertyValue::Scalar(0.0f), PropertyValue::Scalar(1.0f),
                                                       MillisecondsToNs(50)))
                  .IsOk());
        CHECK(repChild.SetRepeat(RepeatConfig::Loop(2)).IsOk());
        CHECK(seq.Append(repChild).Code() == ErrorCode::OutOfCapacity);
        CHECK(seq.SegmentCount() == 1);
        CHECK(seq.DurationNs() == MillisecondsToNs(100));

        // Depth overflow: child already at depth 1 -> attaching would make depth 2 > maxSubsequenceDepth (1)!
        TweenGroup leafGroup(alloc.Context(), TimeDomain::WorldVisual, tightLimits);
        CHECK(leafGroup.Join(TweenSegmentSpec::FromTo(p2, PropertyValue::Scalar(0.0f), PropertyValue::Scalar(1.0f),
                                                      MillisecondsToNs(25)))
                  .IsOk());
        TweenGroup midGroup(alloc.Context(), TimeDomain::WorldVisual, tightLimits);
        CHECK(midGroup.JoinGroup(leafGroup).IsOk());
        CHECK(midGroup.Depth() == 1);
        CHECK(seq.Append(midGroup).Code() == ErrorCode::OutOfCapacity);
        CHECK(seq.SegmentCount() == 1);

        // 2nd valid segment fits (total 2 == maxSegments), 3rd fails closed!
        CHECK(seq.Append(TweenSegmentSpec::FromTo(p2, PropertyValue::Scalar(0.0f), PropertyValue::Scalar(2.0f),
                                                  MillisecondsToNs(100)))
                  .IsOk());
        CHECK(seq.SegmentCount() == 2);
        CHECK(seq.Append(TweenSegmentSpec::FromTo(p3, PropertyValue::Scalar(0.0f), PropertyValue::Scalar(3.0f),
                                                  MillisecondsToNs(100)))
                  .Code() == ErrorCode::OutOfCapacity);
        CHECK(seq.SegmentCount() == 2);
        CHECK(seq.DurationNs() == MillisecondsToNs(200));

        // Seal() atomic rollback on invalid multi-segment Yoyo; then recover with PingPong and seal cleanly!
        CHECK(seq.SetRepeat(RepeatConfig::Yoyo(2)).IsOk());
        CHECK(seq.Seal().Code() == ErrorCode::InvalidArgument);
        CHECK(!seq.IsSealed());
        CHECK(seq.SetRepeat(RepeatConfig::PingPong(2)).IsOk());
        CHECK(seq.Seal().IsOk());
        CHECK(seq.IsSealed());

        // Sealed sequence rejects further mutations!
        CHECK(seq.AppendInterval(MillisecondsToNs(10)).Code() == ErrorCode::InvalidState);

        // Intra-plan overlapping channel writes in TweenGroup fail closed at Seal() with atomic rollback on outPlan!
        TweenGroup overlapGroup(alloc.Context(), TimeDomain::WorldVisual);
        CHECK(overlapGroup.Join(TweenSegmentSpec::FromTo(p1, PropertyValue::Scalar(0.0f), PropertyValue::Scalar(1.0f),
                                                         MillisecondsToNs(100)))
                  .IsOk());
        CHECK(overlapGroup.Join(TweenSegmentSpec::FromTo(p1, PropertyValue::Scalar(2.0f), PropertyValue::Scalar(3.0f),
                                                         MillisecondsToNs(100)))
                  .IsOk());
        TweenPlan preservedPlan(alloc.Context());
        CHECK(seq.Seal(preservedPlan).IsOk());
        CHECK(preservedPlan.IsSealed());
        CHECK(preservedPlan.SegmentCount() == 2);
        CHECK(overlapGroup.Seal(preservedPlan).Code() == ErrorCode::AlreadyExists);
        // Atomic rollback: preservedPlan MUST remain intact!
        CHECK(preservedPlan.IsSealed());
        CHECK(preservedPlan.SegmentCount() == 2);
        CHECK(overlapGroup.Seal().Code() == ErrorCode::AlreadyExists);
        CHECK(!overlapGroup.IsSealed());

        // 2) TweenEngine pool capacity fail-closed + atomic rollback (existing root keeps ticking untouched!).
        TweenEngine engine;
        TweenEngineConfig tinyCfg{};
        tinyCfg.maxRoots = 1;
        tinyCfg.maxSegments = 2;
        tinyCfg.maxBindings = 2;
        tinyCfg.maxNotificationsPerStep = 16;
        tinyCfg.maxWritesPerStep = 16;
        tinyCfg.maxCommandsPerQueue = 16;
        tinyCfg.maxRequestReceipts = 16;
        CHECK(engine.Initialize(tinyCfg, alloc.Context()).IsOk());

        // Unsealed sequence rejected before touching queue!
        TweenSequencePlan unsealed(alloc.Context());
        CHECK(unsealed.Append(TweenSegmentSpec::FromTo(p3, PropertyValue::Scalar(0.0f), PropertyValue::Scalar(1.0f),
                                                       MillisecondsToNs(50)))
                  .IsOk());
        CHECK(engine.SubmitSequence(unsealed, SubmitOptions{}).Code() == ErrorCode::InvalidArgument);

        // Submit seq (takes the 1 root slot, 2 segments, 2 bindings).
        const auto t1 = engine.SubmitSequence(seq, SubmitOptions{});
        CHECK(t1.IsOk());
        StepClock clk{};
        clk.updateSequence = 1;
        clk.visualDtNs = 0;
        CHECK(engine.Step(clk, bridge, nullptr).error.IsOk());
        const TweenHandle h1 = engine.Resolve(t1.Value()).handle;
        CHECK(h1.IsValid());
        CHECK(engine.Stats().liveRoots == 1);
        CHECK(engine.Stats().liveSegments == 2);
        CHECK(engine.Stats().liveBindings == 2);

        // Submit a second sequence (on p3/p4) when engine pool is full -> fails closed with OutOfCapacity,
        // leaving h1 alive and untouched!
        TweenSequencePlan seq2(alloc.Context());
        CHECK(seq2.Append(TweenSegmentSpec::FromTo(p3, PropertyValue::Scalar(0.0f), PropertyValue::Scalar(10.0f),
                                                   MillisecondsToNs(100)))
                  .IsOk());
        CHECK(seq2.Append(TweenSegmentSpec::FromTo(p4, PropertyValue::Scalar(0.0f), PropertyValue::Scalar(20.0f),
                                                   MillisecondsToNs(100)))
                  .IsOk());
        CHECK(seq2.Seal().IsOk());

        const auto t2 = engine.SubmitSequence(seq2, SubmitOptions{});
        CHECK(t2.IsOk());
        clk.updateSequence = 2;
        clk.visualDtNs = MillisecondsToNs(50);
        CHECK(engine.Step(clk, bridge, nullptr).error.IsOk());
        const ResolveResult r2 = engine.Resolve(t2.Value());
        CHECK(r2.status == ResolveStatus::Failed);
        CHECK(r2.error.code == ErrorCode::OutOfCapacity);

        // Existing root h1 ticked cleanly to 50ms (p1 == 0.5) and pool stats show zero leaked slots/segments!
        CHECK(engine.IsAlive(h1));
        CHECK_NEAR(bridge.FindSlot(30, 1, 1)->composedValue.c[0], 0.5, 1e-5);
        CHECK(engine.Stats().liveRoots == 1);
        CHECK(engine.Stats().liveSegments == 2);
        CHECK(engine.Stats().liveBindings == 2);

        // Even Replace policy against full pool MUST fail atomically without killing h1!
        TweenSequencePlan replaceSeq(alloc.Context());
        CHECK(replaceSeq.Append(TweenSegmentSpec::FromTo(p1, PropertyValue::Scalar(5.0f), PropertyValue::Scalar(6.0f),
                                                         MillisecondsToNs(50)))
                  .IsOk());
        CHECK(replaceSeq.Seal().IsOk());
        SubmitOptions replaceOpt{};
        replaceOpt.conflictPolicy = ConflictPolicy::Replace;
        const auto t3 = engine.SubmitSequence(replaceSeq, replaceOpt);
        CHECK(t3.IsOk());
        clk.updateSequence = 3;
        clk.visualDtNs = MillisecondsToNs(50);
        CHECK(engine.Step(clk, bridge, nullptr).error.IsOk());
        CHECK(engine.Resolve(t3.Value()).status == ResolveStatus::Failed);
        CHECK(engine.Resolve(t3.Value()).error.code == ErrorCode::OutOfCapacity);
        CHECK(engine.IsAlive(h1));
        CHECK_NEAR(bridge.FindSlot(30, 1, 1)->composedValue.c[0], 1.0, 1e-5);

        engine.Shutdown();
    }
    CHECK(alloc.ActiveCount() == 0);
    CHECK(alloc.ActiveBytes() == 0);
}

} // namespace

int main() {
    TestCubicBezierEasing();
    TestLoopYoyoReverseSeekAndRedrawInvariance();
    TestNestedSequencesGroupsAndZeroHotLoopAllocs();
    TestCapacityCapsAtomicRollbackAndLeaks();

    printf("=== Wave 9 Tween Sequences Summary: failures=%d ===\n", g_failures);
    return g_failures == 0 ? 0 : 1;
}

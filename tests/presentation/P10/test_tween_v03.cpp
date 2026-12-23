#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <time.h>

#if defined(__EMSCRIPTEN__)
#include <emscripten.h>
#elif defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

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
        printf("[FAIL] line %d: %s (actual=%.9f expected=%.9f diff=%.9f eps=%.9f)\n",
               line, expr, actual, expected, diff, eps);
        ++g_failures;
    }
}

#define CHECK(expr) CheckCond((expr), #expr, __LINE__)
#define CHECK_NEAR(a, e, eps) CheckNear((a), (e), (eps), #a " ~= " #e, __LINE__)

[[nodiscard]] double NowMicroseconds() noexcept {
#if defined(__EMSCRIPTEN__)
    return emscripten_get_now() * 1000.0;
#elif defined(_WIN32)
    static LARGE_INTEGER freq{};
    if (freq.QuadPart == 0) {
        QueryPerformanceFrequency(&freq);
    }
    LARGE_INTEGER now{};
    QueryPerformanceCounter(&now);
    return (static_cast<double>(now.QuadPart) * 1000000.0) / static_cast<double>(freq.QuadPart);
#else
    return (static_cast<double>(clock()) * 1000000.0) / static_cast<double>(CLOCKS_PER_SEC);
#endif
}

struct MockPropertySlot {
    uint64_t entityRaw = 0;
    uint64_t componentKey = 0;
    uint32_t fieldId = 0;
    uint32_t layoutGen = 1;
    uint64_t activeLeaseGen = 1;
    PropertyValue absoluteBase{};
    PropertyValue composedValue{};
    uint64_t writeCount = 0;
    bool cleared = false;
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

    [[nodiscard]] ErrorCode ClearOverride(const PropertyBindingKey& binding) noexcept override {
        MockPropertySlot* s =
            FindSlot(binding.target.entityHandleRaw, binding.target.componentStableKey, binding.fieldId);
        if (s == nullptr) {
            return ErrorCode::NotFound;
        }
        s->cleared = true;
        return ErrorCode::Ok;
    }

    [[nodiscard]] uint64_t TotalWrites() const noexcept { return m_totalWrites; }

private:
    Array<MockPropertySlot> m_slots;
    uint64_t m_totalWrites = 0;
};

// Direct O(1)-indexed bridge for 1,000 / 10,000 tween steady-state benchmarks.
class IndexedBenchBridge final : public IPropertyBridge {
public:
    explicit IndexedBenchBridge(AllocatorContext alloc) noexcept : m_values(alloc), m_base(alloc) {}

    [[nodiscard]] bool Init(uint32_t count, bool recordWrites) noexcept {
        m_recordWrites = recordWrites;
        if (!m_values.Reserve(count) || !m_base.Reserve(count)) {
            return false;
        }
        for (uint32_t i = 0; i < count; ++i) {
            (void)m_values.TryPushBack(0.0f);
            (void)m_base.TryPushBack(0.0f);
        }
        m_writeOps = 0;
        return true;
    }

    [[nodiscard]] ErrorCode ValidateTarget(const PropertyBindingKey& binding) const noexcept override {
        const uint64_t idx = binding.target.entityHandleRaw - 1u;
        return (idx < m_values.Size() && binding.target.leaseGeneration == 1u) ? ErrorCode::Ok : ErrorCode::StaleLease;
    }

    [[nodiscard]] ErrorCode ReadAbsolute(const PropertyBindingKey& binding,
                                         PropertyValue& outValue) const noexcept override {
        const uint64_t idx = binding.target.entityHandleRaw - 1u;
        if (idx >= m_base.Size()) {
            return ErrorCode::StaleLease;
        }
        outValue = PropertyValue::Scalar(m_base[static_cast<size_t>(idx)]);
        return ErrorCode::Ok;
    }

    [[nodiscard]] ErrorCode ApplyWrites(Span<const PropertyWriteItem> writes) noexcept override {
        if (!m_recordWrites) {
            m_writeOps += writes.Size();
            return ErrorCode::Ok;
        }
        for (size_t i = 0; i < writes.Size(); ++i) {
            const uint64_t idx = writes[i].binding.target.entityHandleRaw - 1u;
            if (idx < m_values.Size()) {
                m_values[static_cast<size_t>(idx)] = writes[i].value.c[0];
                if (writes[i].writesAbsolute) {
                    m_base[static_cast<size_t>(idx)] = writes[i].absoluteBase.c[0];
                }
            }
        }
        m_writeOps += writes.Size();
        return ErrorCode::Ok;
    }

    [[nodiscard]] uint64_t WriteOps() const noexcept { return m_writeOps; }
    [[nodiscard]] float ValueAt(size_t i) const noexcept { return m_values[i]; }

private:
    Array<float> m_values;
    Array<float> m_base;
    uint64_t m_writeOps = 0;
    bool m_recordWrites = true;
};

class RecordingSink final : public INotificationSink {
public:
    explicit RecordingSink(AllocatorContext alloc) noexcept : events(alloc) {}
    [[nodiscard]] bool Reserve(size_t cap) noexcept { return events.Reserve(cap); }

    [[nodiscard]] ErrorCode OnTweenNotification(const NotificationEvent& ev) noexcept override {
        (void)events.TryPushBack(ev);
        return ErrorCode::Ok;
    }

    [[nodiscard]] uint32_t CountTag(uint64_t tag) const noexcept {
        uint32_t c = 0;
        for (size_t i = 0; i < events.Size(); ++i) {
            if (events[i].callbackTag == tag) {
                ++c;
            }
        }
        return c;
    }

    Array<NotificationEvent> events;
};

// ============================================================================
// T01: V03 World vs UI Unscaled Time Domains + Redraw/Multi-Viewport Guard
// ============================================================================
void TestV03TimeDomains() {
    printf("--- T01: V03 World vs UI Unscaled Time Domains ---\n");
    HeapAllocator alloc;
    {
    MockPropertyBridge bridge(alloc.Context());
    CHECK(bridge.Reserve(8));
    RecordingSink sink(alloc.Context());
    CHECK(sink.Reserve(32));

    const PropertyBindingKey worldProp =
        bridge.RegisterProperty(100, 1, 1, PropertyValueType::Scalar, 0x1u, PropertyValue::Scalar(0.0f));
    const PropertyBindingKey uiProp = bridge.RegisterProperty(
        200, 2, 1, PropertyValueType::Scalar, 0x1u, PropertyValue::Scalar(0.0f), ToFlagBits(PropertyFlags::Clamped01));

    TweenEngine engine;
    TweenEngineConfig cfg{};
    cfg.maxRoots = 16;
    cfg.maxSegments = 32;
    cfg.maxBindings = 32;
    cfg.maxNotificationsPerStep = 32;
    cfg.maxWritesPerStep = 32;
    CHECK(engine.Initialize(cfg, alloc.Context()).IsOk());

    PlanLimits limits{};
    TweenPlan worldPlan(alloc.Context());
    {
        TweenPlanBuilder b(alloc.Context(), TimeDomain::WorldVisual, LoopMode::Once, 1);
        CHECK(b.Append(TweenSegmentSpec::FromTo(worldProp, PropertyValue::Scalar(0.0f), PropertyValue::Scalar(10.0f),
                                                MillisecondsToNs(100), EaseType::Linear))
                  .IsOk());
        CHECK(b.Seal(limits, worldPlan).IsOk());
    }

    TweenPlan uiPlan(alloc.Context());
    {
        TweenPlanBuilder b(alloc.Context(), TimeDomain::UiUnscaled, LoopMode::Once, 1);
        CHECK(b.Append(TweenSegmentSpec::FromTo(uiProp, PropertyValue::Scalar(0.0f), PropertyValue::Scalar(1.0f),
                                                MillisecondsToNs(100), EaseType::Linear))
                  .IsOk());
        CHECK(b.Seal(limits, uiPlan).IsOk());
    }

    constexpr uint64_t kWorldStart = 1001;
    constexpr uint64_t kWorldComplete = 1002;
    constexpr uint64_t kUiStart = 2001;
    constexpr uint64_t kUiComplete = 2002;

    SubmitOptions worldOpt{};
    worldOpt.onStartTag = kWorldStart;
    worldOpt.onCompleteTag = kWorldComplete;
    const auto wTicket = engine.Submit(worldPlan, worldOpt);
    CHECK(wTicket.IsOk());

    SubmitOptions uiOpt{};
    uiOpt.onStartTag = kUiStart;
    uiOpt.onCompleteTag = kUiComplete;
    const auto uTicket = engine.Submit(uiPlan, uiOpt);
    CHECK(uTicket.IsOk());

    // Before commit: ticket must be Pending.
    CHECK(engine.Resolve(wTicket.Value()).status == ResolveStatus::Pending);

    // Step 1: Activate at t=0.
    StepClock clk{};
    clk.updateSequence = 1;
    clk.visualDtNs = 0;
    clk.uiUnscaledDtNs = 0;
    const StepReport r1 = engine.Step(clk, bridge, &sink);
    CHECK(r1.error.IsOk());
    CHECK(engine.Resolve(wTicket.Value()).status == ResolveStatus::Succeeded);
    CHECK(engine.Resolve(uTicket.Value()).status == ResolveStatus::Succeeded);
    CHECK_NEAR(bridge.FindSlot(100, 1, 1)->composedValue.c[0], 0.0, 1e-6);
    CHECK_NEAR(bridge.FindSlot(200, 2, 1)->composedValue.c[0], 0.0, 1e-6);
    CHECK(sink.CountTag(kWorldStart) == 1);
    CHECK(sink.CountTag(kUiStart) == 1);

    // Step 2: Advance 40 ms on both domains.
    clk.updateSequence = 2;
    clk.visualDtNs = MillisecondsToNs(40);
    clk.uiUnscaledDtNs = MillisecondsToNs(40);
    const StepReport r2 = engine.Step(clk, bridge, &sink);
    CHECK(r2.error.IsOk());
    CHECK_NEAR(bridge.FindSlot(100, 1, 1)->composedValue.c[0], 4.0, 1e-6);
    CHECK_NEAR(bridge.FindSlot(200, 2, 1)->composedValue.c[0], 0.4, 1e-6);
    CHECK(sink.CountTag(kWorldComplete) == 0);
    CHECK(sink.CountTag(kUiComplete) == 0);

    // Redraw / dual-viewport check with same updateSequence=2: MUST NOT advance or emit again!
    const StepReport r2Dup = engine.Step(clk, bridge, &sink);
    CHECK(r2Dup.error.IsOk());
    CHECK(r2Dup.skippedDuplicateSequence);
    CHECK(r2Dup.emittedNotifications == 0);
    CHECK_NEAR(bridge.FindSlot(100, 1, 1)->composedValue.c[0], 4.0, 1e-6);
    CHECK_NEAR(bridge.FindSlot(200, 2, 1)->composedValue.c[0], 0.4, 1e-6);

    // Step 3: Pause world for 60 ms while UI unscaled continues 60 ms.
    clk.updateSequence = 3;
    clk.worldPaused = true;
    clk.visualDtNs = MillisecondsToNs(60); // Must be ignored because worldPaused == true!
    clk.uiUnscaledDtNs = MillisecondsToNs(60);
    const StepReport r3 = engine.Step(clk, bridge, &sink);
    CHECK(r3.error.IsOk());
    // V03 exact assertion: pause end values 4 & 1!
    CHECK_NEAR(bridge.FindSlot(100, 1, 1)->composedValue.c[0], 4.0, 1e-6);
    CHECK_NEAR(bridge.FindSlot(200, 2, 1)->composedValue.c[0], 1.0, 1e-6);
    CHECK(sink.CountTag(kWorldComplete) == 0);
    CHECK(sink.CountTag(kUiComplete) == 1);

    // Step 4: Resume world (no catch-up!) and advance 60 ms.
    clk.updateSequence = 4;
    clk.worldPaused = false;
    clk.visualDtNs = MillisecondsToNs(60);
    clk.uiUnscaledDtNs = MillisecondsToNs(60);
    const StepReport r4 = engine.Step(clk, bridge, &sink);
    CHECK(r4.error.IsOk());
    // V03 exact assertion: resumed world == 10, UI == 1, each completed exactly ONCE!
    CHECK_NEAR(bridge.FindSlot(100, 1, 1)->composedValue.c[0], 10.0, 1e-6);
    CHECK_NEAR(bridge.FindSlot(200, 2, 1)->composedValue.c[0], 1.0, 1e-6);
    CHECK(sink.CountTag(kWorldComplete) == 1);
    CHECK(sink.CountTag(kUiComplete) == 1);
    CHECK(engine.Stats().liveRoots == 0);

    // Even a double subtraction can erase a small but representable endpoint.
    TweenPlan scaled(alloc.Context());
    TweenPlanBuilder linear(alloc.Context(), TimeDomain::WorldVisual, LoopMode::Once, 1);
    CHECK(linear.Append(TweenSegmentSpec::FromTo(worldProp, PropertyValue::Scalar(0x1p100f),
                                                  PropertyValue::Scalar(1.0f), MillisecondsToNs(20),
                                                  EaseType::Linear)).IsOk());
    CHECK(linear.Seal(limits, scaled).IsOk());
    CHECK(engine.Submit(scaled, {}).IsOk());
    clk.updateSequence = 5;
    clk.visualDtNs = 0;
    CHECK(engine.Step(clk, bridge, &sink).error.IsOk());
    CHECK(bridge.FindSlot(100, 1, 1)->composedValue.c[0] == 0x1p100f);
    clk.updateSequence = 6;
    clk.visualDtNs = MillisecondsToNs(20);
    CHECK(engine.Step(clk, bridge, &sink).error.IsOk());
    CHECK(bridge.FindSlot(100, 1, 1)->composedValue.c[0] == 1.0f);
    CHECK(engine.Stats().liveRoots == 0);

    // Verify P05 WorldTimeObservation integer time-unit alignment (1,440,000,000 units/s -> exact ns).
    StepClock p05Clk{};
    CHECK(StepClock::FromP05Observation(1, 1, 99, 40 * INT64_C(1440000), 60 * INT64_C(1440000), true, false, false,
                                        p05Clk));
    CHECK(p05Clk.visualDtNs == MillisecondsToNs(40));
    CHECK(p05Clk.uiUnscaledDtNs == MillisecondsToNs(60));
    CHECK(p05Clk.worldPaused);
    CHECK(!p05Clk.uiPaused);
    CHECK(!p05Clk.isRedrawOnly);
    StepClock p05Redraw{};
    CHECK(StepClock::FromP05Observation(1, 1, 100, 0, 0, false, false, true, p05Redraw));
    CHECK(p05Redraw.isRedrawOnly);
    const StepReport rRedraw = engine.Step(p05Redraw, bridge, &sink);
    CHECK(rRedraw.error.IsOk() && rRedraw.skippedDuplicateSequence);

    engine.Shutdown();
    }
    CHECK(alloc.ActiveCount() == 0);
    CHECK(alloc.ActiveBytes() == 0);
}

// ============================================================================
// T02: V03 & tween.md §2 Parallel 100/150ms + 60ms Insert at 120ms -> Tail at 180ms
// ============================================================================
void TestV03SequenceInsertTimeline() {
    printf("--- T02: V03 Sequence / Parallel / Insert Timeline (100/150/120+60->180ms) ---\n");
    HeapAllocator alloc;
    {
    MockPropertyBridge bridge(alloc.Context());
    CHECK(bridge.Reserve(8));
    RecordingSink sink(alloc.Context());
    CHECK(sink.Reserve(32));

    const PropertyBindingKey offsetX =
        bridge.RegisterProperty(10, 1, 1, PropertyValueType::Scalar, 0x1u, PropertyValue::Scalar(0.0f));
    const PropertyBindingKey opacity = bridge.RegisterProperty(
        10, 1, 2, PropertyValueType::Scalar, 0x1u, PropertyValue::Scalar(1.0f), ToFlagBits(PropertyFlags::Clamped01));
    const PropertyBindingKey flash =
        bridge.RegisterProperty(10, 1, 3, PropertyValueType::Scalar, 0x1u, PropertyValue::Scalar(0.0f));

    constexpr uint64_t kEventA = 5001;
    constexpr uint64_t kEventB = 5002;

    PlanLimits limits{};
    TweenPlan seqPlan(alloc.Context());
    {
        TweenPlanBuilder seq(alloc.Context(), TimeDomain::WorldVisual, LoopMode::Once, 1);
        CHECK(seq.Append(TweenSegmentSpec::FromTo(offsetX, PropertyValue::Scalar(0.0f), PropertyValue::Scalar(10.0f),
                                                  MillisecondsToNs(100), EaseType::Linear))
                  .IsOk());
        CHECK(seq.Join(TweenSegmentSpec::FromTo(opacity, PropertyValue::Scalar(1.0f), PropertyValue::Scalar(0.4f),
                                                MillisecondsToNs(150), EaseType::Linear))
                  .IsOk());
        CHECK(seq.Insert(MillisecondsToNs(120),
                         TweenSegmentSpec::FromTo(flash, PropertyValue::Scalar(0.0f), PropertyValue::Scalar(1.0f),
                                                  MillisecondsToNs(60), EaseType::Linear))
                  .IsOk());
        CHECK(seq.At(MillisecondsToNs(150), kEventA).IsOk());
        CHECK(seq.Append(TweenSegmentSpec::To(flash, PropertyValue::Scalar(0.0f), MillisecondsToNs(20),
                                              EaseType::Linear))
                  .IsOk());
        CHECK(seq.Seal(limits, seqPlan).IsOk());
    }

    // Verify compiled timeline exact math: tail segment starts at 180 ms, root length is 200 ms!
    CHECK(seqPlan.singleDurationNs == MillisecondsToNs(200));
    bool foundTailAt180 = false;
    for (size_t i = 0; i < seqPlan.segments.Size(); ++i) {
        if (seqPlan.segments[i].binding.fieldId == 3 && seqPlan.segments[i].kind == SegmentKind::To) {
            CHECK(seqPlan.segments[i].startNs == MillisecondsToNs(180));
            CHECK(seqPlan.segments[i].endNs == MillisecondsToNs(200));
            foundTailAt180 = true;
        }
    }
    CHECK(foundTailAt180);

    TweenEngine engine;
    TweenEngineConfig cfg{};
    cfg.maxRoots = 16;
    cfg.maxSegments = 32;
    cfg.maxBindings = 32;
    cfg.maxNotificationsPerStep = 32;
    cfg.maxWritesPerStep = 32;
    CHECK(engine.Initialize(cfg, alloc.Context()).IsOk());

    SubmitOptions opt{};
    opt.onCompleteTag = kEventB;
    const auto ticket = engine.Submit(seqPlan, opt);
    CHECK(ticket.IsOk());

    StepClock clk{};
    // Activate
    clk.updateSequence = 1;
    CHECK(engine.Step(clk, bridge, &sink).error.IsOk());

    // Step to 150 ms: offsetX=10, opacity=0.4, flash=0.5, 1x eventA, 0x eventB
    clk.updateSequence = 2;
    clk.visualDtNs = MillisecondsToNs(150);
    CHECK(engine.Step(clk, bridge, &sink).error.IsOk());
    CHECK_NEAR(bridge.FindSlot(10, 1, 1)->composedValue.c[0], 10.0, 1e-6);
    CHECK_NEAR(bridge.FindSlot(10, 1, 2)->composedValue.c[0], 0.4, 1e-6);
    CHECK_NEAR(bridge.FindSlot(10, 1, 3)->composedValue.c[0], 0.5, 1e-6);
    CHECK(sink.CountTag(kEventA) == 1);
    CHECK(sink.CountTag(kEventB) == 0);

    // Step +40 ms -> 190 ms: flash returns to 0.5
    clk.updateSequence = 3;
    clk.visualDtNs = MillisecondsToNs(40);
    CHECK(engine.Step(clk, bridge, &sink).error.IsOk());
    CHECK_NEAR(bridge.FindSlot(10, 1, 3)->composedValue.c[0], 0.5, 1e-6);
    CHECK(sink.CountTag(kEventB) == 0);

    // Step +10 ms -> 200 ms: flash == 0.0, eventB fires once
    clk.updateSequence = 4;
    clk.visualDtNs = MillisecondsToNs(10);
    CHECK(engine.Step(clk, bridge, &sink).error.IsOk());
    CHECK_NEAR(bridge.FindSlot(10, 1, 3)->composedValue.c[0], 0.0, 1e-6);
    CHECK(sink.CountTag(kEventA) == 1);
    CHECK(sink.CountTag(kEventB) == 1);

    // Direct Seek to 190 ms on fresh submission must also produce flash == 0.5 and 0 callbacks!
    sink.events.Clear();
    const auto ticket2 = engine.Submit(seqPlan, opt);
    CHECK(ticket2.IsOk());
    clk.updateSequence = 5;
    clk.visualDtNs = 0;
    CHECK(engine.Step(clk, bridge, &sink).error.IsOk());
    const TweenHandle h2 = engine.Resolve(ticket2.Value()).handle;
    CHECK(h2.IsValid());
    CHECK(engine.Seek(h2, MillisecondsToNs(190)).IsOk());
    clk.updateSequence = 6;
    clk.visualDtNs = 0;
    CHECK(engine.Step(clk, bridge, &sink).error.IsOk());
    CHECK_NEAR(bridge.FindSlot(10, 1, 3)->composedValue.c[0], 0.5, 1e-6);
    CHECK(sink.events.IsEmpty()); // Seek emits ZERO callbacks!

    engine.Shutdown();
    }
    CHECK(alloc.ActiveCount() == 0);
    CHECK(alloc.ActiveBytes() == 0);
}

// ============================================================================
// T03: Four Loop Modes (Restart / Yoyo / Rewind / Incremental) & Invalid Plans
// ============================================================================
void TestFourLoopModesAndValidation() {
    printf("--- T03: Four Loop Modes & Plan Validation ---\n");
    HeapAllocator alloc;
    {
    MockPropertyBridge bridge(alloc.Context());
    CHECK(bridge.Reserve(16));
    RecordingSink sink(alloc.Context());
    CHECK(sink.Reserve(32));

    TweenEngine engine;
    TweenEngineConfig cfg{};
    cfg.maxRoots = 32;
    cfg.maxSegments = 64;
    cfg.maxBindings = 64;
    CHECK(engine.Initialize(cfg, alloc.Context()).IsOk());

    PlanLimits limits{};
    auto runModeAt = [&](uint64_t entityId, LoopMode mode, TimeNs sampleAtNs) -> float {
        const PropertyBindingKey key =
            bridge.RegisterProperty(entityId, 1, 1, PropertyValueType::Scalar, 0x1u, PropertyValue::Scalar(0.0f));
        TweenPlan plan(alloc.Context());
        TweenPlanBuilder b(alloc.Context(), TimeDomain::WorldVisual, mode, 3);
        CHECK(b.Append(TweenSegmentSpec::FromTo(key, PropertyValue::Scalar(0.0f), PropertyValue::Scalar(10.0f),
                                                MillisecondsToNs(100), EaseType::InQuad))
                  .IsOk());
        CHECK(b.Seal(limits, plan).IsOk());
        const auto t = engine.Submit(plan, SubmitOptions{});
        CHECK(t.IsOk());
        StepClock clk{};
        clk.updateSequence = entityId * 10u + 1u;
        CHECK(engine.Step(clk, bridge, &sink).error.IsOk());
        clk.updateSequence = entityId * 10u + 2u;
        clk.visualDtNs = sampleAtNs;
        CHECK(engine.Step(clk, bridge, &sink).error.IsOk());
        const float val = bridge.FindSlot(entityId, 1, 1)->composedValue.c[0];
        CHECK(engine.Stop(engine.Resolve(t.Value()).handle).IsOk());
        clk.updateSequence = entityId * 10u + 3u;
        clk.visualDtNs = 0;
        CHECK(engine.Step(clk, bridge, &sink).error.IsOk());
        return val;
    };

    // Exact tween.md §4 table at 150 ms (InQuad, 0->10, D=100ms):
    CHECK_NEAR(runModeAt(1, LoopMode::Restart, MillisecondsToNs(150)), 2.5, 1e-6);
    CHECK_NEAR(runModeAt(2, LoopMode::Yoyo, MillisecondsToNs(150)), 7.5, 1e-6);
    CHECK_NEAR(runModeAt(3, LoopMode::Rewind, MillisecondsToNs(150)), 2.5, 1e-6);
    CHECK_NEAR(runModeAt(4, LoopMode::Incremental, MillisecondsToNs(150)), 12.5, 1e-6);

    // Asymmetric sample at 125 ms cleanly separates Yoyo vs Rewind:
    // Yoyo: 10 + (0 - 10) * 0.25^2 = 9.375; Rewind: 0 + 10 * (1 - 0.25)^2 = 5.625.
    CHECK_NEAR(runModeAt(5, LoopMode::Yoyo, MillisecondsToNs(125)), 9.375, 1e-6);
    CHECK_NEAR(runModeAt(6, LoopMode::Rewind, MillisecondsToNs(125)), 5.625, 1e-6);

    // Zero-duration single activates directly to end value, fires OnStart & OnComplete once.
    {
        const PropertyBindingKey zp =
            bridge.RegisterProperty(7, 1, 1, PropertyValueType::Scalar, 0x1u, PropertyValue::Scalar(1.0f));
        TweenPlan plan(alloc.Context());
        TweenPlanBuilder b(alloc.Context(), TimeDomain::WorldVisual, LoopMode::Once, 1);
        CHECK(b.Append(TweenSegmentSpec::FromTo(zp, PropertyValue::Scalar(1.0f), PropertyValue::Scalar(42.0f), 0))
                  .IsOk());
        CHECK(b.Seal(limits, plan).IsOk());
        SubmitOptions opt{};
        opt.onStartTag = 701;
        opt.onCompleteTag = 702;
        CHECK(engine.Submit(plan, opt).IsOk());
        StepClock clk{};
        clk.updateSequence = 900;
        CHECK(engine.Step(clk, bridge, &sink).error.IsOk());
        CHECK_NEAR(bridge.FindSlot(7, 1, 1)->composedValue.c[0], 42.0, 1e-6);
        CHECK(sink.CountTag(701) == 1);
        CHECK(sink.CountTag(702) == 1);
    }

    // Negative validation checks:
    const PropertyBindingKey pColor =
        bridge.RegisterProperty(8, 1, 1, PropertyValueType::ColorLinear, 0xFu, PropertyValue::ColorLinear(0, 0, 0, 1));
    const PropertyBindingKey pClamped = bridge.RegisterProperty(
        8, 1, 2, PropertyValueType::Scalar, 0x1u, PropertyValue::Scalar(0.0f), ToFlagBits(PropertyFlags::Clamped01));
    const PropertyBindingKey pScalar =
        bridge.RegisterProperty(8, 1, 3, PropertyValueType::Scalar, 0x1u, PropertyValue::Scalar(0.0f));

    // Zero-duration repeat rejected.
    {
        TweenPlan out(alloc.Context());
        TweenPlanBuilder b(alloc.Context(), TimeDomain::WorldVisual, LoopMode::Restart, 2);
        CHECK(b.Append(TweenSegmentSpec::FromTo(pScalar, PropertyValue::Scalar(0), PropertyValue::Scalar(1), 0)).IsOk());
        CHECK(b.Seal(limits, out).Code() == ErrorCode::InvalidArgument);
    }
    // Incremental on ColorLinear / Clamped01 / infinite rejected.
    {
        TweenPlan out(alloc.Context());
        TweenPlanBuilder b(alloc.Context(), TimeDomain::WorldVisual, LoopMode::Incremental, 2);
        CHECK(b.Append(TweenSegmentSpec::FromTo(pColor, PropertyValue::ColorLinear(0, 0, 0, 1),
                                                PropertyValue::ColorLinear(1, 1, 1, 1), MillisecondsToNs(50)))
                  .IsOk());
        CHECK(b.Seal(limits, out).Code() == ErrorCode::InvalidArgument);
    }
    {
        TweenPlan out(alloc.Context());
        TweenPlanBuilder b(alloc.Context(), TimeDomain::WorldVisual, LoopMode::Incremental, 2);
        CHECK(b.Append(TweenSegmentSpec::FromTo(pClamped, PropertyValue::Scalar(0), PropertyValue::Scalar(1),
                                                MillisecondsToNs(50)))
                  .IsOk());
        CHECK(b.Seal(limits, out).Code() == ErrorCode::InvalidArgument);
    }
    {
        TweenPlan out(alloc.Context());
        TweenPlanBuilder b(alloc.Context(), TimeDomain::WorldVisual, LoopMode::Incremental, 0);
        CHECK(b.Append(TweenSegmentSpec::FromTo(pScalar, PropertyValue::Scalar(0), PropertyValue::Scalar(1),
                                                MillisecondsToNs(50)))
                  .IsOk());
        CHECK(b.Seal(limits, out).Code() == ErrorCode::InvalidArgument);
    }
    // Negative duration & NaN rejected.
    {
        TweenPlanBuilder b(alloc.Context(), TimeDomain::WorldVisual, LoopMode::Once, 1);
        CHECK(b.Append(TweenSegmentSpec::FromTo(pScalar, PropertyValue::Scalar(0), PropertyValue::Scalar(1), -1))
                  .Code() == ErrorCode::InvalidArgument);
        CHECK(b.Append(TweenSegmentSpec::FromTo(pScalar, PropertyValue::Scalar(NAN), PropertyValue::Scalar(1),
                                                MillisecondsToNs(10)))
                  .Code() == ErrorCode::InvalidArgument);
    }
    // Self-attach cycle & double-attach subsequence rejected.
    {
        TweenPlanBuilder parent(alloc.Context(), TimeDomain::WorldVisual, LoopMode::Once, 1);
        TweenPlanBuilder child(alloc.Context(), TimeDomain::WorldVisual, LoopMode::Once, 1);
        CHECK(child.Append(TweenSegmentSpec::FromTo(pScalar, PropertyValue::Scalar(0), PropertyValue::Scalar(1),
                                                    MillisecondsToNs(10)))
                  .IsOk());
        CHECK(parent.AppendSubsequence(parent, limits).Code() == ErrorCode::CyclicDependency);
        CHECK(parent.AppendSubsequence(child, limits).IsOk());
        CHECK(parent.AppendSubsequence(child, limits).Code() == ErrorCode::InvalidState);
    }
    // Intra-root overlapping writes on same channel rejected.
    {
        TweenPlan out(alloc.Context());
        TweenPlanBuilder b(alloc.Context(), TimeDomain::WorldVisual, LoopMode::Once, 1);
        CHECK(b.Append(TweenSegmentSpec::FromTo(pScalar, PropertyValue::Scalar(0), PropertyValue::Scalar(1),
                                                MillisecondsToNs(100)))
                  .IsOk());
        CHECK(b.Insert(MillisecondsToNs(50),
                       TweenSegmentSpec::FromTo(pScalar, PropertyValue::Scalar(1), PropertyValue::Scalar(2),
                                                MillisecondsToNs(100)))
                  .IsOk());
        CHECK(b.Seal(limits, out).Code() == ErrorCode::AlreadyExists);
    }
    // Complete() on infinite root rejected.
    {
        TweenPlan infPlan(alloc.Context());
        TweenPlanBuilder b(alloc.Context(), TimeDomain::WorldVisual, LoopMode::Restart, 0);
        CHECK(b.Append(TweenSegmentSpec::FromTo(pScalar, PropertyValue::Scalar(0), PropertyValue::Scalar(1),
                                                MillisecondsToNs(100)))
                  .IsOk());
        CHECK(b.Seal(limits, infPlan).IsOk());
        const auto t = engine.Submit(infPlan, SubmitOptions{});
        CHECK(t.IsOk());
        StepClock clk{};
        clk.updateSequence = 950;
        CHECK(engine.Step(clk, bridge, &sink).error.IsOk());
        const TweenHandle h = engine.Resolve(t.Value()).handle;
        CHECK(engine.Complete(h).Code() == ErrorCode::InvalidState);
    }

    engine.Shutdown();
    }
    CHECK(alloc.ActiveCount() == 0);
    CHECK(alloc.ActiveBytes() == 0);
}

// ============================================================================
// T04: Easing Endpoints, Shortest-Arc Half-Turn, Bezier/Jump/Punch/Shake
// ============================================================================
void TestEasingsAndPaths() {
    printf("--- T04: Easings, Half-Turn Rotation, Bezier, Jump, Punch, Shake ---\n");
    for (uint8_t e = static_cast<uint8_t>(EaseType::Linear); e <= static_cast<uint8_t>(EaseType::InOutBounce); ++e) {
        const EaseType ease = static_cast<EaseType>(e);
        CHECK(EvaluateEase(ease, 0.0) == 0.0);
        CHECK(EvaluateEase(ease, 1.0) == 1.0);
        const double mid = EvaluateEase(ease, 0.5);
        CHECK(isfinite(mid));
    }

    // Half-turn tie-break positive (+pi): 0 -> -pi at 0.5 => +pi/2.
    const float half = LerpAngleShortestArc(0.0f, static_cast<float>(-kEasePi), 0.5);
    CHECK_NEAR(half, kEaseHalfPi, 1e-5);

    // Jump parabola exact endpoints & apex.
    CHECK(EvaluateJumpOffset(10.0f, 0.0) == 0.0f);
    CHECK_NEAR(EvaluateJumpOffset(10.0f, 0.5), 10.0, 1e-6);
    CHECK(EvaluateJumpOffset(10.0f, 1.0) == 0.0f);

    // Punch & Shake exact 0 endpoints + Shake seek determinism.
    CHECK(EvaluatePunchOffset(Vec2(5.0f, 3.0f), 4.0f, 0.0).LengthSquared() == 0.0f);
    CHECK(EvaluatePunchOffset(Vec2(5.0f, 3.0f), 4.0f, 1.0).LengthSquared() == 0.0f);
    CHECK(EvaluateShakeOffset(Vec2(5.0f, 5.0f), 10, 424242, 0, 0.0).LengthSquared() == 0.0f);
    CHECK(EvaluateShakeOffset(Vec2(5.0f, 5.0f), 10, 424242, 0, 1.0).LengthSquared() == 0.0f);
    const Vec2 sA = EvaluateShakeOffset(Vec2(5.0f, 5.0f), 10, 424242, 0, 0.37);
    const Vec2 sB = EvaluateShakeOffset(Vec2(5.0f, 5.0f), 10, 424242, 0, 0.37);
    CHECK(sA.x == sB.x && sA.y == sB.y);
}

// ============================================================================
// T05: Dense Pool Swap-Remove, Generation Reuse, Cross-Context & ListByTarget
// ============================================================================
void TestPoolSwapRemoveAndGenerations() {
    printf("--- T05: Dense Pool Swap-Remove, Generation Reuse & Cross-Context ---\n");
    HeapAllocator alloc;
    {
    MockPropertyBridge bridge(alloc.Context());
    CHECK(bridge.Reserve(8));
    RecordingSink sink(alloc.Context());
    CHECK(sink.Reserve(32));

    const PropertyBindingKey pA = bridge.RegisterProperty(1, 1, 1, PropertyValueType::Scalar, 0x1u, PropertyValue::Scalar(0));
    const PropertyBindingKey pB = bridge.RegisterProperty(2, 1, 1, PropertyValueType::Scalar, 0x1u, PropertyValue::Scalar(0));
    const PropertyBindingKey pC = bridge.RegisterProperty(3, 1, 1, PropertyValueType::Scalar, 0x1u, PropertyValue::Scalar(0));
    const PropertyBindingKey pD = bridge.RegisterProperty(4, 1, 1, PropertyValueType::Scalar, 0x1u, PropertyValue::Scalar(0));

    TweenEngine engine;
    TweenEngineConfig cfg{};
    cfg.sessionId = 7;
    cfg.worldKey = 99;
    cfg.maxRoots = 3; // Exactly 3 slots so D MUST reuse B's slot!
    cfg.maxSegments = 16;
    cfg.maxBindings = 16;
    CHECK(engine.Initialize(cfg, alloc.Context()).IsOk());

    auto makeSimplePlan = [&](PropertyBindingKey k) -> TweenPlan {
        TweenPlan plan(alloc.Context());
        TweenPlanBuilder b(alloc.Context(), TimeDomain::WorldVisual, LoopMode::Once, 1);
        CHECK(b.Append(TweenSegmentSpec::FromTo(k, PropertyValue::Scalar(0), PropertyValue::Scalar(10),
                                                MillisecondsToNs(100)))
                  .IsOk());
        CHECK(b.Seal(PlanLimits{}, plan).IsOk());
        return plan;
    };

    const TweenPlan planA = makeSimplePlan(pA);
    const TweenPlan planB = makeSimplePlan(pB);
    const TweenPlan planC = makeSimplePlan(pC);
    const TweenPlan planD = makeSimplePlan(pD);

    SubmitOptions scopedOpt{};
    scopedOpt.scopeId = 777;
    const auto tA = engine.Submit(planA, scopedOpt);
    const auto tB = engine.Submit(planB, scopedOpt);
    const auto tC = engine.Submit(planC, scopedOpt);
    CHECK(tA.IsOk() && tB.IsOk() && tC.IsOk());

    StepClock clk{};
    clk.sessionId = 7;
    clk.worldKey = 99;
    clk.updateSequence = 1;
    CHECK(engine.Step(clk, bridge, &sink).error.IsOk());

    const TweenHandle hA = engine.Resolve(tA.Value()).handle;
    const TweenHandle hB = engine.Resolve(tB.Value()).handle;
    const TweenHandle hC = engine.Resolve(tC.Value()).handle;
    CHECK(hA.IsValid() && hB.IsValid() && hC.IsValid());

    // Undersized ListByScope reports required=3 and leaves buffer untouched.
    TweenHandle smallBuf[2]{};
    uint32_t req = 0;
    const auto listFail = engine.ListByScope(777, Span<TweenHandle>(smallBuf, 2), req);
    CHECK(listFail.Code() == ErrorCode::BufferTooSmall);
    CHECK(req == 3);
    CHECK(!smallBuf[0].IsValid());

    // Remove B -> C moves into B's dense slot and remains controllable!
    CHECK(engine.Stop(hB).IsOk());
    clk.updateSequence = 2;
    clk.visualDtNs = MillisecondsToNs(20);
    CHECK(engine.Step(clk, bridge, &sink).error.IsOk());
    CHECK(!engine.IsAlive(hB));
    CHECK(engine.IsAlive(hC));
    CHECK(engine.Pause(hC).IsOk());

    // D enters pool and reuses B's slot with incremented generation!
    const auto tD = engine.Submit(planD, scopedOpt);
    CHECK(tD.IsOk());
    clk.updateSequence = 3;
    clk.visualDtNs = MillisecondsToNs(20);
    CHECK(engine.Step(clk, bridge, &sink).error.IsOk());
    const TweenHandle hD = engine.Resolve(tD.Value()).handle;
    CHECK(hD.IsValid());
    CHECK(hD.slot == hB.slot);
    CHECK(hD.generation == hB.generation + 1u);

    // Old B handle operations MUST fail and MUST NOT affect D!
    CHECK(engine.Pause(hB).Code() == ErrorCode::InvalidHandle);
    CHECK(engine.Stop(hB).Code() == ErrorCode::InvalidHandle);
    CHECK(engine.Inspect(hB).Code() == ErrorCode::InvalidHandle);
    CHECK(engine.Inspect(hD).Value().state == TweenState::Active);
    // C was paused at 20ms -> stayed at value 2.0!
    CHECK(engine.Inspect(hC).Value().state == TweenState::Paused);
    CHECK_NEAR(bridge.FindSlot(3, 1, 1)->composedValue.c[0], 2.0, 1e-6);

    // Cross-world / cross-session handle rejected with CrossContext.
    TweenHandle foreign = hD;
    foreign.worldKey = 12345;
    CHECK(engine.Pause(foreign).Code() == ErrorCode::CrossContext);

    engine.Shutdown();
    }
    CHECK(alloc.ActiveCount() == 0);
    CHECK(alloc.ActiveBytes() == 0);
}

// ============================================================================
// T06: Channel Occupancy, Atomic Replace Failure & Order-Stable Additive
// ============================================================================
void TestConflictAtomicReplaceAndAdditive() {
    printf("--- T06: Channel Occupancy, Atomic Replace & Additive Order Stability ---\n");
    HeapAllocator alloc;
    {
    MockPropertyBridge bridge(alloc.Context());
    CHECK(bridge.Reserve(8));
    RecordingSink sink(alloc.Context());
    CHECK(sink.Reserve(32));

    // Vec2 property: X (0x1), XY (0x3).
    const PropertyBindingKey propX =
        bridge.RegisterProperty(50, 1, 1, PropertyValueType::Vec2, 0x1u, PropertyValue::Vec2Val(0.0f, 5.0f));
    PropertyBindingKey propXY = propX;
    propXY.channelMask = 0x3u;

    // Pool intentionally has maxRoots == 1 (1 slot short for atomic Replace!).
    TweenEngine tightEngine;
    TweenEngineConfig tightCfg{};
    tightCfg.maxRoots = 1;
    tightCfg.maxSegments = 8;
    tightCfg.maxBindings = 8;
    CHECK(tightEngine.Initialize(tightCfg, alloc.Context()).IsOk());

    TweenPlan planX(alloc.Context());
    {
        TweenPlanBuilder b(alloc.Context(), TimeDomain::WorldVisual, LoopMode::Once, 1);
        CHECK(b.Append(TweenSegmentSpec::FromTo(propX, PropertyValue::Vec2Val(0.0f, 0.0f),
                                                PropertyValue::Vec2Val(10.0f, 0.0f), MillisecondsToNs(100)))
                  .IsOk());
        CHECK(b.Seal(PlanLimits{}, planX).IsOk());
    }
    TweenPlan planXY(alloc.Context());
    {
        TweenPlanBuilder b(alloc.Context(), TimeDomain::WorldVisual, LoopMode::Once, 1);
        CHECK(b.Append(TweenSegmentSpec::To(propXY, PropertyValue::Vec2Val(20.0f, 25.0f), MillisecondsToNs(100)))
                  .IsOk());
        CHECK(b.Seal(PlanLimits{}, planXY).IsOk());
    }

    const auto tX = tightEngine.Submit(planX, SubmitOptions{});
    CHECK(tX.IsOk());
    StepClock clk{};
    clk.updateSequence = 1;
    CHECK(tightEngine.Step(clk, bridge, &sink).error.IsOk());
    clk.updateSequence = 2;
    clk.visualDtNs = MillisecondsToNs(30);
    CHECK(tightEngine.Step(clk, bridge, &sink).error.IsOk());
    CHECK_NEAR(bridge.FindSlot(50, 1, 1)->composedValue.c[0], 3.0, 1e-6);
    CHECK_NEAR(bridge.FindSlot(50, 1, 1)->composedValue.c[1], 5.0, 1e-6);

    // Attempt Replace XY when pool is 1 slot short -> MUST fail atomically, old X continues, Y unchanged!
    SubmitOptions repOpt{};
    repOpt.conflictPolicy = ConflictPolicy::Replace;
    const auto tRepFail = tightEngine.Submit(planXY, repOpt);
    CHECK(tRepFail.IsOk());
    clk.updateSequence = 3;
    clk.visualDtNs = MillisecondsToNs(20);
    CHECK(tightEngine.Step(clk, bridge, &sink).error.IsOk());
    CHECK(tightEngine.Resolve(tRepFail.Value()).status == ResolveStatus::Failed);
    CHECK(tightEngine.Resolve(tRepFail.Value()).error.code == ErrorCode::OutOfCapacity);
    // Old X advanced to 50ms -> 5.0, Y still untouched at 5.0!
    CHECK_NEAR(bridge.FindSlot(50, 1, 1)->composedValue.c[0], 5.0, 1e-6);
    CHECK_NEAR(bridge.FindSlot(50, 1, 1)->composedValue.c[1], 5.0, 1e-6);
    tightEngine.Shutdown();

    // Now with sufficient capacity (maxRoots == 4): default Reject returns AlreadyExists, Replace switches atomically!
    TweenEngine engine;
    TweenEngineConfig cfg{};
    cfg.maxRoots = 4;
    cfg.maxSegments = 16;
    cfg.maxBindings = 16;
    CHECK(engine.Initialize(cfg, alloc.Context()).IsOk());

    bridge.FindSlot(50, 1, 1)->absoluteBase = PropertyValue::Vec2Val(0.0f, 5.0f);
    bridge.FindSlot(50, 1, 1)->composedValue = PropertyValue::Vec2Val(0.0f, 5.0f);
    const auto t1 = engine.Submit(planX, SubmitOptions{});
    CHECK(t1.IsOk());
    clk.updateSequence = 1;
    clk.visualDtNs = 0;
    CHECK(engine.Step(clk, bridge, &sink).error.IsOk());
    clk.updateSequence = 2;
    clk.visualDtNs = MillisecondsToNs(40);
    CHECK(engine.Step(clk, bridge, &sink).error.IsOk());
    CHECK_NEAR(bridge.FindSlot(50, 1, 1)->composedValue.c[0], 4.0, 1e-6);

    // Default Reject conflict -> AlreadyExists.
    const auto tConflict = engine.Submit(planXY, SubmitOptions{});
    CHECK(tConflict.IsOk());
    clk.updateSequence = 3;
    clk.visualDtNs = 0;
    CHECK(engine.Step(clk, bridge, &sink).error.IsOk());
    CHECK(engine.Resolve(tConflict.Value()).status == ResolveStatus::Failed);
    CHECK(engine.Resolve(tConflict.Value()).error.code == ErrorCode::AlreadyExists);

    // Replace switches atomically: captures X=4.0, Y=5.0, retires old X!
    const auto tRepOk = engine.Submit(planXY, repOpt);
    CHECK(tRepOk.IsOk());
    clk.updateSequence = 4;
    clk.visualDtNs = 0;
    CHECK(engine.Step(clk, bridge, &sink).error.IsOk());
    CHECK(engine.Resolve(tRepOk.Value()).status == ResolveStatus::Succeeded);
    CHECK(!engine.IsAlive(engine.Resolve(t1.Value()).handle));

    clk.updateSequence = 5;
    clk.visualDtNs = MillisecondsToNs(50);
    CHECK(engine.Step(clk, bridge, &sink).error.IsOk());
    // Halfway from (4, 5) to (20, 25) => (12, 15)!
    CHECK_NEAR(bridge.FindSlot(50, 1, 1)->composedValue.c[0], 12.0, 1e-6);
    CHECK_NEAR(bridge.FindSlot(50, 1, 1)->composedValue.c[1], 15.0, 1e-6);

    // Additive stacking test (independent of compaction order).
    const PropertyBindingKey pAdd =
        bridge.RegisterProperty(60, 1, 1, PropertyValueType::Scalar, 0x1u, PropertyValue::Scalar(10.0f));
    TweenPlan addPlanA(alloc.Context());
    {
        TweenPlanBuilder b(alloc.Context(), TimeDomain::WorldVisual, LoopMode::Once, 1);
        CHECK(b.Append(TweenSegmentSpec::FromTo(pAdd, PropertyValue::Scalar(0.0f), PropertyValue::Scalar(2.0f),
                                                MillisecondsToNs(100)))
                  .IsOk());
        CHECK(b.Seal(PlanLimits{}, addPlanA).IsOk());
    }
    TweenPlan addPlanB(alloc.Context());
    {
        TweenPlanBuilder b(alloc.Context(), TimeDomain::WorldVisual, LoopMode::Once, 1);
        CHECK(b.Append(TweenSegmentSpec::FromTo(pAdd, PropertyValue::Scalar(0.0f), PropertyValue::Scalar(6.0f),
                                                MillisecondsToNs(100)))
                  .IsOk());
        CHECK(b.Seal(PlanLimits{}, addPlanB).IsOk());
    }
    SubmitOptions addOpt{};
    addOpt.conflictPolicy = ConflictPolicy::Additive;
    const auto tAddA = engine.Submit(addPlanA, addOpt);
    const auto tAddB = engine.Submit(addPlanB, addOpt);
    CHECK(tAddA.IsOk() && tAddB.IsOk());
    clk.updateSequence = 6;
    clk.visualDtNs = 0;
    CHECK(engine.Step(clk, bridge, &sink).error.IsOk());
    clk.updateSequence = 7;
    clk.visualDtNs = MillisecondsToNs(50);
    CHECK(engine.Step(clk, bridge, &sink).error.IsOk());
    // Base 10 + 1.0 (half of 2) + 3.0 (half of 6) == 14.0, while absoluteBase remains 10.0!
    CHECK_NEAR(bridge.FindSlot(60, 1, 1)->composedValue.c[0], 14.0, 1e-6);
    CHECK_NEAR(bridge.FindSlot(60, 1, 1)->absoluteBase.c[0], 10.0, 1e-6);

    // Pause B and stop A -> removing A removes ONLY A's +1.0 contribution (14.0 -> 13.0)!
    const TweenHandle hAddA = engine.Resolve(tAddA.Value()).handle;
    const TweenHandle hAddB = engine.Resolve(tAddB.Value()).handle;
    CHECK(engine.Pause(hAddB).IsOk());
    CHECK(engine.Stop(hAddA).IsOk());
    clk.updateSequence = 8;
    clk.visualDtNs = 0;
    CHECK(engine.Step(clk, bridge, &sink).error.IsOk());
    CHECK_NEAR(bridge.FindSlot(60, 1, 1)->composedValue.c[0], 13.0, 1e-6);
    CHECK_NEAR(bridge.FindSlot(60, 1, 1)->absoluteBase.c[0], 10.0, 1e-6);

    engine.Shutdown();
    }
    CHECK(alloc.ActiveCount() == 0);
    CHECK(alloc.ActiveBytes() == 0);
}

// ============================================================================
// T07: Notification OutOfCapacity Recovery, Re-entrancy & Stale Lease Drop
// ============================================================================
class ReentrantTestSink final : public INotificationSink {
public:
    ReentrantTestSink(TweenEngine* eng, const TweenPlan* spawnPlan, TargetKey targetToInvalidate,
                      AllocatorContext alloc) noexcept
        : m_engine(eng),
          m_spawnPlan(spawnPlan),
          m_invalidateOnTag(targetToInvalidate),
          receivedTags(alloc) {}

    [[nodiscard]] bool Reserve(size_t cap) noexcept { return receivedTags.Reserve(cap); }

    [[nodiscard]] ErrorCode OnTweenNotification(const NotificationEvent& ev) noexcept override {
        (void)receivedTags.TryPushBack(ev.callbackTag);
        if (ev.callbackTag == triggerTag) {
            // 1. Recursive Step() MUST fail with InvalidState!
            StepClock badClk{};
            badClk.updateSequence = 99999;
            recursiveStepError = m_engine->Step(badClk, *bridgePtr, this).error.code;

            // 2. Re-entrant Submit(C) goes into back queue (visible NEXT turn, NOT this turn).
            if (m_spawnPlan != nullptr) {
                const auto res = m_engine->Submit(*m_spawnPlan, SubmitOptions{});
                if (res.IsOk()) {
                    spawnedTicket = res.Value();
                }
            }
            // 3. Optionally invalidate target before eventB fires!
            if (invalidateTargetOnTrigger && m_invalidateOnTag.IsValid()) {
                m_engine->InvalidateTarget(m_invalidateOnTag);
            }
        }
        return ErrorCode::Ok;
    }

    TweenEngine* m_engine = nullptr;
    IPropertyBridge* bridgePtr = nullptr;
    const TweenPlan* m_spawnPlan = nullptr;
    TargetKey m_invalidateOnTag{};
    uint64_t triggerTag = 0;
    bool invalidateTargetOnTrigger = false;
    ErrorCode recursiveStepError = ErrorCode::Ok;
    RequestTicket spawnedTicket{};
    Array<uint64_t> receivedTags;
};

void TestNotificationPreflightReentrancyAndStaleLease() {
    printf("--- T07: Notification OutOfCapacity Recovery, Re-entrancy & Stale Lease Drop ---\n");
    HeapAllocator alloc;
    {
    MockPropertyBridge bridge(alloc.Context());
    CHECK(bridge.Reserve(8));

    const PropertyBindingKey flash =
        bridge.RegisterProperty(80, 1, 1, PropertyValueType::Scalar, 0x1u, PropertyValue::Scalar(0.0f));
    const PropertyBindingKey spawnTarget =
        bridge.RegisterProperty(81, 1, 1, PropertyValueType::Scalar, 0x1u, PropertyValue::Scalar(0.0f));

    constexpr uint64_t kEventA = 8001;
    constexpr uint64_t kEventB = 8002;

    TweenPlan seqPlan(alloc.Context());
    {
        TweenPlanBuilder seq(alloc.Context(), TimeDomain::WorldVisual, LoopMode::Once, 1);
        CHECK(seq.Insert(MillisecondsToNs(120),
                         TweenSegmentSpec::FromTo(flash, PropertyValue::Scalar(0.0f), PropertyValue::Scalar(1.0f),
                                                  MillisecondsToNs(60)))
                  .IsOk());
        CHECK(seq.At(MillisecondsToNs(150), kEventA).IsOk());
        CHECK(seq.Append(TweenSegmentSpec::To(flash, PropertyValue::Scalar(0.0f), MillisecondsToNs(20))).IsOk());
        CHECK(seq.Seal(PlanLimits{}, seqPlan).IsOk());
    }
    TweenPlan spawnPlan(alloc.Context());
    {
        TweenPlanBuilder b(alloc.Context(), TimeDomain::WorldVisual, LoopMode::Once, 1);
        CHECK(b.Append(TweenSegmentSpec::FromTo(spawnTarget, PropertyValue::Scalar(5.0f), PropertyValue::Scalar(15.0f),
                                                MillisecondsToNs(100)))
                  .IsOk());
        CHECK(b.Seal(PlanLimits{}, spawnPlan).IsOk());
    }

    TweenEngine engine;
    TweenEngineConfig cfg{};
    cfg.maxRoots = 16;
    cfg.maxSegments = 32;
    cfg.maxBindings = 32;
    cfg.maxNotificationsPerStep = 1; // Intentionally fits only 1 notification (needs 2: A & B)!
    CHECK(engine.Initialize(cfg, alloc.Context()).IsOk());

    ReentrantTestSink sink(&engine, &spawnPlan, flash.target, alloc.Context());
    sink.bridgePtr = &bridge;
    sink.triggerTag = kEventA;
    CHECK(sink.Reserve(16));

    SubmitOptions opt{};
    opt.onCompleteTag = kEventB;
    const auto tSeq = engine.Submit(seqPlan, opt);
    CHECK(tSeq.IsOk());

    StepClock clk{};
    clk.updateSequence = 1;
    CHECK(engine.Step(clk, bridge, &sink).error.IsOk());
    const TweenHandle hSeq = engine.Resolve(tSeq.Value()).handle;
    CHECK(hSeq.IsValid());

    // Step 200 ms in one shot with notification capacity == 1:
    // MUST return OutOfCapacity, requiredCapacity == 2, fire NEITHER A nor B, keep cursor == 0!
    clk.updateSequence = 2;
    clk.visualDtNs = MillisecondsToNs(200);
    const StepReport failRep = engine.Step(clk, bridge, &sink);
    CHECK(failRep.error.code == ErrorCode::OutOfCapacity);
    CHECK(failRep.requiredCapacity == 2);
    CHECK(sink.receivedTags.IsEmpty());
    CHECK(engine.Inspect(hSeq).Value().totalTimeNs == 0);
    CHECK_NEAR(bridge.FindSlot(80, 1, 1)->composedValue.c[0], 0.0, 1e-6);

    // Enlarge notification capacity and retry the EXACT same updateSequence=2 & 200 ms!
    CHECK(engine.ResizeNotificationCapacity(16).IsOk());
    const StepReport okRep = engine.Step(clk, bridge, &sink);
    CHECK(okRep.error.IsOk());
    CHECK(sink.receivedTags.Size() == 2);
    CHECK(sink.receivedTags[0] == kEventA);
    CHECK(sink.receivedTags[1] == kEventB);
    // Recursive Step inside eventA was rejected with InvalidState!
    CHECK(sink.recursiveStepError == ErrorCode::InvalidState);
    // Re-entrantly spawned tween C is Pending (not active during turn 2), activates on turn 3!
    CHECK(sink.spawnedTicket.IsValid());
    CHECK(engine.Resolve(sink.spawnedTicket).status == ResolveStatus::Pending);

    clk.updateSequence = 3;
    clk.visualDtNs = 0;
    CHECK(engine.Step(clk, bridge, &sink).error.IsOk());
    CHECK(engine.Resolve(sink.spawnedTicket).status == ResolveStatus::Succeeded);
    CHECK_NEAR(bridge.FindSlot(81, 1, 1)->composedValue.c[0], 5.0, 1e-6);

    // Now test target invalidation AFTER publish and BEFORE dispatch of eventB:
    sink.receivedTags.Clear();
    sink.invalidateTargetOnTrigger = true;
    const auto tSeq2 = engine.Submit(seqPlan, opt);
    CHECK(tSeq2.IsOk());
    clk.updateSequence = 4;
    clk.visualDtNs = 0;
    CHECK(engine.Step(clk, bridge, &sink).error.IsOk());
    clk.updateSequence = 5;
    clk.visualDtNs = MillisecondsToNs(200);
    const StepReport dropRep = engine.Step(clk, bridge, &sink);
    CHECK(dropRep.error.IsOk());
    // eventA fired and invalidated target -> eventB MUST be dropped, NOT delivered!
    CHECK(sink.receivedTags.Size() == 1);
    CHECK(sink.receivedTags[0] == kEventA);
    CHECK(dropRep.droppedNotifications == 1);

    engine.Shutdown();
    }
    CHECK(alloc.ActiveCount() == 0);
    CHECK(alloc.ActiveBytes() == 0);
}

// ============================================================================
// T08: Multi-Lap Event Parity, Reverse, Seek-at-End, Restart, 10k-Lap O(1) Jump
// ============================================================================
void TestMultiLapReverseSeekRestart() {
    printf("--- T08: Multi-Lap Event Parity, Reverse, Seek-at-End, Restart & O(1) Jump ---\n");
    HeapAllocator alloc;
    {
    MockPropertyBridge bridgeA(alloc.Context());
    MockPropertyBridge bridgeB(alloc.Context());
    CHECK(bridgeA.Reserve(8) && bridgeB.Reserve(8));
    RecordingSink sinkSingle(alloc.Context());
    RecordingSink sinkStepped(alloc.Context());
    CHECK(sinkSingle.Reserve(64) && sinkStepped.Reserve(64));

    const PropertyBindingKey pA =
        bridgeA.RegisterProperty(1, 1, 1, PropertyValueType::Scalar, 0x1u, PropertyValue::Scalar(0));
    const PropertyBindingKey pB =
        bridgeB.RegisterProperty(1, 1, 1, PropertyValueType::Scalar, 0x1u, PropertyValue::Scalar(0));

    auto buildLooped = [&](PropertyBindingKey k) -> TweenPlan {
        TweenPlan plan(alloc.Context());
        TweenPlanBuilder b(alloc.Context(), TimeDomain::WorldVisual, LoopMode::Restart, 4);
        CHECK(b.Append(TweenSegmentSpec::FromTo(k, PropertyValue::Scalar(0), PropertyValue::Scalar(100),
                                                MillisecondsToNs(100)))
                  .IsOk());
        CHECK(b.At(MillisecondsToNs(20), 20).IsOk());
        CHECK(b.At(MillisecondsToNs(80), 80).IsOk());
        CHECK(b.Seal(PlanLimits{}, plan).IsOk());
        return plan;
    };

    const TweenPlan planA = buildLooped(pA);
    const TweenPlan planB = buildLooped(pB);

    TweenEngine engA;
    TweenEngine engB;
    TweenEngineConfig cfg{};
    cfg.maxRoots = 16;
    cfg.maxSegments = 32;
    cfg.maxBindings = 32;
    cfg.maxNotificationsPerStep = 64;
    CHECK(engA.Initialize(cfg, alloc.Context()).IsOk());
    CHECK(engB.Initialize(cfg, alloc.Context()).IsOk());

    CHECK(engA.Submit(planA, SubmitOptions{}).IsOk());
    CHECK(engB.Submit(planB, SubmitOptions{}).IsOk());

    // Activate both
    StepClock clk{};
    clk.updateSequence = 1;
    CHECK(engA.Step(clk, bridgeA, &sinkSingle).error.IsOk());
    CHECK(engB.Step(clk, bridgeB, &sinkStepped).error.IsOk());

    // Single 250ms jump (2.5 laps) vs 25 x 10ms steps: exact same value & event sequence!
    clk.updateSequence = 2;
    clk.visualDtNs = MillisecondsToNs(250);
    CHECK(engA.Step(clk, bridgeA, &sinkSingle).error.IsOk());

    for (uint64_t step = 0; step < 25; ++step) {
        clk.updateSequence = 2 + step;
        clk.visualDtNs = MillisecondsToNs(10);
        CHECK(engB.Step(clk, bridgeB, &sinkStepped).error.IsOk());
    }

    CHECK_NEAR(bridgeA.FindSlot(1, 1, 1)->composedValue.c[0], bridgeB.FindSlot(1, 1, 1)->composedValue.c[0], 1e-6);
    CHECK(sinkSingle.events.Size() == sinkStepped.events.Size());
    CHECK(sinkSingle.events.Size() == 5); // 20, 80, 120, 180, 220
    for (size_t i = 0; i < sinkSingle.events.Size(); ++i) {
        CHECK(sinkSingle.events[i].callbackTag == sinkStepped.events[i].callbackTag);
        CHECK(sinkSingle.events[i].lapIndex == sinkStepped.events[i].lapIndex);
    }

    // Reverse 220 -> 70 (time-events.md §4.1): crosses 180, 120, 80 (NOT 220)!
    {
        TweenEngine revEng;
        CHECK(revEng.Initialize(cfg, alloc.Context()).IsOk());
        RecordingSink revSink(alloc.Context());
        CHECK(revSink.Reserve(32));
        const auto t = revEng.Submit(planA, SubmitOptions{});
        CHECK(t.IsOk());
        StepClock rClk{};
        rClk.updateSequence = 1;
        CHECK(revEng.Step(rClk, bridgeA, &revSink).error.IsOk());
        const TweenHandle h = revEng.Resolve(t.Value()).handle;
        CHECK(revEng.Seek(h, MillisecondsToNs(220)).IsOk());
        CHECK(revEng.Reverse(h).IsOk());
        rClk.updateSequence = 2;
        CHECK(revEng.Step(rClk, bridgeA, &revSink).error.IsOk());
        CHECK(revSink.events.IsEmpty()); // Silent seek!

        rClk.updateSequence = 3;
        rClk.visualDtNs = MillisecondsToNs(150); // 220 -> 70
        CHECK(revEng.Step(rClk, bridgeA, &revSink).error.IsOk());
        CHECK(revSink.events.Size() == 3);
        CHECK(revSink.events[0].callbackTag == 80 && revSink.events[0].lapIndex == 1);
        CHECK(revSink.events[1].callbackTag == 20 && revSink.events[1].lapIndex == 1);
        CHECK(revSink.events[2].callbackTag == 80 && revSink.events[2].lapIndex == 0);
        revEng.Shutdown();
    }

    // Seek to end retains controllable handle; next non-zero step completes once; Restart increments playGeneration!
    {
        TweenEngine srEng;
        CHECK(srEng.Initialize(cfg, alloc.Context()).IsOk());
        RecordingSink srSink(alloc.Context());
        CHECK(srSink.Reserve(32));
        TweenPlan singlePlan(alloc.Context());
        {
            TweenPlanBuilder b(alloc.Context(), TimeDomain::WorldVisual, LoopMode::Once, 1);
            CHECK(b.Append(TweenSegmentSpec::To(pA, PropertyValue::Scalar(50.0f), MillisecondsToNs(100))).IsOk());
            CHECK(b.Seal(PlanLimits{}, singlePlan).IsOk());
        }
        bridgeA.FindSlot(1, 1, 1)->absoluteBase = PropertyValue::Scalar(10.0f);
        bridgeA.FindSlot(1, 1, 1)->composedValue = PropertyValue::Scalar(10.0f);
        SubmitOptions opt{};
        opt.onCompleteTag = 9001;
        const auto t = srEng.Submit(singlePlan, opt);
        StepClock sClk{};
        sClk.updateSequence = 1;
        CHECK(srEng.Step(sClk, bridgeA, &srSink).error.IsOk());
        const TweenHandle h1 = srEng.Resolve(t.Value()).handle;

        // Seek to end (100ms): still alive, 0 callbacks!
        CHECK(srEng.Seek(h1, MillisecondsToNs(100)).IsOk());
        sClk.updateSequence = 2;
        CHECK(srEng.Step(sClk, bridgeA, &srSink).error.IsOk());
        CHECK(srEng.IsAlive(h1));
        CHECK_NEAR(bridgeA.FindSlot(1, 1, 1)->composedValue.c[0], 50.0, 1e-6);
        CHECK(srSink.CountTag(9001) == 0);

        // Restart returns new handle (playGeneration == 2) and resets to original captured start (10.0, NOT 50.0)!
        const auto h2Res = srEng.Restart(h1);
        CHECK(h2Res.IsOk());
        const TweenHandle h2 = h2Res.Value();
        CHECK(h2.playGeneration == h1.playGeneration + 1u);
        sClk.updateSequence = 3;
        CHECK(srEng.Step(sClk, bridgeA, &srSink).error.IsOk());
        CHECK(!srEng.IsAlive(h1));
        CHECK(srEng.IsAlive(h2));
        CHECK_NEAR(bridgeA.FindSlot(1, 1, 1)->composedValue.c[0], 10.0, 1e-6);

        // Seek to end again, then advance 1ms -> completes once!
        CHECK(srEng.Seek(h2, MillisecondsToNs(100)).IsOk());
        sClk.updateSequence = 4;
        CHECK(srEng.Step(sClk, bridgeA, &srSink).error.IsOk());
        sClk.updateSequence = 5;
        sClk.visualDtNs = MillisecondsToNs(1);
        CHECK(srEng.Step(sClk, bridgeA, &srSink).error.IsOk());
        CHECK(srSink.CountTag(9001) == 1);
        CHECK(!srEng.IsAlive(h2));
        srEng.Shutdown();
    }

    // Zero-event 10,000-lap jump in O(1):
    {
        TweenEngine jumpEng;
        CHECK(jumpEng.Initialize(cfg, alloc.Context()).IsOk());
        TweenPlan zeroEvPlan(alloc.Context());
        {
            TweenPlanBuilder b(alloc.Context(), TimeDomain::WorldVisual, LoopMode::Restart, 0);
            CHECK(b.Append(TweenSegmentSpec::FromTo(pA, PropertyValue::Scalar(0), PropertyValue::Scalar(10),
                                                    MillisecondsToNs(10)))
                      .IsOk());
            CHECK(b.Seal(PlanLimits{}, zeroEvPlan).IsOk());
        }
        const auto t = jumpEng.Submit(zeroEvPlan, SubmitOptions{});
        StepClock jClk{};
        jClk.updateSequence = 1;
        CHECK(jumpEng.Step(jClk, bridgeA, nullptr).error.IsOk());
        jClk.updateSequence = 2;
        jClk.visualDtNs = MillisecondsToNs(100005); // 10,000 laps + 5ms!
        CHECK(jumpEng.Step(jClk, bridgeA, nullptr).error.IsOk());
        CHECK_NEAR(bridgeA.FindSlot(1, 1, 1)->composedValue.c[0], 5.0, 1e-6);
        jumpEng.Shutdown();
    }

    engA.Shutdown();
    engB.Shutdown();
    }
    CHECK(alloc.ActiveCount() == 0);
    CHECK(alloc.ActiveBytes() == 0);
}

// ============================================================================
// T09: V03 1,000 & 10,000 Tween Steady-State Allocation & Write Benchmarks
// ============================================================================
void SortDoubles(Span<double> vals) noexcept {
    for (size_t i = 1; i < vals.Size(); ++i) {
        const double key = vals[i];
        size_t j = i;
        while (j > 0 && key < vals[j - 1]) {
            vals[j] = vals[j - 1];
            --j;
        }
        vals[j] = key;
    }
}

void RunBenchmarkScale(uint32_t count, bool recordWrites, const char* label) {
    HeapAllocator alloc;
    IndexedBenchBridge bridge(alloc.Context());
    CHECK(bridge.Init(count, recordWrites));

    TweenEngine engine;
    TweenEngineConfig cfg{};
    cfg.maxRoots = count + count / 5u + 64u;
    cfg.maxSegments = cfg.maxRoots;
    cfg.maxBindings = cfg.maxRoots;
    cfg.maxNotificationsPerStep = cfg.maxRoots;
    cfg.maxWritesPerStep = cfg.maxRoots;
    cfg.maxCommandsPerQueue = cfg.maxRoots;
    cfg.maxRequestReceipts = cfg.maxRoots;
    CHECK(engine.Initialize(cfg, alloc.Context()).IsOk());

    Pcg32 rng(424242, 1);
    PlanLimits limits{};

    // Pre-build plans & populate pool during warmup.
    Array<TweenPlan> plans(alloc.Context());
    CHECK(plans.Reserve(count));
    for (uint32_t i = 0; i < count; ++i) {
        PropertyBindingKey key{};
        key.target = TargetKey{static_cast<uint64_t>(i + 1u), 1u, 1u};
        key.fieldId = 1u;
        key.layoutGeneration = 1u;
        key.channelMask = 0x1u;
        key.valueType = PropertyValueType::Scalar;

        TweenPlan plan(alloc.Context());
        TweenPlanBuilder b(alloc.Context(), TimeDomain::WorldVisual, LoopMode::Restart, 0);
        const float targetVal = 10.0f + rng.NextFloat01() * 90.0f;
        const int64_t durMs = 100 + static_cast<int64_t>(rng.NextU32() % 400u);
        CHECK(b.Append(TweenSegmentSpec::FromTo(key, PropertyValue::Scalar(0.0f), PropertyValue::Scalar(targetVal),
                                                MillisecondsToNs(durMs), EaseType::InOutQuad))
                  .IsOk());
        CHECK(b.Seal(limits, plan).IsOk());
        CHECK(engine.Submit(plan, SubmitOptions{}).IsOk());
        CHECK(plans.TryPushBack(std::move(plan)));
    }

    StepClock clk{};
    clk.updateSequence = 1;
    CHECK(engine.Step(clk, bridge, nullptr).error.IsOk());
    CHECK(engine.Stats().liveRoots == count);

    // Warmup 5 frames.
    for (uint32_t w = 0; w < 5; ++w) {
        clk.updateSequence = 2 + w;
        clk.visualDtNs = MillisecondsToNs(16);
        CHECK(engine.Step(clk, bridge, nullptr).error.IsOk());
    }

    // Measure steady-state continuous sampling (30 frames) + 10% replacement churn (10 frames).
    constexpr uint32_t kSteadyFrames = 30;
    constexpr uint32_t kChurnFrames = 10;
    double steadyUs[kSteadyFrames]{};
    double churnUs[kChurnFrames]{};

    const uint64_t allocsBeforeSteady = alloc.TotalAllocationCount();
    const uint64_t writesBeforeSteady = bridge.WriteOps();

    for (uint32_t f = 0; f < kSteadyFrames; ++f) {
        clk.updateSequence = 10 + f;
        clk.visualDtNs = MillisecondsToNs(16);
        const double t0 = NowMicroseconds();
        const StepReport rep = engine.Step(clk, bridge, nullptr);
        const double t1 = NowMicroseconds();
        CHECK(rep.error.IsOk());
        CHECK(rep.evaluatedRoots == count);
        steadyUs[f] = t1 - t0;
    }

    const uint64_t steadyAllocDelta = alloc.TotalAllocationCount() - allocsBeforeSteady;
    const uint64_t steadyWriteOps = bridge.WriteOps() - writesBeforeSteady;
    // V03 hard assertion: ZERO steady-state native heap allocations!
    CHECK(steadyAllocDelta == 0);
    CHECK(steadyWriteOps == static_cast<uint64_t>(count) * kSteadyFrames);

    // 10% per-frame replacement churn (also ZERO steady-state native heap allocations!).
    const uint32_t churnCount = count / 10u;
    const uint64_t allocsBeforeChurn = alloc.TotalAllocationCount();
    SubmitOptions repOpt{};
    repOpt.conflictPolicy = ConflictPolicy::Replace;
    for (uint32_t f = 0; f < kChurnFrames; ++f) {
        const uint32_t baseIdx = (f * churnCount) % count;
        const double t0 = NowMicroseconds();
        for (uint32_t k = 0; k < churnCount; ++k) {
            const uint32_t idx = (baseIdx + k) % count;
            CHECK(engine.Submit(plans[idx], repOpt).IsOk());
        }
        clk.updateSequence = 100 + f;
        clk.visualDtNs = MillisecondsToNs(16);
        const StepReport rep = engine.Step(clk, bridge, nullptr);
        const double t1 = NowMicroseconds();
        CHECK(rep.error.IsOk());
        CHECK(engine.Stats().liveRoots == count);
        churnUs[f] = t1 - t0;
    }
    const uint64_t churnAllocDelta = alloc.TotalAllocationCount() - allocsBeforeChurn;
    CHECK(churnAllocDelta == 0);

    SortDoubles(Span<double>(steadyUs, kSteadyFrames));
    SortDoubles(Span<double>(churnUs, kChurnFrames));
    const double sP50 = steadyUs[kSteadyFrames / 2];
    const double sP95 = steadyUs[(kSteadyFrames * 95) / 100];
    const double sP99 = steadyUs[kSteadyFrames - 1];
    const double cP50 = churnUs[kChurnFrames / 2];
    const double cP99 = churnUs[kChurnFrames - 1];
    const uint64_t peakBytes = alloc.ActiveBytes();
    const TweenPoolStats st = engine.Stats();

    printf("[BENCH] %s (N=%u, writes=%s): steady_allocs=%llu churn_allocs=%llu "
           "steady_us(p50=%.1f p95=%.1f p99=%.1f) churn10pct_us(p50=%.1f p99=%.1f) "
           "write_ops=%llu rejected=%llu active=%u resident_bytes=%llu\n",
           label, count, recordWrites ? "component" : "pure_eval",
           static_cast<unsigned long long>(steadyAllocDelta),
           static_cast<unsigned long long>(churnAllocDelta),
           sP50, sP95, sP99, cP50, cP99,
           static_cast<unsigned long long>(steadyWriteOps),
           static_cast<unsigned long long>(st.totalRejected),
           st.liveRoots,
           static_cast<unsigned long long>(peakBytes));

    plans.Reset();
    engine.Shutdown();
    bridge = IndexedBenchBridge(alloc.Context());
    CHECK(alloc.ActiveCount() == 0);
    CHECK(alloc.ActiveBytes() == 0);
}

void TestV03Benchmarks() {
    printf("--- T09: V03 1,000 & 10,000 Tween Steady-State Benchmarks ---\n");
    RunBenchmarkScale(1000, false, "1k_pure_eval");
    RunBenchmarkScale(1000, true, "1k_component_write");
    RunBenchmarkScale(10000, false, "10k_pure_eval");
    RunBenchmarkScale(10000, true, "10k_component_write");
}

} // namespace

int main() {
    printf("=== NovaEngine P10 Native STL-free Tween Engine (V03) Verification ===\n");
    TestV03TimeDomains();
    TestV03SequenceInsertTimeline();
    TestFourLoopModesAndValidation();
    TestEasingsAndPaths();
    TestPoolSwapRemoveAndGenerations();
    TestConflictAtomicReplaceAndAdditive();
    TestNotificationPreflightReentrancyAndStaleLease();
    TestMultiLapReverseSeekRestart();
    TestV03Benchmarks();

    if (g_failures == 0) {
        printf("=== P10 V03 ALL TESTS PASSED (0 failures) ===\n");
        return 0;
    }
    printf("=== P10 V03 FAILED (%d failures) ===\n", g_failures);
    return 1;
}

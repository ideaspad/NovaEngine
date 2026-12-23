#include "input.hpp"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

namespace {
using namespace nova;
using namespace nova::input;
unsigned checks = 0;
unsigned groups = 0;
constexpr InputScope kScope{7, 19, 2};
constexpr ActionId kJump = 1;
constexpr ActionId kMove = 2;
constexpr ActionId kAim = 3;
constexpr ActionId kBack = 4;
constexpr ActionId kThrottle = 5;

void Check(bool condition, const char* expression, int line) {
    ++checks;
    if (!condition) {
        fprintf(stderr, "line %d failed %s\n", line, expression);
        exit(1);
    }
}
#define NOVA_CHECK(x) Check(bool(x), #x, __LINE__)
template <class T> T Must(Result<T> result, int line) {
    ++checks;
    if (!result) {
        auto e = result.GetError();
        fprintf(stderr, "line %d error %u at %u %.*s\n", line, unsigned(e.code), e.position, int(e.message.Size()),
                e.message.Data());
        exit(1);
    }
    return std::move(result.Value());
}
#define NOVA_GET(x) Must((x), __LINE__)
void Pass(const char* name) {
    ++groups;
    printf("%s ok\n", name);
}
ActionMap Mapping(AllocatorContext a) {
    ActionDef actions[] = {{kJump, ActionValueType::Button, AggregateMode::MaxMagnitude, 3},
                           {kMove, ActionValueType::Axis2D},
                           {kAim, ActionValueType::Pointer, AggregateMode::LastChanged},
                           {kBack},
                           {kThrottle, ActionValueType::Axis1D, AggregateMode::SumClamp}};
    InputBinding bindings[] = {
        {13, kJump, DeviceKind::Virtual, 1},    {11, kJump, DeviceKind::Keyboard, 32},
        {12, kJump, DeviceKind::Gamepad, 4},    {21, kMove, DeviceKind::Keyboard, 'D', 'A', 'W', 'S'},
        {22, kMove, DeviceKind::Gamepad, 8},    {31, kAim, DeviceKind::Mouse, 1},
        {32, kAim, DeviceKind::Touch, 1},       {41, kBack, DeviceKind::Keyboard, 27},
        {42, kBack, DeviceKind::Gamepad, 7},    {51, kThrottle, DeviceKind::Gamepad, 9},
        {52, kThrottle, DeviceKind::Virtual, 2}};
    ActionMap map;
    NOVA_CHECK(map.Load(a, {actions, 5}, {bindings, 11}));
    return map;
}
camera::ScreenAdapter Screen(uint64_t revision = 1) {
    camera::ScreenAdapter screen;
    camera::ScreenAdapterConfig config{};
    config.designWidth = 400;
    config.designHeight = 300;
    config.scaleMode = camera::ScaleMode::Letterbox;
    NOVA_CHECK(screen.Configure(config));
    camera::SurfaceMetrics m{};
    m.logicalWidth = 1000;
    m.logicalHeight = 600;
    m.rawDpr = 3;
    m.revision = revision;
    NOVA_CHECK(screen.CommitMetrics(m));
    return screen;
}
const ActionSnapshot& Get(const ActionFrame* f, ActionId id) {
    auto* state = f->Find(id);
    NOVA_CHECK(state);
    return *state;
}
void Devices(AllocatorContext a) {
    RawQueue queue;
    NOVA_CHECK(queue.Initialize(a) && queue.Capacity() == 4096);
    RawEvent r{};
    uint64_t seq = 0;
    uint64_t stamp = 0;
    for (unsigned i = 0; i < 5; ++i) {
        auto kind = DeviceKind(i);
        auto id = NOVA_GET(queue.Connect(kind, 100 + i * 10, {}));
        NOVA_CHECK(queue.Push({id, EventKind::Down, 7}, 104 + i * 10, {}));
        NOVA_CHECK(queue.Push({id, EventKind::Up, 7}, 105 + i * 10, {}));
        NOVA_CHECK(queue.Push({id, EventKind::Disconnect}, 106 + i * 10, {}));
        NOVA_CHECK(queue.Push({id, EventKind::Down, 7}, 108 + i * 10, {}).Code() == ErrorCode::InvalidHandle);
        for (unsigned j = 0; j < 4; ++j) {
            NOVA_CHECK(queue.Pop(r) && r.event.device == id && r.source == kind && r.sequence == ++seq);
            NOVA_CHECK(r.timestampUs >= stamp);
            stamp = r.timestampUs;
        }
    }
    NOVA_CHECK(stamp == 46 && queue.Stats().stale == 5);
    auto newId = NOVA_GET(queue.Connect(DeviceKind::Keyboard, 1, {}));
    NOVA_CHECK(newId.index == r.event.device.index && newId.generation != r.event.device.generation);
    NOVA_CHECK(queue.Pop(r) && r.timestampUs == 46 && queue.Stats().clockResets == 1);
    NOVA_CHECK(!queue.Push({newId, EventKind::Axis, 1, {NAN, 0}}, 2, {}));
    NOVA_CHECK(!queue.Push({newId, EventKind::TouchMove}, 2, {}));
    NOVA_CHECK(!queue.Push({newId, EventKind::Axis, 1, {2, 0}}, 2, {}));
    Pass("INPUT-01");
}
void Ring(AllocatorContext a, const ActionMap& map) {
    RawQueue q;
    NOVA_CHECK(q.Initialize(a, 8));
    auto mouse = NOVA_GET(q.Connect(DeviceKind::Mouse, 0, {}));
    auto touch = NOVA_GET(q.Connect(DeviceKind::Touch, 0, {}));
    RawEvent r{};
    NOVA_CHECK(q.Pop(r) && r.event.kind == EventKind::Connect);
    NOVA_CHECK(q.Pop(r) && r.event.kind == EventKind::Connect);
    RouteStamp stamp{kScope, 1, 1, 1, 1};
    NOVA_CHECK(q.Push({mouse, EventKind::MouseMove, 1, {1, 1}}, 1, stamp));
    NOVA_CHECK(q.Push({mouse, EventKind::MouseMove, 1, {2, 2}}, 2, stamp));
    ++stamp.contextRevision;
    NOVA_CHECK(q.Push({mouse, EventKind::MouseMove, 1, {3, 3}}, 3, stamp));
    NOVA_CHECK(q.Push({touch, EventKind::TouchMove, 1, {4, 4}, 18}, 4, stamp));
    NOVA_CHECK(q.Push({touch, EventKind::TouchMove, 1, {5, 5}, 18}, 5, stamp));
    NOVA_CHECK(q.Push({touch, EventKind::TouchMove, 1, {6, 6}, 19}, 6, stamp));
    NOVA_CHECK(q.Count() == 4 && q.Stats().coalesced == 2);
    NOVA_CHECK(q.Pop(r) && r.event.value.x == 2);
    NOVA_CHECK(q.Pop(r) && r.event.value.x == 3);
    NOVA_CHECK(q.Pop(r) && r.event.value.x == 5);
    NOVA_CHECK(q.Pop(r) && r.event.value.x == 6);
    // A per-button cancel must not allow motion coalescing during another button's drag.
    NOVA_CHECK(q.Push({mouse, EventKind::Down, 1}, 7, stamp));
    NOVA_CHECK(q.Push({mouse, EventKind::Down, 2}, 7, stamp));
    NOVA_CHECK(q.Push({mouse, EventKind::Cancel, 2}, 8, stamp));
    NOVA_CHECK(q.Push({mouse, EventKind::MouseMove, 1, {2, 3}}, 8, stamp));
    NOVA_CHECK(q.Push({mouse, EventKind::MouseMove, 1, {3, 4}}, 9, stamp));
    NOVA_CHECK(q.Push({mouse, EventKind::Cancel}, 9, stamp));
    NOVA_CHECK(q.Count() == 6 && q.Stats().coalesced == 2);
    while (q.Pop(r)) {
    }
    const EventKind kinds[] = {EventKind::Down,   EventKind::Down,   EventKind::Up,        EventKind::Up,
                               EventKind::Cancel, EventKind::Cancel, EventKind::Disconnect};
    for (auto kind : kinds) {
        NOVA_CHECK(q.Push({mouse, kind, 1}, 10, stamp));
    }
    for (auto kind : kinds) {
        NOVA_CHECK(q.Pop(r) && r.event.kind == kind);
    }
    NOVA_CHECK(!q.Count());
    InputRouter router;
    NOVA_CHECK(router.Initialize(a, kScope, map, InputSource::Live, 2));
    auto key = NOVA_GET(router.Connect(DeviceKind::Keyboard, 0));
    NOVA_CHECK(router.Collect({key, EventKind::Down, 32}, 1));
    NOVA_CHECK(Get(NOVA_GET(router.Step(1)), kJump).held);
    NOVA_CHECK(router.Collect({key, EventKind::Down, 'W'}, 2));
    NOVA_CHECK(router.Collect({key, EventKind::Down, 'D'}, 3));
    NOVA_CHECK(router.Collect({key, EventKind::Up, 32}, 4).Code() == ErrorCode::OutOfCapacity);
    auto stats = router.Stats();
    NOVA_CHECK(stats.overflows == 1 && stats.dropped == 3 && stats.resyncs == 1);
    auto* frame = NOVA_GET(router.Step(2));
    NOVA_CHECK(!Get(frame, kJump).held && Get(frame, kJump).justReleased && !Get(frame, kMove).held);
    NOVA_CHECK(frame->Edges().Size() == 1 && frame->Edges()[0].kind == EdgeKind::Cancel);
    NOVA_CHECK(router.Collect({key, EventKind::Down, 32}, 5) && Get(NOVA_GET(router.Step(3)), kJump).justPressed);
    // A long run of zero-step pumps can fill the edge list even with an empty ring.
    bool toggled = true;
    for (unsigned i = 0; i < 4096; ++i) {
        auto edge = (i % 2) ? EventKind::Down : EventKind::Up;
        if (!router.Collect({key, edge, 32}, i + 6) || !router.Pump()) {
            toggled = false;
            break;
        }
    }
    NOVA_CHECK(toggled && router.Collect({key, EventKind::Up, 32}, 4102));
    NOVA_CHECK(router.Pump().Code() == ErrorCode::OutOfCapacity && router.Stats().resyncs == 2);
    auto* recovered = NOVA_GET(router.Step(4));
    NOVA_CHECK(!Get(recovered, kJump).held && recovered->Edges().Size() == 1 &&
               recovered->Edges()[0].kind == EdgeKind::Cancel);
    Pass("INPUT-02");
}
void Registry(AllocatorContext a) {
    auto map = Mapping(a);
    const uint64_t revision = map.Revision();
    ActionDef action{1};
    InputBinding pair[] = {{9, 1, DeviceKind::Keyboard, 20}, {9, 1, DeviceKind::Keyboard, 21}};
    auto load = [&]() { return map.Load(a, {&action, 1}, {pair, 2}); };
    auto duplicate = load();
    NOVA_CHECK(duplicate.Code() == ErrorCode::DuplicateKey && duplicate.GetError().position == 2);
    pair[1].stableBindingId = 10;
    pair[1].primaryCode = 20;
    auto conflict = load();
    NOVA_CHECK(conflict.Code() == ErrorCode::AlreadyExists && conflict.GetError().position == 2);
    pair[1].primaryCode = 21;
    pair[1].actionId = 8;
    NOVA_CHECK(load().Code() == ErrorCode::MissingDependency);
    pair[1].actionId = 1;
    pair[1].upCode = 9;
    NOVA_CHECK(load().Code() == ErrorCode::InvalidArgument);
    NOVA_CHECK(map.Revision() == revision && map.Bindings().Size() == 11);
    NOVA_CHECK(map.Override({11, 27}).Code() == ErrorCode::AlreadyExists);
    NOVA_CHECK(!map.Override({11, 0}) && map.Revision() == revision);
    NOVA_CHECK(map.Override({11, 55}) && map.Revision() == revision + 1);
    NOVA_CHECK(map.Bindings()[map.BindingIndex(11)].primaryCode == 55);
    InputRouter router;
    NOVA_CHECK(router.Initialize(a, kScope, map));
    auto key = NOVA_GET(router.Connect(DeviceKind::Keyboard, 0));
    auto pad = NOVA_GET(router.Connect(DeviceKind::Gamepad, 0));
    auto virt = NOVA_GET(router.Connect(DeviceKind::Virtual, 0));
    NOVA_CHECK(router.Collect({key, EventKind::Down, 32}, 1));
    NOVA_CHECK(!Get(NOVA_GET(router.Step(1)), kJump).held);
    NOVA_CHECK(router.Collect({key, EventKind::Down, 55}, 2) && router.Collect({pad, EventKind::Down, 4}, 3) &&
               router.Collect({virt, EventKind::Down, 1}, 4));
    NOVA_CHECK(NOVA_GET(router.Step(2))->Edges().Size() == 1);
    NOVA_CHECK(router.Collect({key, EventKind::Up, 55}, 5) && router.Collect({pad, EventKind::Up, 4}, 6));
    NOVA_CHECK(Get(NOVA_GET(router.Step(3)), kJump).held);
    NOVA_CHECK(router.Collect({virt, EventKind::Up, 1}, 7) && Get(NOVA_GET(router.Step(4)), kJump).justReleased);
    Pass("INPUT-03");
}
void Processors(AllocatorContext a, const ActionMap& map) {
    InputBinding b{8, 1, DeviceKind::Gamepad, 4};
    b.calibration = {0.2f, 0.8f, 1, 0.6f, 0.4f, Deadzone::Radial};
    auto axis = [&b](Vec2 value, bool held = false) { return Process(b, ActionValueType::Axis2D, value, held, 1); };
    NOVA_CHECK(axis({0.2f, 0}).value.LengthSquared() == 0);
    auto radial = axis({0.3f, 0.4f});
    NOVA_CHECK(radial.value.ApproxEquals({0.3f, 0.4f}) && !radial.held && axis({0.3f, 0.4f}, true).held);
    NOVA_CHECK(axis({1, 1}).value.Length() <= 1.000001f);
    b.calibration.deadzone = Deadzone::Axial;
    b.calibration.scale = -0.5f;
    NOVA_CHECK(axis({0.1f, 0.5f}).value.ApproxEquals({0, -0.25f}));
    auto p = b.calibration;
    ActionDef def{1, ActionValueType::Axis2D};
    ActionMap invalid;
    const float badValues[] = {-1.0f, 0.8f, 1.2f, NAN, INFINITY};
    for (float n : badValues) {
        b.calibration = p;
        b.calibration.inner = n;
        NOVA_CHECK(!invalid.Load(a, {&def, 1}, {&b, 1}));
        b.calibration = p;
        b.calibration.release = n;
        NOVA_CHECK(!invalid.Load(a, {&def, 1}, {&b, 1}));
    }
    b.calibration = p;
    b.calibration.outer = NAN;
    NOVA_CHECK(!invalid.Load(a, {&def, 1}, {&b, 1}));
    b.calibration = p;
    b.calibration.scale = INFINITY;
    NOVA_CHECK(!invalid.Load(a, {&def, 1}, {&b, 1}));
    b.calibration = p;
    b.calibration.press = b.calibration.release;
    NOVA_CHECK(!invalid.Load(a, {&def, 1}, {&b, 1}));
    Sample left{{-1, 0}, true, 2, 7};
    Sample right{{1, 0}, true, 2, 3};
    auto winner = left;
    Aggregate(winner, right, AggregateMode::MaxMagnitude);
    NOVA_CHECK(winner.binding == 3);
    winner = left;
    Aggregate(winner, right, AggregateMode::LastChanged);
    NOVA_CHECK(winner.binding == 3);
    left.changed = 3;
    Aggregate(winner, left, AggregateMode::LastChanged);
    NOVA_CHECK(winner.binding == 7);
    InputRouter router;
    NOVA_CHECK(router.Initialize(a, kScope, map));
    auto key = NOVA_GET(router.Connect(DeviceKind::Keyboard, 10));
    auto pad = NOVA_GET(router.Connect(DeviceKind::Gamepad, 10));
    auto virt = NOVA_GET(router.Connect(DeviceKind::Virtual, 10));
    NOVA_CHECK(router.Collect({key, EventKind::Down, 'W'}, 12) && router.Collect({key, EventKind::Down, 'D'}, 13));
    NOVA_CHECK(router.Collect({pad, EventKind::Axis, 9, {0.75f, 0}}, 14) &&
               router.Collect({virt, EventKind::Axis, 2, {0.5f, 0}}, 14));
    auto* frame = NOVA_GET(router.Step(1));
    auto move = Get(frame, kMove);
    NOVA_CHECK(move.x == 23170 && move.y == -23170 && move.Value().Length() < 1.00002f);
    NOVA_CHECK(Get(frame, kThrottle).x == 32767);
    uint32_t bits = 0;
    memcpy(&bits, &radial.value.x, 4);
    printf("calibration=%08x diagonal=%d,%d\n", bits, move.x, move.y);
    Pass("INPUT-04");
}
void Contexts(AllocatorContext a, const ActionMap& map) {
    ContextToken survivor;
    {
        InputRouter router;
        NOVA_CHECK(router.Initialize(a, kScope, map));
        auto key = NOVA_GET(router.Connect(DeviceKind::Keyboard, 1));
        NOVA_CHECK(router.Collect({key, EventKind::Down, 32}, 2) && Get(NOVA_GET(router.Step(1)), kJump).held);
        auto modal = NOVA_GET(router.PushContext({10, ContextBlockMode::ConsumeMatched, {&kJump, 1}}));
        NOVA_CHECK(router.Collect({key, EventKind::Down, 'W'}, 3));
        auto* f = NOVA_GET(router.Step(2));
        NOVA_CHECK(Get(f, kJump).justReleased && !Get(f, kJump).held && Get(f, kMove).held);
        router.PopContext(modal);
        router.PopContext(modal);
        NOVA_CHECK(!modal.Active());
        NOVA_CHECK(router.Collect({key, EventKind::Down, 32}, 4));
        NOVA_CHECK(!Get(NOVA_GET(router.Step(3)), kJump).justPressed);
        NOVA_CHECK(router.Collect({key, EventKind::Up, 32}, 5) && router.Collect({key, EventKind::Down, 32}, 6));
        NOVA_CHECK(Get(NOVA_GET(router.Step(4)), kJump).justPressed);
        {
            auto system = NOVA_GET(router.PushContext({100, ContextBlockMode::PassThrough, {&kBack, 1}}));
            auto block = NOVA_GET(router.PushContext({20, ContextBlockMode::BlockLower, {}}));
            NOVA_CHECK(router.Collect({key, EventKind::Down, 27}, 8));
            NOVA_CHECK(router.Collect({key, EventKind::Up, 32}, 9) && router.Collect({key, EventKind::Down, 32}, 10));
            auto* blocked = NOVA_GET(router.Step(5));
            NOVA_CHECK(Get(blocked, kBack).held && !Get(blocked, kMove).held && !Get(blocked, kJump).held);
        }
        NOVA_CHECK(router.Collect({key, EventKind::Down, 32}, 11));
        NOVA_CHECK(!Get(NOVA_GET(router.Step(6)), kJump).held);
        NOVA_CHECK(router.Collect({key, EventKind::Up, 32}, 12) && router.Collect({key, EventKind::Down, 32}, 13));
        NOVA_CHECK(Get(NOVA_GET(router.Step(7)), kJump).justPressed);
        survivor = NOVA_GET(router.PushContext({5, ContextBlockMode::BlockLower, {}}));
    }
    NOVA_CHECK(!survivor.Active());
    survivor.Reset();
    Pass("INPUT-05");
}

struct Trace {
    PointerEvent points[40]{};
    RawEvent raw[64]{};
    uint32_t pointCount = 0;
    uint32_t rawCount = 0;
    static uint64_t Hit(void*, Vec2 v) {
        return Rect2{{0, 0}, {80, 80}}.HasPoint(v) ? 123 : 0;
    }
    static void Pointer(void* context, const PointerEvent& event) {
        auto& trace = *static_cast<Trace*>(context);
        if (trace.pointCount < 40) {
            trace.points[trace.pointCount++] = event;
        }
    }
    static void Record(void* context, const RawEvent& event) {
        auto& trace = *static_cast<Trace*>(context);
        if (trace.rawCount < 64) {
            trace.raw[trace.rawCount++] = event;
        }
    }
    RouteHooks Hooks() {
        return {this, Hit, Pointer, Record};
    }
};
#if defined(__GNUC__) || defined(__clang__)
#define NOVA_TEST_NOINLINE __attribute__((noinline))
#else
#define NOVA_TEST_NOINLINE
#endif
NOVA_TEST_NOINLINE void Capture(AllocatorContext a, const ActionMap& map) {
    auto tracePtr = MakeUnique<Trace>(a);
    NOVA_CHECK(tracePtr);
    auto& trace = *tracePtr;
    InputRouter router;
    NOVA_CHECK(router.Initialize(a, kScope, map, InputSource::Live, 32, trace.Hooks()));
    NOVA_CHECK(router.SetSurface(Screen()));
    auto mouse = NOVA_GET(router.Connect(DeviceKind::Mouse, 1));
    auto key = NOVA_GET(router.Connect(DeviceKind::Keyboard, 1));
    NOVA_CHECK(router.Collect({mouse, EventKind::Down, 1, {120, 40}}, 2));
    NOVA_CHECK(router.Collect({mouse, EventKind::MouseMove, 1, {950, 80}}, 3));
    NOVA_CHECK(router.Pump() && router.CaptureCount() == 1 && trace.pointCount == 2);
    NOVA_CHECK(trace.points[0].logical.ApproxEquals({10, 20}) && trace.points[0].target == 123);
    NOVA_CHECK(trace.points[1].logical.ApproxEquals({425, 40}) && trace.points[1].target == 123);
    NOVA_CHECK(router.Collect({mouse, EventKind::Up, 1, {950, 80}}, 4));
    NOVA_CHECK(!Get(NOVA_GET(router.Step(1)), kAim).justPressed && !router.CaptureCount() &&
               trace.points[2].target == 123);
    NOVA_CHECK(router.Collect({mouse, EventKind::Down, 1, {0, 10}}, 5) && router.Pump() && !router.CaptureCount());
    NOVA_CHECK(router.Collect({mouse, EventKind::Down, 1, {500, 300}}, 6) &&
               router.Collect({key, EventKind::Down, 32}, 7));
    auto* before = NOVA_GET(router.Step(2));
    NOVA_CHECK(Get(before, kAim).Value().ApproxEquals({200, 150}) && Get(before, kJump).held);
    NOVA_CHECK(router.Collect({mouse, EventKind::MouseMove, 1, {120, 40}}, 8) && router.Pump());
    NOVA_CHECK(trace.points[4].target == 0);
    NOVA_CHECK(router.OnFocusLost(9) && router.CaptureCount() == 0 && trace.points[5].kind == EventKind::Cancel);
    auto* after = NOVA_GET(router.Step(3));
    NOVA_CHECK(Get(after, kAim).justReleased && Get(after, kJump).justReleased && !Get(after, kJump).buffered);
    NOVA_CHECK(router.Collect({mouse, EventKind::Down, 1, {500, 300}}, 3) && router.Pump() &&
               router.CaptureCount() == 1);
    NOVA_CHECK(router.SetSurface(Screen(2)) && !router.CaptureCount());
    NOVA_CHECK(!router.SetSurface(Screen(1)));
    auto guard = NOVA_GET(router.PushContext({5, ContextBlockMode::ConsumeMatched, {&kAim, 1}}));
    NOVA_CHECK(router.Collect({mouse, EventKind::Down, 1, {500, 300}}, 4) && router.Pump() && !router.CaptureCount());
    guard.Reset();
    NOVA_CHECK(router.Collect({mouse, EventKind::MouseMove, 1, {540, 300}}, 5));
    NOVA_CHECK(!Get(NOVA_GET(router.Step(4)), kAim).justPressed);
    NOVA_CHECK(router.Collect({mouse, EventKind::Down, 1, {120, 40}}, 6) && router.Pump() &&
               router.CaptureCount() == 1);
    auto modal = NOVA_GET(router.PushContext({10, ContextBlockMode::BlockLower, {}}));
    NOVA_CHECK(!router.CaptureCount() && trace.points[trace.pointCount - 1].kind == EventKind::Cancel);

    ActionDef button{kJump};
    InputBinding bindings[] = {{101, kJump, DeviceKind::Mouse, 2}, {102, kJump, DeviceKind::Keyboard, 32}};
    ActionMap buttons;
    InputRouter secondary;
    NOVA_CHECK(buttons.Load(a, {&button, 1}, {bindings, 2}) && secondary.Initialize(a, kScope, buttons));
    NOVA_CHECK(secondary.SetSurface(Screen()));
    auto mouse2 = NOVA_GET(secondary.Connect(DeviceKind::Mouse, 1));
    auto key2 = NOVA_GET(secondary.Connect(DeviceKind::Keyboard, 1));
    NOVA_CHECK(secondary.Collect({mouse2, EventKind::Down, 2, {500, 300}}, 2) &&
               Get(NOVA_GET(secondary.Step(1)), kJump).held);
    NOVA_CHECK(secondary.SetSurface(Screen(2)) && Get(NOVA_GET(secondary.Step(2)), kJump).justReleased);
    NOVA_CHECK(secondary.Collect({mouse2, EventKind::Down, 2, {500, 300}}, 3) &&
               secondary.Collect({key2, EventKind::Down, 32}, 4));
    NOVA_CHECK(secondary.SetSurface(Screen(3)) && Get(NOVA_GET(secondary.Step(3)), kJump).held);
    NOVA_CHECK(secondary.Collect({key2, EventKind::Up, 32}, 5) && Get(NOVA_GET(secondary.Step(4)), kJump).justReleased);
    Pass("ROUTE-01");
}
NOVA_TEST_NOINLINE void Steps(AllocatorContext a, const ActionMap& map) {
    auto tracePtr = MakeUnique<Trace>(a);
    NOVA_CHECK(tracePtr);
    auto& trace = *tracePtr;
    InputRouter router;
    NOVA_CHECK(router.Initialize(a, kScope, map, InputSource::Live, 32, trace.Hooks()));
    auto key = NOVA_GET(router.Connect(DeviceKind::Keyboard, 1));
    NOVA_CHECK(router.Collect({key, EventKind::Down, 32}, 2));
    for (unsigned i = 0; i < 8; ++i) {
        NOVA_CHECK(router.Pump() && router.Tick() == 0);
    }
    NOVA_CHECK(router.Collect({key, EventKind::Down, 32, {}, 0, true}, 3));
    NOVA_CHECK(!router.Step(2));
    auto* first = NOVA_GET(router.Step(1));
    NOVA_CHECK(first->Edges().Size() == 1 && first->Tick() == 1 && Get(first, kJump).justPressed &&
               Get(first, kJump).heldTicks == 1);
    NOVA_CHECK(trace.raw[1].stamp.targetTick == 1 && trace.raw[1].stamp.scope == kScope);
    NOVA_CHECK(router.ConsumeBuffered(kJump) && !router.ConsumeBuffered(kJump) && Get(first, kJump).buffered);
    NOVA_CHECK(!router.Step(1));
    NOVA_CHECK(router.Collect({key, EventKind::Down, 32, {}, 0, true}, 4));
    auto* second = NOVA_GET(router.Step(2));
    NOVA_CHECK(second->Edges().IsEmpty() && !Get(second, kJump).justPressed && Get(second, kJump).heldTicks == 2 &&
               !Get(second, kJump).buffered);
    NOVA_CHECK(router.Collect({key, EventKind::Up, 32}, 5) && router.Step(3));
    NOVA_CHECK(router.Collect({key, EventKind::Down, 32}, 6) && router.Collect({key, EventKind::Up, 32}, 7) &&
               router.Collect({key, EventKind::Down, 32}, 8));
    auto* mixed = NOVA_GET(router.Step(4));
    const auto edges = mixed->Edges();
    NOVA_CHECK(edges.Size() == 3 && edges[0].kind == EdgeKind::Press && edges[1].kind == EdgeKind::Release &&
               edges[2].kind == EdgeKind::Press);
    NOVA_CHECK(edges[0].sequence < edges[1].sequence && edges[1].sequence < edges[2].sequence);
    NOVA_CHECK(Get(mixed, kJump).justPressed && Get(mixed, kJump).justReleased && Get(mixed, kJump).held &&
               Get(mixed, kJump).heldTicks == 1);
    NOVA_CHECK(Get(NOVA_GET(router.Step(5)), kJump).buffered);
    NOVA_CHECK(Get(NOVA_GET(router.Step(6)), kJump).buffered);
    NOVA_CHECK(!Get(NOVA_GET(router.Step(7)), kJump).buffered);
    NOVA_CHECK(router.Collect({key, EventKind::Up, 32}, 9) && router.Collect({key, EventKind::Down, 32}, 10));
    auto* prior = NOVA_GET(router.Step(8));
    NOVA_CHECK(router.Collect({key, EventKind::Up, 32}, 11) && router.Collect({key, EventKind::Down, 32}, 12) &&
               router.Pump());
    NOVA_CHECK(router.ConsumeBuffered(kJump) && !router.ConsumeBuffered(kJump) && Get(prior, kJump).buffered);
    NOVA_CHECK(Get(NOVA_GET(router.Step(9)), kJump).buffered && router.ConsumeBuffered(kJump));
    Pass("ROUTE-02");
}
void Compare(const ActionFrame& x, const ActionFrame& y) {
    NOVA_CHECK(x.Tick() == y.Tick() && x.Scope() == y.Scope() && x.Actions().Size() == y.Actions().Size() &&
               x.Edges().Size() == y.Edges().Size());
    for (size_t i = 0; i < x.Actions().Size(); ++i) {
        NOVA_CHECK(x.Actions()[i] == y.Actions()[i]);
    }
    for (size_t i = 0; i < x.Edges().Size(); ++i) {
        NOVA_CHECK(x.Edges()[i] == y.Edges()[i]);
    }
}
uint64_t Digest(uint64_t hash, const ActionFrame& frame) {
    auto add = [&hash](uint64_t word) { hash = Mix64(hash ^ word); };
    add(frame.Tick());
    for (size_t i = 0; i < frame.Actions().Size(); ++i) {
        auto& s = frame.Actions()[i];
        add(s.action);
        add(uint32_t(s.x));
        add(uint32_t(s.y));
        add(s.heldTicks);
        add(s.held + 2 * s.justPressed + 4 * s.justReleased + 8 * s.buffered);
    }
    for (size_t i = 0; i < frame.Edges().Size(); ++i) {
        auto& edge = frame.Edges()[i];
        add(edge.action);
        add(edge.sequence);
        add(uint32_t(edge.kind));
    }
    return hash;
}
NOVA_TEST_NOINLINE void Replay(AllocatorContext a, const ActionMap& map) {
    auto liveTracePtr = MakeUnique<Trace>(a);
    auto replayTracePtr = MakeUnique<Trace>(a);
    NOVA_CHECK(liveTracePtr && replayTracePtr);
    auto& liveTrace = *liveTracePtr;
    auto& replayTrace = *replayTracePtr;
    InputRouter live;
    InputRouter replay;
    InputRouter logical;
    NOVA_CHECK(live.Initialize(a, kScope, map, InputSource::Live, 32, liveTrace.Hooks()));
    NOVA_CHECK(replay.Initialize(a, kScope, map, InputSource::RawReplay, 32, replayTrace.Hooks()));
    NOVA_CHECK(logical.Initialize(a, kScope, map, InputSource::LogicalReplay, 32));
    auto screen = Screen();
    NOVA_CHECK(live.SetSurface(screen) && replay.SetSurface(screen));
    auto key = NOVA_GET(live.Connect(DeviceKind::Keyboard, 0));
    auto pad = NOVA_GET(live.Connect(DeviceKind::Gamepad, 1));
    auto mouse = NOVA_GET(live.Connect(DeviceKind::Mouse, 2));
    auto wrong = liveTrace.raw[0];
    wrong.stamp.scope.world++;
    NOVA_CHECK(!replay.ReplayRaw(wrong));
    wrong = liveTrace.raw[0];
    ++wrong.stamp.targetTick;
    NOVA_CHECK(!replay.ReplayRaw(wrong));
    wrong = liveTrace.raw[0];
    ++wrong.stamp.mappingRevision;
    NOVA_CHECK(replay.ReplayRaw(wrong).Code() == ErrorCode::VersionMismatch);
    wrong = liveTrace.raw[0];
    ++wrong.stamp.scope.player;
    NOVA_CHECK(replay.ReplayRaw(wrong).Code() == ErrorCode::VersionMismatch);
    NOVA_CHECK(!logical.Step(1) && !logical.ReplayRaw(liveTrace.raw[0]) && !live.ReplayRaw(liveTrace.raw[0]));
    uint32_t index = 0;
    uint64_t hash = 1;
    int32_t x = 0;
    for (uint32_t tick = 1; tick <= 12; ++tick) {
        if (tick == 1) {
            NOVA_CHECK(live.Collect({key, EventKind::Down, 'D'}, 3));
            NOVA_CHECK(live.Collect({mouse, EventKind::Down, 1, {140, 60}}, 4));
        }
        if (tick == 2) {
            NOVA_CHECK(live.Collect({key, EventKind::Down, 'W'}, 5) && live.Pump() && live.Pump());
        }
        if (tick == 3) {
            NOVA_CHECK(live.Collect({mouse, EventKind::Up, 1, {550, 80}}, 6));
        }
        if (tick == 4) {
            NOVA_CHECK(live.Collect({key, EventKind::Up, 'D'}, 7) && live.Collect({key, EventKind::Up, 'W'}, 8));
        }
        if (tick >= 5) {
            NOVA_CHECK(live.Collect({pad, EventKind::Axis, 8, {0.07f * float(tick), -0.25f}}, 10 + tick));
        }
        if (tick == 10) {
            NOVA_CHECK(live.Collect({key, EventKind::Down, 32}, 24));
        }
        if (tick == 11) {
            NOVA_CHECK(live.Collect({key, EventKind::Up, 32}, 25));
        }
        auto* recorded = NOVA_GET(live.Step(tick));
        while (index < liveTrace.rawCount) {
            NOVA_CHECK(replay.ReplayRaw(liveTrace.raw[index++]));
            NOVA_CHECK(replay.ReplayRaw(liveTrace.raw[index - 1]).Code() == ErrorCode::InvalidArgument);
        }
        NOVA_CHECK(!replay.ReplayLogical(*recorded) && !live.ReplayLogical(*recorded));
        NOVA_CHECK(logical.ReplayLogical(*recorded) && !logical.ReplayLogical(*recorded) &&
                   !logical.Collect({key, EventKind::Down, 32}, 1));
        Compare(*recorded, *NOVA_GET(replay.Step(tick)));
        Compare(*recorded, *NOVA_GET(logical.Step(tick)));
        x += Get(recorded, kMove).x;
        hash = Digest(hash, *recorded);
        NOVA_CHECK(Get(recorded, kJump).justPressed == (tick == 10));
    }
    NOVA_CHECK(!replay.ReplayRaw(liveTrace.raw[0]) && liveTrace.pointCount == 2 && replayTrace.pointCount == 2);
    NOVA_CHECK(replayTrace.points[1].target == 123 &&
               liveTrace.points[1].logical.ApproxEquals(replayTrace.points[1].logical));
    printf("trajectory x=%d fingerprint=%016llx\n", x, static_cast<unsigned long long>(hash));
    Pass("ROUTE-03");
}
NOVA_TEST_NOINLINE void Pads(AllocatorContext a, const ActionMap& map) {
    InputRouter router;
    auto tracePtr = MakeUnique<Trace>(a);
    NOVA_CHECK(tracePtr);
    auto& trace = *tracePtr;
    NOVA_CHECK(router.Initialize(a, kScope, map, InputSource::Live, 64, trace.Hooks()));
    NOVA_CHECK(router.SetSurface(Screen()));
    auto touch = NOVA_GET(router.Connect(DeviceKind::Touch, 1));
    NOVA_CHECK(router.Collect({touch, EventKind::Down, 1, {120, 60}, 101}, 2) &&
               router.Collect({touch, EventKind::Down, 1, {450, 60}, 202}, 3));
    NOVA_CHECK(router.Pump() && router.CaptureCount() == 2);
    NOVA_CHECK(router.Collect({touch, EventKind::TouchMove, 1, {600, 30}, 101}, 4) &&
               router.Collect({touch, EventKind::TouchMove, 1, {110, 40}, 202}, 5));
    auto* f = NOVA_GET(router.Step(1));
    NOVA_CHECK(trace.points[2].target == 123 && trace.points[2].pointer == 101 && trace.points[3].target == 0 &&
               trace.points[3].pointer == 202);
    NOVA_CHECK(Get(f, kAim).Value().ApproxEquals({5, 20}) && Get(f, kAim).held);
    NOVA_CHECK(router.Collect({touch, EventKind::Up, 1, {600, 30}, 101}, 6) && router.Pump() &&
               router.CaptureCount() == 1);
    NOVA_CHECK(Get(NOVA_GET(router.Step(2)), kAim).held);
    NOVA_CHECK(router.Collect({touch, EventKind::Down, 1, {700, 200}, 303}, 7) &&
               router.Collect({touch, EventKind::Up, 1, {700, 200}, 303}, 8));
    auto* remaining = NOVA_GET(router.Step(3));
    NOVA_CHECK(Get(remaining, kAim).held && !Get(remaining, kAim).justReleased &&
               Get(remaining, kAim).Value().ApproxEquals({5, 20}));
    NOVA_CHECK(router.Collect({touch, EventKind::Cancel, 1, {}, 202}, 9));
    NOVA_CHECK(Get(NOVA_GET(router.Step(4)), kAim).justReleased && !router.CaptureCount());
    auto pad = NOVA_GET(router.Connect(DeviceKind::Gamepad, 10));
    auto other = NOVA_GET(router.Connect(DeviceKind::Gamepad, 11));
    NOVA_CHECK(NOVA_GET(router.PadSlot(pad)) == 0 && NOVA_GET(router.PadSlot(other)) == 1);
    NOVA_CHECK(router.BeginRebind(12) && router.Collect({pad, EventKind::Down, 5}, 12));
    NOVA_CHECK(router.Rebinding() == RebindState::WaitingUp && router.BindingCode(12) == 4);
    NOVA_CHECK(router.Collect({other, EventKind::Up, 5}, 13) && router.BindingCode(12) == 4);
    NOVA_CHECK(router.Collect({pad, EventKind::Up, 5}, 14) && router.Rebinding() == RebindState::Applied &&
               router.BindingCode(12) == 5);
    NOVA_CHECK(!Get(NOVA_GET(router.Step(5)), kJump).justPressed);
    NOVA_CHECK(router.Collect({pad, EventKind::Down, 4}, 15) && !Get(NOVA_GET(router.Step(6)), kJump).held);
    NOVA_CHECK(router.Collect({pad, EventKind::Down, 5}, 16) && Get(NOVA_GET(router.Step(7)), kJump).held);
    NOVA_CHECK(router.Collect({pad, EventKind::Disconnect}, 17) && !router.PadSlot(pad));
    auto newPad = NOVA_GET(router.Connect(DeviceKind::Gamepad, 18));
    NOVA_CHECK(newPad.index == pad.index && newPad.generation != pad.generation &&
               NOVA_GET(router.PadSlot(newPad)) == 0);
    NOVA_CHECK(router.Collect({pad, EventKind::Down, 5}, 19).Code() == ErrorCode::InvalidHandle);
    auto* released = NOVA_GET(router.Step(8));
    NOVA_CHECK(Get(released, kJump).justReleased && !Get(released, kJump).held &&
               released->Edges()[0].kind == EdgeKind::Cancel);
    NOVA_CHECK(router.BeginRebind(12) && router.Collect({newPad, EventKind::Down, 7}, 20));
    NOVA_CHECK(router.Collect({newPad, EventKind::Up, 7}, 21).Code() == ErrorCode::AlreadyExists);
    NOVA_CHECK(router.Rebinding() == RebindState::Conflict && router.BindingCode(12) == 5 &&
               map.Bindings()[map.BindingIndex(12)].primaryCode == 4);
    NOVA_CHECK(router.BeginRebind(12, 27, 1) && router.Step(9) && router.Rebinding() == RebindState::Canceled);
    auto third = NOVA_GET(router.Connect(DeviceKind::Gamepad, 22));
    auto fourth = NOVA_GET(router.Connect(DeviceKind::Gamepad, 23));
    NOVA_CHECK(NOVA_GET(router.PadSlot(third)) == 2 && NOVA_GET(router.PadSlot(fourth)) == 3);
    NOVA_CHECK(router.Connect(DeviceKind::Gamepad, 24).Code() == ErrorCode::OutOfCapacity);
    NOVA_CHECK(router.BeginRebind(12) && router.Collect({third, EventKind::Down, 6}, 25));
    NOVA_CHECK(router.Collect({third, EventKind::Disconnect}, 26) && router.Rebinding() == RebindState::Canceled);
    NOVA_CHECK(router.Collect({third, EventKind::Up, 6}, 27).Code() == ErrorCode::InvalidHandle &&
               router.BindingCode(12) == 5);
    Pass("ROUTE-04");
}
#if defined(__GNUC__) || defined(__clang__)
__attribute__((noinline))
#endif
void C14Contract(AllocatorContext a, const ActionMap& map) {
    // 1. 64-bit hi/lo hostUs crossing 2^32 + clock rollback observation.
    {
        RawQueue q;
        NOVA_CHECK(q.Initialize(a, 16));
        const uint64_t t0 = ComposeHostUs(0u, 0xFFFFFFF0u);
        const uint64_t t1 = ComposeHostUs(0u, 0xFFFFFFFFu);
        const uint64_t t2 = ComposeHostUs(1u, 0x00000010u);
        uint32_t hi = 0;
        uint32_t lo = 0;
        SplitHostUs(t2, hi, lo);
        NOVA_CHECK(hi == 1u && lo == 0x10u);
        const DeviceId kb = NOVA_GET(q.Connect(DeviceKind::Keyboard, t0, {}));
        NOVA_CHECK(q.Push({kb, EventKind::Down, 32}, t1, {}));
        NOVA_CHECK(q.Push({kb, EventKind::Up, 32}, t2, {}));
        NOVA_CHECK(q.Push({kb, EventKind::Down, 32}, t1, {})); // Rollback!
        RawEvent r0{}, r1{}, r2{}, r3{};
        NOVA_CHECK(q.Pop(r0) && q.Pop(r1) && q.Pop(r2) && q.Pop(r3));
        NOVA_CHECK(r0.timestampUs == 0u && r1.timestampUs == 15u && r2.timestampUs == 32u && r3.timestampUs == 32u);
        NOVA_CHECK(q.Stats().clockResets == 1u && q.HighWater() == 4u);
    }

    // 2. Active capture prevents move coalescing (drag-out + back-in) & secondary button Up ignored.
    {
        struct UiCtx {
            uint64_t activeTarget = 123u;
            uint32_t clicks = 0u;
            uint32_t cancels = 0u;
            uint32_t moves = 0u;
            uint32_t hits = 0u;
            InputRouter* reenter = nullptr;
            bool reenterRejected = false;
            static uint64_t Hit(void* ctx, Vec2 v) {
                auto& s = *static_cast<UiCtx*>(ctx);
                ++s.hits;
                if (s.reenter) {
                    auto err = s.reenter->Pump();
                    if (err.Code() == ErrorCode::InvalidState) {
                        s.reenterRejected = true;
                    }
                }
                return Rect2{{0, 0}, {80, 80}}.HasPoint(v) ? s.activeTarget : 0u;
            }
            static void OnPtr(void* ctx, const PointerEvent& ev) {
                auto& s = *static_cast<UiCtx*>(ctx);
                if (ev.kind == EventKind::MouseMove) {
                    ++s.moves;
                } else if (ev.kind == EventKind::Cancel) {
                    ++s.cancels;
                } else if (ev.kind == EventKind::Up && ev.target != 0u && ev.clickEligible) {
                    ++s.clicks;
                }
            }
            static bool EmitUi(void*, const PointerEvent& ev, UiCommandRecord& out) {
                if (ev.kind == EventKind::Up && ev.target != 0u && ev.clickEligible) {
                    out.commandId = 9001u;
                    out.target = ev.target;
                    return true;
                }
                return false;
            }
        } ui{};

        InputRouter router;
        RouteHooks hooks{&ui, UiCtx::Hit, UiCtx::OnPtr, nullptr, UiCtx::EmitUi};
        NOVA_CHECK(router.Initialize(a, kScope, map, InputSource::Live, 64, hooks));
        NOVA_CHECK(router.SetSurface(Screen()));
        const DeviceId mouse = NOVA_GET(router.Connect(DeviceKind::Mouse, 1));
        const DeviceId kb = NOVA_GET(router.Connect(DeviceKind::Keyboard, 2));

        // Reentrancy guard check.
        ui.reenter = &router;
        NOVA_CHECK(router.Collect({mouse, EventKind::MouseMove, 0, {120, 40}}, 3) && router.Pump());
        NOVA_CHECK(ui.reenterRejected);
        ui.reenter = nullptr;

        // Drag out and drag back in WITHOUT pumping in between: RawQueue must preserve outside move!
        ui.moves = 0;
        NOVA_CHECK(router.Collect({mouse, EventKind::Down, 1, {120, 40}}, 10));
        NOVA_CHECK(router.Collect({mouse, EventKind::MouseMove, 0, {500, 300}}, 11)); // Outside button
        NOVA_CHECK(router.Collect({mouse, EventKind::MouseMove, 0, {120, 40}}, 12));  // Back inside
        NOVA_CHECK(router.Collect({mouse, EventKind::Up, 2, {120, 40}}, 13));         // Secondary Up ignored!
        NOVA_CHECK(router.Pump() && router.CaptureCount() == 1 && ui.moves == 2 && ui.clicks == 0);
        NOVA_CHECK(router.Collect({mouse, EventKind::Up, 1, {120, 40}}, 14) && router.Pump());
        NOVA_CHECK(router.CaptureCount() == 0 && ui.clicks == 0);

        // Fresh Down + Up inside button => 1 click + 1 UI command; test BeginStep / RollbackStep / Retry / CommitStep!
        NOVA_CHECK(router.Collect({kb, EventKind::Down, 32}, 20)); // kJump (buffered=3)
        NOVA_CHECK(router.Collect({mouse, EventKind::Down, 1, {120, 40}}, 21));
        NOVA_CHECK(router.Collect({mouse, EventKind::Up, 1, {120, 40}}, 22));
        const ActionFrame* cand1 = NOVA_GET(router.BeginStep(1));
        NOVA_CHECK(router.Tick() == 0 && router.Phase() == StepPhase::CandidateOpen);
        NOVA_CHECK(Get(cand1, kJump).buffered && router.ConsumeBuffered(kJump) && !router.ConsumeBuffered(kJump));
        UiCommandRecord cmd{};
        NOVA_CHECK(router.ConsumeNextUiCommand(cmd) && cmd.commandId == 9001u && cmd.target == 123u);
        NOVA_CHECK(!router.ConsumeNextUiCommand(cmd));
        const uint32_t hitsBeforeRollback = ui.hits;
        // Late event queued while candidate open is isolated for tick 2.
        NOVA_CHECK(router.Collect({kb, EventKind::Down, 'D'}, 25));
        NOVA_CHECK(router.Metrics().lateEvents == 1u);
        NOVA_CHECK(router.RollbackStep(1) && router.Phase() == StepPhase::RollbackPendingRetry && router.Tick() == 0);

        // A host release after the rollback also belongs to tick 2. Keep
        // both edges there, even if the retry has no immediate successor.
        NOVA_CHECK(router.Collect({kb, EventKind::Up, 'D'}, 26));
        NOVA_CHECK(router.Collect({kb, EventKind::Down, 'D'}, 27));
        NOVA_CHECK(router.Metrics().lateEvents == 3u);
        NOVA_CHECK(router.Pump().Code() == ErrorCode::InvalidState);

        // Retry tick 1: identical candidate, zero re-hit-test, restored buffer & UI cursor!
        const ActionFrame* retry1 = NOVA_GET(router.BeginStep(1));
        NOVA_CHECK(ui.hits == hitsBeforeRollback);
        NOVA_CHECK(Get(retry1, kJump).buffered && !Get(retry1, kMove).held);
        NOVA_CHECK(router.ConsumeBuffered(kJump) && !router.ConsumeBuffered(kJump));
        NOVA_CHECK(router.ConsumeNextUiCommand(cmd) && cmd.commandId == 9001u);
        const ActionFrame* pub1 = NOVA_GET(router.CommitStep(1));
        NOVA_CHECK(pub1->Tick() == 1 && router.Tick() == 1 && router.Phase() == StepPhase::Idle);

        // Tick 2 picks up isolated late 'D' key.
        const ActionFrame* pub2 = NOVA_GET(router.Step(2));
        NOVA_CHECK(Get(pub2, kMove).held && Get(pub2, kMove).x == 32767);
        NOVA_CHECK(pub2->Edges().Size() == 3u && pub2->Edges()[0].kind == EdgeKind::Press &&
                   pub2->Edges()[1].kind == EdgeKind::Release && pub2->Edges()[2].kind == EdgeKind::Press);

        // CancelTarget / CancelCapture / CancelAllCaptures each cancel once.
        NOVA_CHECK(router.Collect({mouse, EventKind::Down, 1, {120, 40}}, 30) && router.Pump());
        NOVA_CHECK(router.CancelTarget(123u) && router.CancelTarget(123u) && ui.cancels == 1u && !router.CaptureCount());

        // MemoryReport non-zero & consistent limits.
        const RouterMemoryReport mem = router.MemoryReport();
        NOVA_CHECK(mem.deviceLimit == 16 && mem.padLimit == 4 && mem.captureLimit == 32 && mem.contextLimit == 16 &&
                   mem.actionLimit == 64 && mem.bindingLimit == 256 && mem.edgeLimit == 4096 &&
                   mem.queueCapacity == 64 && mem.totalRouterBytes > mem.queueBufferBytes);
    }

    // 3. Explicit empty ActionMap (generic UI routing only) + InjectBatch preflight + ComputeBufferTicks.
    {
        NOVA_CHECK(ComputeBufferTicks(0.0f, 60u) == 0u && ComputeBufferTicks(0.05f, 60u) == 3u &&
                   ComputeBufferTicks(0.051f, 60u) == 4u);
        ActionMap emptyMap;
        NOVA_CHECK(emptyMap.LoadEmpty(a) && emptyMap.IsExplicitEmpty() && emptyMap.Actions().IsEmpty());
        InputRouter generic;
        NOVA_CHECK(generic.Initialize(a, kScope, emptyMap, InputSource::Live, 4));
        const DeviceId kb = NOVA_GET(generic.Connect(DeviceKind::Keyboard, 1));
        HostEvent batch[2] = {{kb, EventKind::Down, 'A'}, {kb, EventKind::Up, 'A'}};
        uint64_t times[2] = {2u, 3u};
        InputScope wrongScope = kScope;
        ++wrongScope.world;
        NOVA_CHECK(generic.InjectBatch(wrongScope, 1, {batch, 2}, {times, 2}).Code() == ErrorCode::VersionMismatch);
        NOVA_CHECK(generic.InjectBatch(kScope, 2, {batch, 2}, {times, 2}).Code() == ErrorCode::VersionMismatch);
        NOVA_CHECK(generic.InjectBatch(kScope, 1, {batch, 2}, {times, 2}));
        NOVA_CHECK(generic.InjectBatch(kScope, 1, {batch, 2}, {times, 2}).Code() == ErrorCode::AlreadyExists);
        const ActionFrame* f1 = NOVA_GET(generic.Step(1));
        NOVA_CHECK(f1->Actions().IsEmpty() && f1->Edges().IsEmpty());
    }
    Pass("C14-01");
}
#if defined(__GNUC__) || defined(__clang__)
__attribute__((noinline))
#endif
void PointerChannels(AllocatorContext a) {
    const ActionDef defs[] = {
        {6, ActionValueType::Pointer, AggregateMode::LastChanged, 0, 1},
        {7, ActionValueType::Axis1D, AggregateMode::SumClamp, 0, 1},
        {11, ActionValueType::Pointer, AggregateMode::LastChanged, 0, 1},
        {12, ActionValueType::Pointer, AggregateMode::LastChanged, 0, 1},
        {3, ActionValueType::Button, AggregateMode::MaxMagnitude, 0, 1},
        {2, ActionValueType::Button, AggregateMode::MaxMagnitude, 4, 1},
        {101, ActionValueType::Button, AggregateMode::MaxMagnitude, 0, 2},
    };
    InputBinding bindings[] = {
        {1, 6, DeviceKind::Mouse, kMouseHoverAndButtons},
        {2, 7, DeviceKind::Mouse, kMouseWheelY},
        {3, 7, DeviceKind::Keyboard, ControlCode(PhysicalKey::Equal), ControlCode(PhysicalKey::Minus)},
        {4, 11, DeviceKind::Touch, kTouchSlotBase},
        {5, 12, DeviceKind::Touch, kTouchSlotBase + 1u},
        {6, 3, DeviceKind::Mouse, ControlCode(PhysicalKey::MouseLeft)},
        {7, 2, DeviceKind::Keyboard, ControlCode(PhysicalKey::ShiftLeft)},
        {8, 101, DeviceKind::Keyboard, ControlCode(PhysicalKey::ShiftLeft)},
    };
    ActionMap map;
    NOVA_CHECK(map.Load(a, {defs, 7}, {bindings, 8}));
    const auto rev = map.Revision();
    bindings[0].primaryCode = kMouseWheelY;
    NOVA_CHECK(map.Load(a, {defs, 7}, {bindings, 8}).Code() == ErrorCode::InvalidArgument);
    NOVA_CHECK(map.Override({2, kMouseHoverAndButtons}).Code() == ErrorCode::InvalidArgument);
    NOVA_CHECK(map.Revision() == rev && map.Bindings()[0].primaryCode == kMouseHoverAndButtons);
    auto trace = MakeUnique<Trace>(a);
    NOVA_CHECK(trace);
    InputRouter router;
    NOVA_CHECK(router.Initialize(a, kScope, map, InputSource::Live, 64, trace->Hooks()));
    NOVA_CHECK(router.SetSurface(Screen()));
    const auto mouse = NOVA_GET(router.Connect(DeviceKind::Mouse, 1));
    const auto touch = NOVA_GET(router.Connect(DeviceKind::Touch, 2));
    const auto key = NOVA_GET(router.Connect(DeviceKind::Keyboard, 3));
    auto menu = NOVA_GET(router.PushContext({20, ContextBlockMode::ConsumeMatched, {}, 2u}));
    NOVA_CHECK(router.Collect({mouse, EventKind::MouseMove, 0, {500, 300}, 1}, 10));
    NOVA_CHECK(router.Collect({mouse, EventKind::Wheel, 0, {0, -120}}, 11));
    NOVA_CHECK(router.Collect({key, EventKind::Down, ControlCode(PhysicalKey::ShiftLeft)}, 12));
    const auto* f = NOVA_GET(router.BeginStep(1));
    NOVA_CHECK(Get(f, 6).Value().ApproxEquals({200, 150}) && !Get(f, 6).held);
    NOVA_CHECK(Get(f, 7).Value().x == -1.0f && Get(f, 7).justPressed && f->WheelDelta().y == -120.0f);
    NOVA_CHECK(Get(f, 2).justPressed && Get(f, 2).buffered && !Get(f, 101).held);
    NOVA_CHECK(router.ConsumeBuffered(2) && !router.ConsumeBuffered(2));
    ActionFrame copy;
    NOVA_CHECK(copy.CopyFrom(a, *f) && router.RollbackStep(1));
    NOVA_CHECK(router.Collect({key, EventKind::Up, ControlCode(PhysicalKey::ShiftLeft)}, 13));
    f = NOVA_GET(router.BeginStep(1));
    Compare(copy, *f);
    NOVA_CHECK(router.ConsumeBuffered(2) && router.CommitStep(1));
    f = NOVA_GET(router.Step(2));
    NOVA_CHECK(Get(f, 7).justReleased && !Get(f, 7).held && f->WheelDelta().y == 0.0f);
    NOVA_CHECK(Get(f, 2).justReleased && !Get(f, 2).buffered);

    NOVA_CHECK(router.Collect({key, EventKind::Down, ControlCode(PhysicalKey::Equal)}, 14));
    NOVA_CHECK(router.Collect({mouse, EventKind::Wheel, kMouseWheelY, {0, -1}}, 15));
    f = NOVA_GET(router.Step(3));
    NOVA_CHECK(!Get(f, 7).held && Get(f, 7).Value().x == 0.0f);
    f = NOVA_GET(router.Step(4));
    NOVA_CHECK(Get(f, 7).held && Get(f, 7).Value().x == 1.0f);
    NOVA_CHECK(router.Collect({key, EventKind::Up, ControlCode(PhysicalKey::Equal)}, 16));
    NOVA_CHECK(router.Collect({mouse, EventKind::Down, 256, {500, 300}, 1}, 17));
    NOVA_CHECK(router.Collect({mouse, EventKind::Down, 257, {500, 300}, 1}, 18));
    f = NOVA_GET(router.Step(5));
    NOVA_CHECK(Get(f, 3).justPressed && Get(f, 6).justPressed);
    NOVA_CHECK(router.Collect({mouse, EventKind::Up, 256, {510, 300}, 1}, 19));
    f = NOVA_GET(router.Step(6));
    NOVA_CHECK(Get(f, 3).justReleased && Get(f, 6).held);
    NOVA_CHECK(router.CancelCapture(mouse, 1));
    f = NOVA_GET(router.Step(7));
    NOVA_CHECK(Get(f, 6).justReleased && f->Edges().Size() == 1 && f->Edges()[0].kind == EdgeKind::Cancel);

    NOVA_CHECK(router.Collect({mouse, EventKind::MouseMove, 0, {120, 40}, 1}, 20));
    NOVA_CHECK(router.Collect({mouse, EventKind::Wheel, 0, {0, 1}}, 21));
    NOVA_CHECK(router.Collect({touch, EventKind::Down, 1, {120, 40}, 2}, 22));
    NOVA_CHECK(router.Collect({touch, EventKind::Down, 1, {600, 260}, 20}, 23));
    NOVA_CHECK(router.Collect({touch, EventKind::Down, 1, {400, 200}, 10}, 24));
    f = NOVA_GET(router.Step(8));
    NOVA_CHECK(f->HoverTarget() == 123 && Get(f, 6).Value().ApproxEquals({0, 0}));
    NOVA_CHECK(!Get(f, 7).held && f->WheelDelta().y == 0.0f && f->Touches().Size() == 3);
    NOVA_CHECK(Get(f, 11).justPressed && Get(f, 11).Value().ApproxEquals({150, 100}));
    NOVA_CHECK(Get(f, 12).justPressed && Get(f, 12).Value().ApproxEquals({250, 130}));
    NOVA_CHECK(router.Collect({touch, EventKind::Up, 1, {400, 200}, 10}, 25));
    f = NOVA_GET(router.Step(9));
    NOVA_CHECK(Get(f, 11).held && !Get(f, 11).justPressed && Get(f, 11).Value().ApproxEquals({250, 130}));
    NOVA_CHECK(Get(f, 12).justReleased && !Get(f, 12).held);
    NOVA_CHECK(router.CancelPointerById(20));
    f = NOVA_GET(router.Step(10));
    NOVA_CHECK(Get(f, 11).justReleased && f->Edges().Size() == 1 && f->Edges()[0].kind == EdgeKind::Cancel);
    NOVA_CHECK(router.CancelAllCaptures(true));

    router.PopContext(menu);
    auto gameplay = NOVA_GET(router.PushContext({20, ContextBlockMode::BlockLower, {}, 1u}));
    NOVA_CHECK(router.Collect({key, EventKind::Down, ControlCode(PhysicalKey::ShiftLeft)}, 26));
    NOVA_CHECK(router.Collect({touch, EventKind::Down, 1, {600, 260}, 30}, 27));
    NOVA_CHECK(router.Collect({mouse, EventKind::MouseMove, 0, {500, 300}, 1}, 28));
    NOVA_CHECK(router.Collect({mouse, EventKind::Wheel, 0, {0, 1}}, 29));
    f = NOVA_GET(router.Step(11));
    NOVA_CHECK(!Get(f, 2).held && Get(f, 101).justPressed && !Get(f, 11).held && !Get(f, 7).held);
    router.PopContext(gameplay);
    f = NOVA_GET(router.Step(12));
    NOVA_CHECK(!Get(f, 11).held && !Get(f, 7).held && !Get(f, 2).held && !router.CaptureCount());
    NOVA_CHECK(router.Collect({touch, EventKind::Down, 1, {600, 260}, 30}, 30));
    f = NOVA_GET(router.Step(13));
    NOVA_CHECK(Get(f, 11).justPressed);
    NOVA_CHECK(router.Collect({touch, EventKind::Cancel, 0, {}, 30}, 31));
    f = NOVA_GET(router.Step(14));
    NOVA_CHECK(Get(f, 11).justReleased && !router.CaptureCount());
    NOVA_CHECK(router.Collect({mouse, EventKind::Wheel, 0, {0, 120}}, 32));
    NOVA_CHECK(router.Collect({mouse, EventKind::Wheel, 0, {0, -120}}, 33));
    f = NOVA_GET(router.Step(15));
    NOVA_CHECK(!Get(f, 7).held && f->WheelDelta().y == 0.0f);
}


void Wp05FullInput(AllocatorContext a) {
    // Replacing a world keeps transport identity, held-control suppression and
    // the monotonic step clock, while dropping every outgoing frame and command.
    {
        const auto mapping = Mapping(a);
        InputRouter router;
        NOVA_CHECK(router.Initialize(a, kScope, mapping, InputSource::Live, 64));
        NOVA_CHECK(router.SetSurface(Screen()));
        auto kb = NOVA_GET(router.Connect(DeviceKind::Keyboard, 1));
        auto touch = NOVA_GET(router.Connect(DeviceKind::Touch, 2));
        auto pad = NOVA_GET(router.Connect(DeviceKind::Gamepad, 3));
        const ActionId move[]{kMove};
        auto barrier = NOVA_GET(router.PushContext({20, ContextBlockMode::BlockLower, {move, 1}}));
        NOVA_CHECK(router.Collect({kb, EventKind::Down, 32}, 4));
        NOVA_CHECK(router.Collect({touch, EventKind::Down, 1, {500, 300}, 1}, 5));
        NOVA_CHECK(router.Collect({pad, EventKind::Axis, 9, {1, 0}}, 6));
        UiCommandRecord cmd{};
        cmd.world = kScope.world;
        cmd.commandId = 1;
        NOVA_CHECK(router.StageUiCommand(cmd));
        const auto* frame = NOVA_GET(router.Step(1));
        NOVA_CHECK(Get(frame, kJump).held && Get(frame, kThrottle).held);
        NOVA_CHECK(router.CaptureCount() == 1u && router.PublishedUiCommands().Size() == 1u);
        NOVA_CHECK(router.StageUiCommand(cmd));
        NOVA_CHECK(router.BeginStep(2) && router.RollbackStep(2));
        NOVA_CHECK(router.Collect({touch, EventKind::Down, 1, {500, 300}, 2}, 7));
        const uint64_t nextWorld = 0x20001u;
        router.EnterWorld(nextWorld);
        const auto scope = router.MemoryReport().scope;
        NOVA_CHECK(scope.session == kScope.session && scope.world == nextWorld && scope.player == kScope.player);
        NOVA_CHECK(router.Tick() == 1u && router.Phase() == StepPhase::Idle && !router.CandidateFrame());
        NOVA_CHECK(!router.CaptureCount() && barrier.Active() && router.PublishedUiCommands().IsEmpty());
        NOVA_CHECK(router.StageUiCommand(cmd).Code() == ErrorCode::VersionMismatch);
        NOVA_CHECK(router.Collect({kb, EventKind::Down, 32}, 8));
        NOVA_CHECK(router.Collect({kb, EventKind::Down, 'D'}, 9));
        NOVA_CHECK(router.Collect({pad, EventKind::Axis, 9, {1, 0}}, 10));
        frame = NOVA_GET(router.Step(2));
        NOVA_CHECK(frame->Scope() == scope && frame->Edges().IsEmpty() && frame->Touches().IsEmpty());
        NOVA_CHECK(!Get(frame, kJump).held && !Get(frame, kJump).buffered && !Get(frame, kMove).held);
        NOVA_CHECK(!Get(frame, kThrottle).held && router.PublishedUiCommands().IsEmpty());
        NOVA_CHECK(router.Collect({kb, EventKind::Up, 32}, 11));
        NOVA_CHECK(router.Collect({pad, EventKind::Axis, 9, {0, 0}}, 12));
        router.EnterWorld(nextWorld + 1u);
        NOVA_CHECK(router.Collect({kb, EventKind::Down, 32}, 13));
        NOVA_CHECK(router.Collect({pad, EventKind::Axis, 9, {1, 0}}, 14));
        frame = NOVA_GET(router.Step(3));
        NOVA_CHECK(Get(frame, kJump).justPressed && Get(frame, kThrottle).justPressed);
        router.PopContext(barrier);
        NOVA_CHECK(!barrier.Active());
        NOVA_CHECK(router.OnHostSuspend(15, true));
        router.EnterWorld(nextWorld + 2u);
        NOVA_CHECK(router.Collect({kb, EventKind::Down, 32}, 16));
        NOVA_CHECK(router.Collect({pad, EventKind::Axis, 9, {1, 0}}, 17));
        frame = NOVA_GET(router.Step(4));
        NOVA_CHECK(Get(frame, kJump).justPressed && !Get(frame, kThrottle).held);
    }

    // A host snapshot cannot re-arm an old modifier or a non-matching
    // primary key held across a world boundary.
    {
        const auto ctrl = ControlCode(PhysicalKey::ControlLeft);
        const auto otherCtrl = ControlCode(PhysicalKey::ControlRight);
        const auto key = ControlCode(PhysicalKey::KeyS);
        const ActionDef actions[] = {{kJump}};
        InputBinding bindings[] = {{1, kJump, DeviceKind::Keyboard, key}};
        bindings[0].requiredModifiers = kModCtrl;
        ActionMap map;
        NOVA_CHECK(map.Load(a, {actions, 1}, {bindings, 1}));
        InputRouter router;
        NOVA_CHECK(router.Initialize(a, kScope, map, InputSource::Live, 64));
        const auto kb = NOVA_GET(router.Connect(DeviceKind::Keyboard, 1));
        uint64_t us = 1;
        auto send = [&](uint32_t code, EventKind kind, uint8_t mods) {
            HostEvent event{kb, kind, code};
            event.modifiers = mods;
            NOVA_CHECK(router.Collect(event, ++us));
        };
        send(key, EventKind::Down, kModNone);
        NOVA_CHECK(!Get(NOVA_GET(router.Step(1)), kJump).held);
        router.EnterWorld(kScope.world + 1);
        send(ctrl, EventKind::Down, kModCtrl);
        send(key, EventKind::Down, kModCtrl);
        NOVA_CHECK(!Get(NOVA_GET(router.Step(2)), kJump).justPressed);
        send(key, EventKind::Up, kModCtrl);
        send(key, EventKind::Down, kModCtrl);
        NOVA_CHECK(Get(NOVA_GET(router.Step(3)), kJump).justPressed);
        send(key, EventKind::Up, kModCtrl);
        router.EnterWorld(kScope.world + 2);
        send(key, EventKind::Down, kModCtrl);
        NOVA_CHECK(!Get(NOVA_GET(router.Step(4)), kJump).justPressed);
        send(key, EventKind::Up, kModCtrl);
        send(otherCtrl, EventKind::Down, kModCtrl);
        send(key, EventKind::Down, kModCtrl);
        NOVA_CHECK(Get(NOVA_GET(router.Step(5)), kJump).justPressed);
        send(otherCtrl, EventKind::Up, kModCtrl);
        send(key, EventKind::Up, kModCtrl);
        send(key, EventKind::Down, kModCtrl);
        NOVA_CHECK(!Get(NOVA_GET(router.Step(6)), kJump).justPressed);
        send(key, EventKind::Up, kModCtrl);
        send(ctrl, EventKind::Up, kModNone);
        send(ctrl, EventKind::Down, kModCtrl);
        send(key, EventKind::Down, kModCtrl);
        NOVA_CHECK(Get(NOVA_GET(router.Step(7)), kJump).justPressed);
    }
    PointerChannels(a);
    // 1. ActionFrame stack footprint must stay tiny (m_edges is allocator-managed, not ~100 KiB inline).
    static_assert(sizeof(ActionFrame) < 4096u, "ActionFrame::m_edges must be allocator-managed");

    // 2. Complete W3C physical keycode round-trip + modifier helpers + KeyP behaves as an ordinary key.
    {
        const PhysicalKey sampleKeys[] = {
            PhysicalKey::Backspace,   PhysicalKey::Tab,          PhysicalKey::Enter,        PhysicalKey::Escape,
            PhysicalKey::Space,       PhysicalKey::ArrowLeft,    PhysicalKey::ArrowUp,      PhysicalKey::ArrowRight,
            PhysicalKey::ArrowDown,   PhysicalKey::Digit0,       PhysicalKey::Digit9,       PhysicalKey::KeyA,
            PhysicalKey::KeyP,        PhysicalKey::KeyZ,         PhysicalKey::F1,           PhysicalKey::F12,
            PhysicalKey::F24,         PhysicalKey::Numpad0,      PhysicalKey::NumpadEnter,  PhysicalKey::ShiftLeft,
            PhysicalKey::ShiftRight,  PhysicalKey::ControlLeft,  PhysicalKey::ControlRight, PhysicalKey::AltLeft,
            PhysicalKey::AltRight,    PhysicalKey::MetaLeft,     PhysicalKey::MetaRight,    PhysicalKey::BracketLeft,
            PhysicalKey::Backslash,   PhysicalKey::Quote,        PhysicalKey::Backquote,    PhysicalKey::IntlBackslash,
            PhysicalKey::MouseLeft,   PhysicalKey::MouseRight,   PhysicalKey::MouseMiddle,  PhysicalKey::MouseWheel,
            PhysicalKey::TouchPrimary,
        };
        for (const PhysicalKey k : sampleKeys) {
            const StringView name = W3cCodeFromPhysicalKey(k);
            NOVA_CHECK(!name.IsEmpty());
            NOVA_CHECK(PhysicalKeyFromW3cCode(name) == k);
            NOVA_CHECK(ControlCodeFromW3cCode(name) == ControlCode(k));
        }
        NOVA_CHECK(PhysicalKeyFromW3cCode("UnknownKeyName") == PhysicalKey::None);
        NOVA_CHECK(W3cCodeFromPhysicalKey(PhysicalKey::None).IsEmpty());
        NOVA_CHECK(ModifierBitForCode(ControlCode(PhysicalKey::ShiftLeft)) == kModShift);
        NOVA_CHECK(ModifierBitForCode(ControlCode(PhysicalKey::ShiftRight)) == kModShift);
        NOVA_CHECK(ModifierBitForCode(ControlCode(PhysicalKey::ControlLeft)) == kModCtrl);
        NOVA_CHECK(ModifierBitForCode(ControlCode(PhysicalKey::AltRight)) == kModAlt);
        NOVA_CHECK(ModifierBitForCode(ControlCode(PhysicalKey::MetaLeft)) == kModMeta);
        NOVA_CHECK(!IsModifierCode(ControlCode(PhysicalKey::KeyP)));
    }

    // 3. Cross-context keybinding reuse + declarative project JSON ActionMap + modifiers + KeyP unhijacked.
    {
        const char* kProjectJson = R"json({
            "version": 1,
            "actions": [
                {"id": 1, "type": "Axis2D", "aggregate": "SumClamp", "contextGroup": 1},
                {"id": 2, "type": "Button", "bufferSeconds": 0.05, "fixedHz": 60, "contextGroup": 1},
                {"id": 3, "type": "Button", "contextGroup": 1},
                {"id": 4, "type": "Button", "contextGroup": 1},
                {"id": 5, "type": "Button", "contextGroup": 2},
                {"id": 6, "type": "Button", "contextGroup": 1},
                {"id": 7, "type": "Pointer", "contextGroup": 1}
            ],
            "bindings": [
                {"id": 101, "actionId": 1, "device": "Keyboard", "primary": "KeyD", "negative": "KeyA", "up": "KeyW", "down": "KeyS"},
                {"id": 102, "actionId": 2, "device": "Keyboard", "primary": "Space"},
                {"id": 103, "actionId": 3, "device": "Keyboard", "primary": "KeyP"},
                {"id": 104, "actionId": 4, "device": "Keyboard", "primary": "KeyS", "modifiers": ["Ctrl"]},
                {"id": 105, "actionId": 5, "device": "Keyboard", "primary": "Space"},
                {"id": 106, "actionId": 6, "device": "Mouse", "primary": "MouseRight"},
                {"id": 107, "actionId": 7, "device": "Mouse", "primary": "MouseLeft"},
                {"id": 108, "actionId": 7, "device": "Touch", "primary": "TouchPrimary"}
            ]
        })json";

        ActionMap map;
        NOVA_CHECK(map.LoadFromJson(a, kProjectJson));
        NOVA_CHECK(map.Actions().Size() == 7u && map.Bindings().Size() == 8u);
        NOVA_CHECK(map.Actions()[1].bufferTicks == 3u);
        // Same-context collision still rejected; existing map preserved.
        const uint64_t rev = map.Revision();
        const char* kBadConflictJson = R"json({
            "version": 1,
            "actions": [
                {"id": 1, "contextGroup": 1},
                {"id": 2, "contextGroup": 1}
            ],
            "bindings": [
                {"id": 10, "actionId": 1, "device": "Keyboard", "primary": "Space"},
                {"id": 11, "actionId": 2, "device": "Keyboard", "primary": "Space"}
            ]
        })json";
        NOVA_CHECK(map.LoadFromJson(a, kBadConflictJson).Code() == ErrorCode::AlreadyExists);
        NOVA_CHECK(map.LoadFromJson(a, R"({"version":2,"actions":[],"bindings":[]})").Code() ==
                   ErrorCode::VersionMismatch);
        NOVA_CHECK(map.Revision() == rev && map.Actions().Size() == 7u);

        // Explicit empty JSON map succeeds.
        ActionMap emptyJsonMap;
        NOVA_CHECK(emptyJsonMap.LoadFromJson(a, R"({"version":1,"actions":[],"bindings":[]})"));
        NOVA_CHECK(emptyJsonMap.IsExplicitEmpty());

        auto tracePtr = MakeUnique<Trace>(a);
        NOVA_CHECK(tracePtr);
        auto& trace = *tracePtr;
        InputRouter router;
        NOVA_CHECK(router.Initialize(a, kScope, map, InputSource::Live, 64, trace.Hooks()));
        NOVA_CHECK(router.SetSurface(Screen()));
        const DeviceId kb = NOVA_GET(router.Connect(DeviceKind::Keyboard, 1));
        const DeviceId mouse = NOVA_GET(router.Connect(DeviceKind::Mouse, 2));
        const DeviceId touch = NOVA_GET(router.Connect(DeviceKind::Touch, 3));

        // Block Menu context (group 2) during Gameplay -> Space fires Gameplay action 2 only, KeyP fires action 3!
        auto blockMenu = NOVA_GET(router.PushContext({10, ContextBlockMode::BlockLower, {}, 2u}));
        NOVA_CHECK(router.Collect({kb, EventKind::Down, ControlCode(PhysicalKey::Space)}, 10));
        NOVA_CHECK(router.Collect({kb, EventKind::Down, ControlCode(PhysicalKey::KeyP)}, 11));
        const ActionFrame* f1 = NOVA_GET(router.Step(1));
        NOVA_CHECK(Get(f1, 2).held && !Get(f1, 5).held && Get(f1, 3).held);
        NOVA_CHECK(router.Collect({kb, EventKind::Up, ControlCode(PhysicalKey::Space)}, 12));
        NOVA_CHECK(router.Collect({kb, EventKind::Up, ControlCode(PhysicalKey::KeyP)}, 13));
        NOVA_CHECK(router.Step(2));
        router.PopContext(blockMenu);

        // Switch to Menu: block Gameplay (group 1) -> Space fires Menu action 5 only!
        auto blockGameplay = NOVA_GET(router.PushContext({10, ContextBlockMode::BlockLower, {}, 1u}));
        NOVA_CHECK(router.Collect({kb, EventKind::Down, ControlCode(PhysicalKey::Space)}, 14));
        const ActionFrame* f3 = NOVA_GET(router.Step(3));
        NOVA_CHECK(!Get(f3, 2).held && Get(f3, 5).held);
        NOVA_CHECK(router.Collect({kb, EventKind::Up, ControlCode(PhysicalKey::Space)}, 15));
        NOVA_CHECK(router.Step(4));
        router.PopContext(blockGameplay);

        // Modifier bits (ShiftL + ShiftR partial release stays shifted) + Ctrl+S binding.
        NOVA_CHECK(router.Collect({kb, EventKind::Down, ControlCode(PhysicalKey::ShiftLeft)}, 20));
        NOVA_CHECK(router.Collect({kb, EventKind::Down, ControlCode(PhysicalKey::ShiftRight)}, 21));
        NOVA_CHECK(router.Collect({kb, EventKind::Up, ControlCode(PhysicalKey::ShiftLeft)}, 22));
        NOVA_CHECK(router.Collect({kb, EventKind::Down, ControlCode(PhysicalKey::ControlLeft)}, 23));
        NOVA_CHECK(router.Collect({kb, EventKind::Down, ControlCode(PhysicalKey::KeyS)}, 24));
        const ActionFrame* f5 = NOVA_GET(router.Step(5));
        NOVA_CHECK((f5->Modifiers() & (kModShift | kModCtrl)) == (kModShift | kModCtrl));
        NOVA_CHECK(Get(f5, 4).held);
        // Releasing Ctrl BEFORE S, then releasing S still releases Ctrl+S cleanly (no stuck state!).
        NOVA_CHECK(router.Collect({kb, EventKind::Up, ControlCode(PhysicalKey::ControlLeft)}, 25));
        NOVA_CHECK(router.Collect({kb, EventKind::Up, ControlCode(PhysicalKey::KeyS)}, 26));
        NOVA_CHECK(router.Collect({kb, EventKind::Up, ControlCode(PhysicalKey::ShiftRight)}, 27));
        const ActionFrame* f6 = NOVA_GET(router.Step(6));
        NOVA_CHECK(f6->Modifiers() == kModNone && !Get(f6, 4).held);

        // OnHostSuspend clears digital physical key bits (Alt-Tab without keyup -> first keypress responds!).
        NOVA_CHECK(router.Collect({kb, EventKind::Down, ControlCode(PhysicalKey::KeyD)}, 30));
        NOVA_CHECK(Get(NOVA_GET(router.Step(7)), 1).x == 32767);
        NOVA_CHECK(router.OnHostSuspend(31, true));
        NOVA_CHECK(!Get(NOVA_GET(router.Step(8)), 1).held);
        // OS repeat is still ignored; fresh non-repeat Down('D') responds immediately!
        NOVA_CHECK(router.Collect({kb, EventKind::Down, ControlCode(PhysicalKey::KeyD), {}, 0, true}, 32));
        NOVA_CHECK(!Get(NOVA_GET(router.Step(9)), 1).held);
        NOVA_CHECK(router.Collect({kb, EventKind::Down, ControlCode(PhysicalKey::KeyD)}, 33));
        NOVA_CHECK(Get(NOVA_GET(router.Step(10)), 1).justPressed && Get(router.PublishedFrame(), 1).x == 32767);
        NOVA_CHECK(router.Collect({kb, EventKind::Up, ControlCode(PhysicalKey::KeyD)}, 34));
        NOVA_CHECK(router.Step(11));

        // Hover pointer + EventKind::Wheel (game surface accumulation & per-step reset, plus UI wheel routing).
        NOVA_CHECK(router.Collect({mouse, EventKind::MouseMove, 0, {500.0f, 300.0f}}, 40));
        NOVA_CHECK(router.Collect({mouse, EventKind::Wheel, ControlCode(PhysicalKey::MouseWheel), {0.0f, -120.0f}}, 41));
        NOVA_CHECK(router.Collect({mouse, EventKind::Wheel, ControlCode(PhysicalKey::MouseWheel), {10.0f, -60.0f}}, 42));
        NOVA_CHECK(router.Collect({kb, EventKind::Wheel, 1, {0.0f, 1.0f}}, 43).Code() == ErrorCode::InvalidArgument);
        const ActionFrame* f12 = NOVA_GET(router.Step(12));
        NOVA_CHECK(f12->HasHover() && f12->HoverTarget() == 0u && f12->HoverPosition().ApproxEquals({200.0f, 150.0f}));
        NOVA_CHECK(f12->WheelDelta().ApproxEquals({10.0f, -180.0f}));
        // Next step resets wheel impulse to zero while preserving hover!
        const ActionFrame* f13 = NOVA_GET(router.Step(13));
        NOVA_CHECK(f13->WheelDelta().ApproxEquals({0.0f, 0.0f}) && f13->HasHover());

        // Concurrent mouse buttons on game surface: MouseLeft + MouseRight simultaneously held, release Left first!
        NOVA_CHECK(router.Collect({mouse, EventKind::Down, ControlCode(PhysicalKey::MouseLeft), {500.0f, 300.0f}, 1u}, 50));
        NOVA_CHECK(router.Collect({mouse, EventKind::Down, ControlCode(PhysicalKey::MouseRight), {500.0f, 300.0f}, 1u}, 51));
        const ActionFrame* f14 = NOVA_GET(router.Step(14));
        NOVA_CHECK(Get(f14, 7).held && Get(f14, 6).held && router.CaptureCount() == 2u);
        NOVA_CHECK(router.Collect({mouse, EventKind::Up, ControlCode(PhysicalKey::MouseLeft), {520.0f, 300.0f}, 1u}, 52));
        const ActionFrame* f15 = NOVA_GET(router.Step(15));
        NOVA_CHECK(!Get(f15, 7).held && Get(f15, 6).held && router.CaptureCount() == 1u);
        NOVA_CHECK(f15->Edges().Size() == 1u && f15->Edges()[0].kind == EdgeKind::Release);
        NOVA_CHECK(router.Collect({mouse, EventKind::Up, ControlCode(PhysicalKey::MouseRight), {520.0f, 300.0f}, 1u}, 53));
        const ActionFrame* f16 = NOVA_GET(router.Step(16));
        NOVA_CHECK(!Get(f16, 7).held && !Get(f16, 6).held && router.CaptureCount() == 0u);
        NOVA_CHECK(f16->Edges().Size() == 1u && f16->Edges()[0].kind == EdgeKind::Release);

        // Multi-touch snapshot + pointercancel with code=0 and CancelPointerById never stuck!
        NOVA_CHECK(router.Collect({touch, EventKind::Down, ControlCode(PhysicalKey::TouchPrimary), {400.0f, 200.0f}, 20u}, 60));
        NOVA_CHECK(router.Collect({touch, EventKind::Down, ControlCode(PhysicalKey::TouchPrimary), {600.0f, 260.0f}, 10u}, 61));
        const ActionFrame* f17 = NOVA_GET(router.Step(17));
        NOVA_CHECK(router.ActiveTouchCount() == 2u && f17->Touches().Size() == 2u);
        NOVA_CHECK(f17->Touches()[0].pointer == 10u && f17->Touches()[1].pointer == 20u);
        // Cancel finger 10 with code=0, cancel finger 20 via CancelPointerById -> 0 stuck captures!
        NOVA_CHECK(router.Collect({touch, EventKind::Cancel, 0u, {0.0f, 0.0f}, 10u}, 62));
        NOVA_CHECK(router.CancelPointerById(20u));
        const ActionFrame* f18 = NOVA_GET(router.Step(18));
        NOVA_CHECK(router.ActiveTouchCount() == 0u && router.CaptureCount() == 0u && f18->Touches().IsEmpty() &&
                   !Get(f18, 7).held);
        NOVA_CHECK(f18->Edges().Size() == 1u && f18->Edges()[0].kind == EdgeKind::Cancel);

        // Security & numeric bounds hardening regressions (LimitMagnitude/Process finite guards,
        // JSON duplicate-key/missing-version rejection, InjectBatch intra-batch Disconnect preflight).
        const Vec2 hugeLimited = LimitMagnitude({1e30f, 1e30f});
        NOVA_CHECK(isfinite(hugeLimited.x) && isfinite(hugeLimited.y) && AbsFloat(hugeLimited.Length() - 1.0f) < 1e-4f);
        const Vec2 nanLimited = LimitMagnitude({NAN, 0.0f});
        NOVA_CHECK(nanLimited.x == 0.0f && nanLimited.y == 0.0f);
        InputBinding tmpBind{1, 1, DeviceKind::Gamepad, 1};
        const Sample nanSample = Process(tmpBind, ActionValueType::Axis2D, {NAN, INFINITY}, false, 1);
        NOVA_CHECK(!nanSample.held && nanSample.value.x == 0.0f && nanSample.value.y == 0.0f);
        NOVA_CHECK(map.LoadFromJson(a, R"({"actions":[],"bindings":[]})").Code() == ErrorCode::InvalidArgument);
        NOVA_CHECK(map.LoadFromJson(a, R"({"version":1,"actions":[{"id":1,"id":2}],"bindings":[]})").Code() ==
                   ErrorCode::DuplicateKey);
        {
            InputRouter injRouter;
            NOVA_CHECK(injRouter.Initialize(a, kScope, map, InputSource::Live, 16));
            const DeviceId dev0 = NOVA_GET(injRouter.Connect(DeviceKind::Keyboard, 1));
            const HostEvent badBatch[2] = {{dev0, EventKind::Disconnect}, {dev0, EventKind::Down, 'A'}};
            const uint64_t badTs[2] = {2u, 3u};
            NOVA_CHECK(injRouter.InjectBatch(kScope, 1u, {badBatch, 2}, {badTs, 2}).Code() == ErrorCode::InvalidHandle);
            // Must remain connected (zero partial enqueue) and still accept a valid batch on tick 1!
            const HostEvent goodBatch[1] = {{dev0, EventKind::Down, ControlCode(PhysicalKey::Space)}};
            const uint64_t goodTs[1] = {4u};
            NOVA_CHECK(injRouter.InjectBatch(kScope, 1u, {goodBatch, 1}, {goodTs, 1}));
        }

        // ActionFrame::CopyFrom into allocator-managed local frame + SetActionMap hot-swap.
        ActionFrame copied;
        NOVA_CHECK(copied.CopyFrom(a, *f18));
        Compare(copied, *f18);
        NOVA_CHECK(router.SetActionMap(emptyJsonMap));
        const ActionFrame* f19 = NOVA_GET(router.Step(19));
        NOVA_CHECK(f19->Actions().IsEmpty());
    }
    Pass("WP05-01");
}
} // namespace
int main() {
    HeapAllocator heap;
    const auto a = heap.Context();
    {
        const auto map = Mapping(a);
        Devices(a);
        Ring(a, map);
        Registry(a);
        Processors(a, map);
        Contexts(a, map);
        Capture(a, map);
        Steps(a, map);
        Replay(a, map);
        Pads(a, map);
        C14Contract(a, map);
        Wp05FullInput(a);
    }
    NOVA_CHECK(!heap.ActiveBytes() && !heap.ActiveCount() && !heap.InvalidDeallocationCount() &&
               !heap.CrossContextDeallocationCount());
    printf("NOVA_INPUT_TESTS groups=%u checks=%u leaks=0\n", groups, checks);
    return groups == 11 ? 0 : 1;
}

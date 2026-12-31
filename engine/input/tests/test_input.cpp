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
#elif defined(_MSC_VER)
#define NOVA_TEST_NOINLINE __declspec(noinline)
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

void Wave9InputUpgrades(AllocatorContext a) {
    constexpr ActionId kActMove = 10;
    constexpr ActionId kActJump = 11;
    constexpr ActionId kActAttack = 12;
    constexpr ActionId kActDash = 13;
    constexpr ActionId kActUp = 14;
    constexpr ActionId kActMenuConfirm = 15;

    // 1. Transactional ActionMap rebinding (Reject / Swap / Overwrite / Rollback / ContextGroup).
    {
        ActionDef actions[] = {
            {kActMove, ActionValueType::Axis2D, AggregateMode::MaxMagnitude, 0, 1u},
            {kActJump, ActionValueType::Button, AggregateMode::MaxMagnitude, 3, 1u},
            {kActAttack, ActionValueType::Button, AggregateMode::MaxMagnitude, 2, 1u},
            {kActDash, ActionValueType::Button, AggregateMode::MaxMagnitude, 0, 1u},
            {kActMenuConfirm, ActionValueType::Button, AggregateMode::MaxMagnitude, 0, 2u},
        };
        InputBinding bindings[] = {
            {100, kActMove, DeviceKind::Keyboard, ControlCode(PhysicalKey::KeyD), ControlCode(PhysicalKey::KeyA),
             ControlCode(PhysicalKey::KeyW), ControlCode(PhysicalKey::KeyS)},
            {101, kActJump, DeviceKind::Keyboard, ControlCode(PhysicalKey::Space)},
            {102, kActAttack, DeviceKind::Keyboard, ControlCode(PhysicalKey::KeyJ)},
            {103, kActDash, DeviceKind::Keyboard, ControlCode(PhysicalKey::KeyK)},
            {104, kActMenuConfirm, DeviceKind::Keyboard, ControlCode(PhysicalKey::Enter)},
        };
        ActionMap map;
        NOVA_CHECK(map.Load(a, {actions, 5}, {bindings, 5}));
        const uint64_t rev0 = map.Revision();

        // Guardrails: cannot stage or commit before BeginRebind.
        NOVA_CHECK(!map.IsRebindTransactionActive());
        NOVA_CHECK(map.StageRebind({101, ControlCode(PhysicalKey::KeyF)}).Code() == ErrorCode::InvalidState);
        NOVA_CHECK(map.CommitRebind().Code() == ErrorCode::InvalidState);

        // Begin -> Stage -> Rollback leaves committed bindings & revision untouched.
        NOVA_CHECK(map.BeginRebind());
        NOVA_CHECK(map.IsRebindTransactionActive());
        NOVA_CHECK(map.BeginRebind().Code() == ErrorCode::InvalidState);
        NOVA_CHECK(map.Override({101, ControlCode(PhysicalKey::KeyF)}).Code() == ErrorCode::InvalidState);
        auto stagedOk = NOVA_GET(map.StageRebind({101, ControlCode(PhysicalKey::KeyF)}));
        NOVA_CHECK(!stagedOk.swapped && !stagedOk.overwritten && stagedOk.conflictingBindingId == 0u);
        NOVA_CHECK(map.StagedBindings()[map.BindingIndex(101)].primaryCode == ControlCode(PhysicalKey::KeyF));
        NOVA_CHECK(map.Bindings()[map.BindingIndex(101)].primaryCode == ControlCode(PhysicalKey::Space));
        NOVA_CHECK(map.Revision() == rev0);
        map.RollbackRebind();
        NOVA_CHECK(!map.IsRebindTransactionActive());
        NOVA_CHECK(map.Bindings()[map.BindingIndex(101)].primaryCode == ControlCode(PhysicalKey::Space));
        NOVA_CHECK(map.Revision() == rev0);

        // Conflict policy: Reject -> leaves staged state unchanged; Swap -> exchanges keys atomically.
        NOVA_CHECK(map.BeginRebind());
        NOVA_CHECK(map.StageRebind({101, ControlCode(PhysicalKey::KeyJ)}, RebindConflictPolicy::Reject).Code() ==
                   ErrorCode::AlreadyExists);
        NOVA_CHECK(map.StagedBindings()[map.BindingIndex(101)].primaryCode == ControlCode(PhysicalKey::Space));
        NOVA_CHECK(map.StagedBindings()[map.BindingIndex(102)].primaryCode == ControlCode(PhysicalKey::KeyJ));

        // Incompatible composite-vs-single swap rejected cleanly without corruption.
        NOVA_CHECK(map.StageRebind({101, ControlCode(PhysicalKey::KeyW)}, RebindConflictPolicy::Swap).Code() ==
                   ErrorCode::AlreadyExists);

        // Valid Swap between Jump (Space) and Attack (KeyJ).
        const RebindConflictInfo swapInfo =
            NOVA_GET(map.StageRebind({101, ControlCode(PhysicalKey::KeyJ)}, RebindConflictPolicy::Swap));
        NOVA_CHECK(swapInfo.swapped && !swapInfo.overwritten && swapInfo.targetBindingId == 101u &&
                   swapInfo.conflictingBindingId == 102u && swapInfo.conflictingActionId == kActAttack &&
                   swapInfo.conflictingCode == ControlCode(PhysicalKey::KeyJ));
        NOVA_CHECK(map.StagedBindings()[map.BindingIndex(101)].primaryCode == ControlCode(PhysicalKey::KeyJ));
        NOVA_CHECK(map.StagedBindings()[map.BindingIndex(102)].primaryCode == ControlCode(PhysicalKey::Space));

        // Distinct non-zero context groups (Menu=2 vs Gameplay=1) allow reusing Space with zero conflict.
        const RebindConflictInfo crossGroup =
            NOVA_GET(map.StageRebind({104, ControlCode(PhysicalKey::Space)}, RebindConflictPolicy::Reject));
        NOVA_CHECK(!crossGroup.swapped && !crossGroup.overwritten && crossGroup.conflictingBindingId == 0u);

        // Overwrite policy: rebinding Dash to Space clears Attack's binding (unbound primaryCode == 0).
        const RebindConflictInfo owInfo =
            NOVA_GET(map.StageRebind({103, ControlCode(PhysicalKey::Space)}, RebindConflictPolicy::Overwrite));
        NOVA_CHECK(owInfo.overwritten && !owInfo.swapped && owInfo.conflictingBindingId == 102u);
        NOVA_CHECK(map.StagedBindings()[map.BindingIndex(103)].primaryCode == ControlCode(PhysicalKey::Space));
        NOVA_CHECK(map.StagedBindings()[map.BindingIndex(102)].primaryCode == 0u);

        // Commit atomically applies staged table and increments revision.
        NOVA_CHECK(map.CommitRebind());
        NOVA_CHECK(!map.IsRebindTransactionActive());
        NOVA_CHECK(map.Revision() == rev0 + 1u);
        NOVA_CHECK(map.Bindings()[map.BindingIndex(101)].primaryCode == ControlCode(PhysicalKey::KeyJ));
        NOVA_CHECK(map.Bindings()[map.BindingIndex(102)].primaryCode == 0u);
        NOVA_CHECK(map.Bindings()[map.BindingIndex(103)].primaryCode == ControlCode(PhysicalKey::Space));
        NOVA_CHECK(map.Bindings()[map.BindingIndex(104)].primaryCode == ControlCode(PhysicalKey::Space));
    }

    // 2. InputRouter transactional rebinding + named profile switching without corrupting held-key edges.
    {
        ActionDef actions[] = {
            {kActMove, ActionValueType::Axis2D},
            {kActJump, ActionValueType::Button},
            {kActAttack, ActionValueType::Button},
            {kActDash, ActionValueType::Button},
        };
        InputBinding defaultBindings[] = {
            {200, kActMove, DeviceKind::Keyboard, ControlCode(PhysicalKey::KeyD), ControlCode(PhysicalKey::KeyA),
             ControlCode(PhysicalKey::KeyW), ControlCode(PhysicalKey::KeyS)},
            {201, kActJump, DeviceKind::Keyboard, ControlCode(PhysicalKey::Space)},
            {202, kActAttack, DeviceKind::Keyboard, ControlCode(PhysicalKey::KeyJ)},
            {203, kActDash, DeviceKind::Keyboard, ControlCode(PhysicalKey::KeyK)},
        };
        InputBinding altBindings[] = {
            {300, kActMove, DeviceKind::Keyboard, ControlCode(PhysicalKey::KeyD), ControlCode(PhysicalKey::KeyA),
             ControlCode(PhysicalKey::KeyW), ControlCode(PhysicalKey::KeyS)},
            {301, kActJump, DeviceKind::Keyboard, ControlCode(PhysicalKey::KeyF)},
            {302, kActAttack, DeviceKind::Keyboard, ControlCode(PhysicalKey::KeyG)},
            {303, kActDash, DeviceKind::Keyboard, ControlCode(PhysicalKey::KeyH)},
        };
        InputBinding gamepadBindings[] = {
            {400, kActMove, DeviceKind::Gamepad, 1u},
            {401, kActJump, DeviceKind::Gamepad, 2u},
            {402, kActAttack, DeviceKind::Gamepad, 3u},
            {403, kActDash, DeviceKind::Gamepad, 4u},
        };

        ActionMap map;
        NOVA_CHECK(map.Load(a, {actions, 4}, {defaultBindings, 4}));
        InputRouter router;
        NOVA_CHECK(router.Initialize(a, kScope, map));
        const DeviceId kb = NOVA_GET(router.Connect(DeviceKind::Keyboard, 10));
        const DeviceId pad = NOVA_GET(router.Connect(DeviceKind::Gamepad, 11));

        // Register named profiles & validate fail-closed error handling.
        NOVA_CHECK(router.RegisterProfile("", {defaultBindings, 4}).Code() == ErrorCode::InvalidArgument);
        NOVA_CHECK(router.RegisterProfile("default", {defaultBindings, 4}));
        NOVA_CHECK(router.RegisterProfile("default", {defaultBindings, 4}).Code() == ErrorCode::DuplicateKey);
        NOVA_CHECK(router.RegisterProfile("alternate", {altBindings, 4}));
        NOVA_CHECK(router.RegisterProfile("gamepad", {gamepadBindings, 4}));
        NOVA_CHECK(router.ProfileCount() == 3u && router.HasProfile("default") && router.HasProfile("alternate") &&
                   router.HasProfile("gamepad"));
        NOVA_CHECK(router.SwitchProfile("nonexistent").Code() == ErrorCode::NotFound);

        // Hold Move (KeyW) and Jump (Space) and physically hold unbound KeyL.
        NOVA_CHECK(router.Collect({kb, EventKind::Down, ControlCode(PhysicalKey::KeyW)}, 20));
        NOVA_CHECK(router.Collect({kb, EventKind::Down, ControlCode(PhysicalKey::Space)}, 21));
        NOVA_CHECK(router.Collect({kb, EventKind::Down, ControlCode(PhysicalKey::KeyL)}, 22));
        const ActionFrame* f1 = NOVA_GET(router.Step(1));
        NOVA_CHECK(Get(f1, kActMove).held && Get(f1, kActMove).heldTicks == 1u);
        NOVA_CHECK(Get(f1, kActJump).held && Get(f1, kActJump).heldTicks == 1u);
        NOVA_CHECK(!Get(f1, kActAttack).held);

        // Transactionally rebind Attack from KeyJ -> KeyL (currently physically held!) and commit.
        // Active held Move (KeyW) and Jump (Space) must keep heldTicks without spurious edges,
        // and KeyL must latch until released so Attack does NOT phantom-press!
        NOVA_CHECK(router.BeginRebind());
        NOVA_CHECK(router.IsRebindTransactionActive());
        NOVA_CHECK(router.StageRebind({202, ControlCode(PhysicalKey::KeyL)}));
        NOVA_CHECK(router.CommitRebind());
        NOVA_CHECK(!router.IsRebindTransactionActive());
        const ActionFrame* f2 = NOVA_GET(router.Step(2));
        NOVA_CHECK(Get(f2, kActMove).held && Get(f2, kActMove).heldTicks == 2u && !Get(f2, kActMove).justPressed &&
                   !Get(f2, kActMove).justReleased);
        NOVA_CHECK(Get(f2, kActJump).held && Get(f2, kActJump).heldTicks == 2u && !Get(f2, kActJump).justPressed &&
                   !Get(f2, kActJump).justReleased);
        NOVA_CHECK(!Get(f2, kActAttack).held && f2->Edges().IsEmpty());

        // Release KeyL and press fresh -> Attack now fires cleanly.
        NOVA_CHECK(router.Collect({kb, EventKind::Up, ControlCode(PhysicalKey::KeyL)}, 30));
        NOVA_CHECK(router.Collect({kb, EventKind::Down, ControlCode(PhysicalKey::KeyL)}, 31));
        const ActionFrame* f3 = NOVA_GET(router.Step(3));
        NOVA_CHECK(Get(f3, kActAttack).held && Get(f3, kActAttack).justPressed);
        NOVA_CHECK(Get(f3, kActMove).heldTicks == 3u && Get(f3, kActJump).heldTicks == 3u);

        // Rebind Jump (Space -> KeyE) while Space is STILL held: Jump cancels cleanly, Move stays intact!
        NOVA_CHECK(router.BeginRebind());
        NOVA_CHECK(router.StageRebind({201, ControlCode(PhysicalKey::KeyE)}));
        NOVA_CHECK(router.CommitRebind());
        const ActionFrame* f4 = NOVA_GET(router.Step(4));
        NOVA_CHECK(!Get(f4, kActJump).held && Get(f4, kActJump).justReleased);
        NOVA_CHECK(f4->Edges().Size() == 1u && f4->Edges()[0].action == kActJump &&
                   f4->Edges()[0].kind == EdgeKind::Cancel);
        NOVA_CHECK(Get(f4, kActMove).held && Get(f4, kActMove).heldTicks == 4u);
        NOVA_CHECK(Get(f4, kActAttack).held && Get(f4, kActAttack).heldTicks == 2u);

        // Switch profile to "alternate" (WASD Move preserved even with new binding ID 300; Attack changed to KeyG).
        NOVA_CHECK(router.SwitchProfile("alternate"));
        NOVA_CHECK(router.ActiveProfile() == StringView("alternate"));
        const ActionFrame* f5 = NOVA_GET(router.Step(5));
        NOVA_CHECK(Get(f5, kActMove).held && Get(f5, kActMove).heldTicks == 5u && !Get(f5, kActMove).justPressed &&
                   !Get(f5, kActMove).justReleased);
        NOVA_CHECK(!Get(f5, kActAttack).held && Get(f5, kActAttack).justReleased);
        NOVA_CHECK(f5->Edges().Size() == 1u && f5->Edges()[0].action == kActAttack &&
                   f5->Edges()[0].kind == EdgeKind::Cancel);

        // Verify alternate Jump key (KeyF) works.
        NOVA_CHECK(router.Collect({kb, EventKind::Down, ControlCode(PhysicalKey::KeyF)}, 40));
        const ActionFrame* f6 = NOVA_GET(router.Step(6));
        NOVA_CHECK(Get(f6, kActJump).held && Get(f6, kActJump).justPressed && Get(f6, kActMove).heldTicks == 6u);

        // Switch to "gamepad" preset: keyboard Move & Jump cancel cleanly; gamepad inputs work!
        NOVA_CHECK(router.SwitchProfile("gamepad"));
        NOVA_CHECK(router.ActiveProfile() == StringView("gamepad"));
        NOVA_CHECK(router.Collect({pad, EventKind::Down, 2u}, 50));
        const ActionFrame* f7 = NOVA_GET(router.Step(7));
        NOVA_CHECK(!Get(f7, kActMove).held && Get(f7, kActJump).held);

        // Switch back to "default" restores original Space jump binding.
        NOVA_CHECK(router.Collect({kb, EventKind::Up, ControlCode(PhysicalKey::Space)}, 55));
        NOVA_CHECK(router.Collect({kb, EventKind::Up, ControlCode(PhysicalKey::KeyW)}, 56));
        NOVA_CHECK(router.Collect({kb, EventKind::Up, ControlCode(PhysicalKey::KeyF)}, 57));
        NOVA_CHECK(router.Collect({kb, EventKind::Up, ControlCode(PhysicalKey::KeyL)}, 58));
        NOVA_CHECK(router.SwitchProfile("default"));
        NOVA_CHECK(router.BindingCode(201) == ControlCode(PhysicalKey::Space));
        NOVA_CHECK(router.UnregisterProfile("gamepad"));
        NOVA_CHECK(router.ProfileCount() == 2u && !router.HasProfile("gamepad"));
        BindingProfileDef replacement[] = {{"one", {altBindings, 4}}, {"one", {gamepadBindings, 4}}};
        NOVA_CHECK(router.ReplaceProfiles({replacement, 2}, "one").Code() == ErrorCode::DuplicateKey);
        replacement[1].name = "two";
        NOVA_CHECK(router.ReplaceProfiles({replacement, 2}, "missing").Code() == ErrorCode::NotFound);
        NOVA_CHECK(router.BeginRebind());
        NOVA_CHECK(router.ReplaceProfiles({replacement, 2}, "one").Code() == ErrorCode::InvalidState);
        router.RollbackRebind();
        NOVA_CHECK(router.ActiveProfile() == "default" && router.HasProfile("alternate"));
        NOVA_CHECK(router.BindingCode(201) == ControlCode(PhysicalKey::Space));
        NOVA_CHECK(router.ReplaceProfiles({replacement, 2}, "one"));
        NOVA_CHECK(router.ActiveProfile() == "one" && !router.HasProfile("default"));
        NOVA_CHECK(router.BindingCode(301) == ControlCode(PhysicalKey::KeyF));
        NOVA_CHECK(router.SwitchProfile("two") && router.BindingCode(401) == 2u);
        NOVA_CHECK(router.ReplaceProfiles({replacement, 1}));
        NOVA_CHECK(router.ActiveProfile().IsEmpty() && !router.HasProfile("two") && router.BindingCode(401) == 2u);
    }

    // 3. Radial & axial analog stick shaping (ShapeAnalogStick2D + Calibration::responseGamma).
    {
        AnalogStickConfig radialCfg{};
        radialCfg.innerDeadzone = 0.2f;
        radialCfg.outerThreshold = 0.8f;
        radialCfg.axialDeadzone = 0.0f;
        radialCfg.responseGamma = 1.0f;
        radialCfg.axialSnap = false;
        NOVA_CHECK(IsValidAnalogStickConfig(radialCfg));

        // Inside radial deadzone -> zero.
        const auto dead = ShapeAnalogStick2D({0.12f, 0.16f}, radialCfg); // mag = 0.2
        NOVA_CHECK(dead.valid && !dead.active && dead.value.x == 0.0f && dead.value.y == 0.0f);

        // Midpoint (mag = 0.5 -> norm = (0.5 - 0.2) / 0.6 = 0.5).
        const auto midLinear = ShapeAnalogStick2D({0.3f, 0.4f}, radialCfg);
        NOVA_CHECK(midLinear.valid && midLinear.active && AbsFloat(midLinear.shapedMagnitude - 0.5f) < 1e-5f);
        NOVA_CHECK(midLinear.value.ApproxEquals({0.3f, 0.4f}, 1e-5f));

        // Gamma curve (gamma = 2.0 -> norm 0.5^2 = 0.25; gamma = 3.0 -> 0.125).
        radialCfg.responseGamma = 2.0f;
        const auto midQuad = ShapeAnalogStick2D({0.3f, 0.4f}, radialCfg);
        NOVA_CHECK(midQuad.valid && midQuad.active && AbsFloat(midQuad.shapedMagnitude - 0.25f) < 1e-5f);
        NOVA_CHECK(midQuad.value.ApproxEquals({0.15f, 0.2f}, 1e-5f));

        radialCfg.responseGamma = 3.0f;
        const auto midCubic = ShapeAnalogStick2D({0.3f, 0.4f}, radialCfg);
        NOVA_CHECK(midCubic.valid && midCubic.active && AbsFloat(midCubic.shapedMagnitude - 0.125f) < 1e-5f);

        // Outer saturation & huge finite input clamped to unit circle.
        const auto sat = ShapeAnalogStick2D({0.9f, 0.0f}, radialCfg);
        NOVA_CHECK(sat.valid && sat.active && AbsFloat(sat.value.x - 1.0f) < 1e-5f && AbsFloat(sat.value.y) < 1e-6f);
        const auto huge = ShapeAnalogStick2D({1e30f, 1e30f}, radialCfg);
        NOVA_CHECK(huge.valid && huge.active && isfinite(huge.value.x) && isfinite(huge.value.y) &&
                   AbsFloat(huge.shapedMagnitude - 1.0f) < 1e-4f);

        // Axial snap: near-cardinal snaps cleanly to pure axis; diagonal transitions smoothly.
        AnalogStickConfig snapCfg{};
        snapCfg.innerDeadzone = 0.15f;
        snapCfg.outerThreshold = 0.95f;
        snapCfg.axialDeadzone = 0.2f;
        snapCfg.responseGamma = 1.0f;
        snapCfg.axialSnap = true;
        const auto snapX = ShapeAnalogStick2D({0.55f, 0.1f}, snapCfg);
        NOVA_CHECK(snapX.valid && snapX.active && snapX.value.x > 0.0f && snapX.value.y == 0.0f);
        const auto snapY = ShapeAnalogStick2D({-0.15f, -0.75f}, snapCfg);
        NOVA_CHECK(snapY.valid && snapY.active && snapY.value.x == 0.0f && snapY.value.y < 0.0f);
        const auto snapDiag = ShapeAnalogStick2D({0.6f, 0.6f}, snapCfg);
        NOVA_CHECK(snapDiag.valid && snapDiag.active && AbsFloat(snapDiag.value.x - snapDiag.value.y) < 1e-5f &&
                   snapDiag.value.x > 0.0f);

        // Pure axial deadzone (axialSnap = false, axialDeadzone > 0) with unit-circle clamp.
        AnalogStickConfig axialCfg{};
        axialCfg.innerDeadzone = 0.0f;
        axialCfg.outerThreshold = 0.9f;
        axialCfg.axialDeadzone = 0.2f;
        axialCfg.responseGamma = 2.0f;
        axialCfg.axialSnap = false;
        axialCfg.clampToUnitCircle = true;
        const auto axialOnly = ShapeAnalogStick2D({0.15f, 0.55f}, axialCfg); // X dead, Y norm = 0.35/0.7 = 0.5 -> 0.25
        NOVA_CHECK(axialOnly.valid && axialOnly.active && axialOnly.value.x == 0.0f &&
                   AbsFloat(axialOnly.value.y - 0.25f) < 1e-5f);
        const auto axialCorner = ShapeAnalogStick2D({1.0f, 1.0f}, axialCfg);
        NOVA_CHECK(axialCorner.valid && axialCorner.active && axialCorner.shapedMagnitude <= 1.00001f);

        // Fail-closed NaN / Inf inputs and invalid configs.
        NOVA_CHECK(!ShapeAnalogStick2D({NAN, 0.5f}, radialCfg).valid);
        NOVA_CHECK(!ShapeAnalogStick2D({0.5f, INFINITY}, radialCfg).valid);
        NOVA_CHECK(!ShapeAnalogStick2D({-INFINITY, 0.0f}, radialCfg).valid);
        const auto badNan = ShapeAnalogStick2D({NAN, INFINITY}, radialCfg);
        NOVA_CHECK(!badNan.valid && !badNan.active && badNan.value.x == 0.0f && badNan.value.y == 0.0f);

        AnalogStickConfig badCfg = radialCfg;
        badCfg.responseGamma = 0.5f;
        NOVA_CHECK(!IsValidAnalogStickConfig(badCfg) && !ShapeAnalogStick2D({0.5f, 0.0f}, badCfg).valid);
        badCfg = radialCfg;
        badCfg.responseGamma = NAN;
        NOVA_CHECK(!IsValidAnalogStickConfig(badCfg));
        badCfg = radialCfg;
        badCfg.innerDeadzone = 0.9f;
        badCfg.outerThreshold = 0.8f;
        NOVA_CHECK(!IsValidAnalogStickConfig(badCfg));
        badCfg = radialCfg;
        badCfg.outerThreshold = 1.2f;
        NOVA_CHECK(!IsValidAnalogStickConfig(badCfg));

        // Calibration::responseGamma in Process() + JSON support.
        InputBinding gammaBind{9, 1, DeviceKind::Gamepad, 4};
        gammaBind.calibration = {0.2f, 0.8f, 1.0f, 0.2f, 0.1f, Deadzone::Radial, 2.0f};
        const Sample gammaSample = Process(gammaBind, ActionValueType::Axis2D, {0.3f, 0.4f}, false, 1);
        NOVA_CHECK(gammaSample.held && gammaSample.value.ApproxEquals({0.15f, 0.2f}, 1e-5f));
        ActionMap jsonGammaMap;
        NOVA_CHECK(jsonGammaMap.LoadFromJson(
            a,
            R"({"version":1,"actions":[{"id":1,"type":"Axis2D"}],"bindings":[{"id":1,"actionId":1,"device":"Gamepad","primary":1,"calibration":{"inner":0.2,"outer":0.8,"responseGamma":2.0}}]})"));
        NOVA_CHECK(AbsFloat(jsonGammaMap.Bindings()[0].calibration.responseGamma - 2.0f) < 1e-6f);
    }

    // 4. Bounded zero-alloc ActionInputBuffer (one-shot consumption, dedup, expiry, coyote window, overflow).
    {
        constexpr uint64_t kMs = 1000000ULL;
        ActionInputBuffer buf({150u * kMs, 3u});
        NOVA_CHECK(!buf.RecordPress(0u, 100u * kMs, 1u));
        NOVA_CHECK(buf.RecordPress(kActJump, 100u * kMs, 10u));
        NOVA_CHECK(buf.RecordPress(kActJump, 120u * kMs, 11u));
        NOVA_CHECK(buf.RecordPress(kActAttack, 130u * kMs, 12u));
        NOVA_CHECK(buf.ActiveCount() == 3u);

        // Future timestamp rejected fail-closed.
        NOVA_CHECK(!buf.HasBufferedAction(kActJump, 50u * kMs, 150u * kMs));
        NOVA_CHECK(!buf.ConsumeBufferedAction(kActJump, 50u * kMs, 150u * kMs));

        // Zero window disables buffering.
        NOVA_CHECK(!buf.HasBufferedAction(kActJump, 120u * kMs, 0u));

        // One-shot consumption consumes newest Jump (120ms) and clears older duplicate (100ms) -> zero double-trigger!
        BufferedActionEntry consumed{};
        NOVA_CHECK(buf.HasBufferedAction(kActJump, 200u * kMs));
        NOVA_CHECK(buf.ConsumeBufferedAction(kActJump, 200u * kMs, &consumed));
        NOVA_CHECK(consumed.actionId == kActJump && consumed.timestampNs == 120u * kMs && consumed.tick == 11u &&
                   consumed.consumed);
        NOVA_CHECK(!buf.HasBufferedAction(kActJump, 200u * kMs));
        NOVA_CHECK(!buf.ConsumeBufferedAction(kActJump, 200u * kMs));
        // Unrelated Attack remains buffered!
        NOVA_CHECK(buf.HasBufferedAction(kActAttack, 280u * kMs, 150u * kMs)); // exact boundary: 280 - 130 == 150
        NOVA_CHECK(!buf.HasBufferedAction(kActAttack, 281u * kMs, 150u * kMs)); // expired by 1ms
        NOVA_CHECK(!buf.ConsumeBufferedAction(kActAttack, 281u * kMs, 150u * kMs));

        // Tick-based lookback window: pressed at tick 20 with windowTicks = 3 -> valid on ticks 20, 21, 22; expired 23.
        buf.Clear();
        NOVA_CHECK(buf.RecordPress(kActJump, 1000u * kMs, 20u));
        NOVA_CHECK(buf.HasBufferedActionAtTick(kActJump, 20u, 3u));
        NOVA_CHECK(buf.HasBufferedActionAtTick(kActJump, 22u, 3u));
        NOVA_CHECK(!buf.HasBufferedActionAtTick(kActJump, 23u, 3u));
        NOVA_CHECK(buf.ConsumeBufferedActionAtTick(kActJump, 22u, 3u));
        NOVA_CHECK(!buf.ConsumeBufferedActionAtTick(kActJump, 22u, 3u));

        // Coyote window: grounded at 500ms, coyote 80ms, jump buffered at 550ms.
        buf.Clear();
        NOVA_CHECK(buf.RecordPress(kActJump, 550u * kMs, 30u));
        // Outside coyote window (600ms - 500ms = 100ms > 80ms): fails WITHOUT consuming the buffered jump!
        NOVA_CHECK(!buf.ConsumeWithCoyoteWindow(kActJump, 600u * kMs, 150u * kMs, 500u * kMs, 80u * kMs));
        NOVA_CHECK(buf.HasBufferedAction(kActJump, 570u * kMs, 150u * kMs));
        // Inside coyote window (570ms - 500ms = 70ms <= 80ms): succeeds in one shot!
        NOVA_CHECK(buf.ConsumeWithCoyoteWindow(kActJump, 570u * kMs, 150u * kMs, 500u * kMs, 80u * kMs));
        NOVA_CHECK(!buf.ConsumeWithCoyoteWindow(kActJump, 570u * kMs, 150u * kMs, 500u * kMs, 80u * kMs));

        // Bounded capacity ring eviction: pushing 40 presses into 32-slot buffer drops oldest 8, zero alloc.
        buf.Clear();
        for (uint32_t i = 0; i < 40u; ++i) {
            NOVA_CHECK(buf.RecordPress(kActAttack, (1000u + i) * kMs, 100u + i));
        }
        NOVA_CHECK(buf.ActiveCount() == ActionInputBuffer::kCapacity && buf.DroppedCount() == 8u);
        buf.PruneExpiredNs(1050u * kMs, 20u * kMs);
        NOVA_CHECK(buf.ActiveCount() == 10u); // entries 1030..1039 remain within 20ms of 1050ms
    }

    // 5. Bounded zero-alloc InputSequenceMatcher (simultaneous chords + ordered timed sequences + ActionFrame).
    {
        constexpr uint64_t kMs = 1000000ULL;
        constexpr ComboId kComboShiftDash = 1001u;
        constexpr ComboId kComboDualAttack = 1002u;
        constexpr ComboId kComboUpUpAttack = 1003u;
        constexpr ComboId kComboStrictUpUpAttack = 1004u;

        InputSequenceMatcher matcher;

        // Pattern validation checks.
        ComboPattern bad{};
        NOVA_CHECK(matcher.RegisterPattern(bad).Code() == ErrorCode::InvalidArgument);
        bad.comboId = 1u;
        bad.kind = ComboKind::Sequence;
        bad.stepCount = 1u;
        bad.steps[0] = kActUp;
        NOVA_CHECK(matcher.RegisterPattern(bad).Code() == ErrorCode::InvalidArgument);
        bad.kind = ComboKind::Chord;
        bad.stepCount = 2u;
        bad.steps[0] = kActDash;
        bad.steps[1] = kActDash;
        NOVA_CHECK(matcher.RegisterPattern(bad).Code() == ErrorCode::InvalidArgument);

        // Register Shift+Dash chord (modifier + action, held chord with maxStepGapNs = 0).
        ComboPattern shiftDash{};
        shiftDash.comboId = kComboShiftDash;
        shiftDash.kind = ComboKind::Chord;
        shiftDash.stepCount = 1u;
        shiftDash.steps[0] = kActDash;
        shiftDash.requiredModifiers = kModShift;
        shiftDash.maxStepGapNs = 0u;
        shiftDash.priority = 20;
        NOVA_CHECK(matcher.RegisterPattern(shiftDash));
        NOVA_CHECK(matcher.RegisterPattern(shiftDash).Code() == ErrorCode::DuplicateKey);

        // Register Jump+Attack simultaneous chord (within 50ms gap).
        ComboPattern dualChord{};
        dualChord.comboId = kComboDualAttack;
        dualChord.kind = ComboKind::Chord;
        dualChord.stepCount = 2u;
        dualChord.steps[0] = kActJump;
        dualChord.steps[1] = kActAttack;
        dualChord.maxStepGapNs = 50u * kMs;
        dualChord.priority = 10;
        NOVA_CHECK(matcher.RegisterPattern(dualChord));

        // Register Up, Up, Attack sequence (non-strict, maxStepGap=250ms, maxTotal=600ms).
        ComboPattern upUpAttack{};
        upUpAttack.comboId = kComboUpUpAttack;
        upUpAttack.kind = ComboKind::Sequence;
        upUpAttack.stepCount = 3u;
        upUpAttack.steps[0] = kActUp;
        upUpAttack.steps[1] = kActUp;
        upUpAttack.steps[2] = kActAttack;
        upUpAttack.maxStepGapNs = 250u * kMs;
        upUpAttack.maxTotalWindowNs = 600u * kMs;
        upUpAttack.strictOrder = false;
        upUpAttack.priority = 15;
        NOVA_CHECK(matcher.RegisterPattern(upUpAttack));

        // Register strict Up, Up, Attack sequence (higher priority 30, cancelled by intervening unrelated action).
        // Set consumeOnTrigger=false here to verify deterministic priority sorting across overlapping matches.
        ComboPattern strictSeq = upUpAttack;
        strictSeq.comboId = kComboStrictUpUpAttack;
        strictSeq.strictOrder = true;
        strictSeq.consumeOnTrigger = false;
        strictSeq.priority = 30;
        NOVA_CHECK(matcher.RegisterPattern(strictSeq));
        NOVA_CHECK(matcher.PatternCount() == 4u && matcher.HasPattern(kComboShiftDash));

        ComboMatch matches[8]{};

        // Test Shift+Dash chord: Dash alone fails; Shift+Dash fires once; holding doesn't re-fire; re-tap fires again.
        const ComboActionInput dashPress[] = {{kActDash, true, true, false}};
        const ComboActionInput dashHeld[] = {{kActDash, true, false, false}};
        const ComboActionInput dashReleased[] = {{kActDash, false, false, true}};
        NOVA_CHECK(matcher.Evaluate({dashPress, 1}, kModNone, 100u * kMs, 1u, {matches, 8}) == 0u);
        NOVA_CHECK(matcher.Evaluate({dashReleased, 1}, kModShift, 110u * kMs, 2u, {matches, 8}) == 0u);
        NOVA_CHECK(matcher.Evaluate({dashPress, 1}, kModShift, 120u * kMs, 3u, {matches, 8}) == 1u);
        NOVA_CHECK(matches[0].comboId == kComboShiftDash && matches[0].kind == ComboKind::Chord &&
                   matches[0].tick == 3u);
        NOVA_CHECK(matcher.Evaluate({dashHeld, 1}, kModShift, 136u * kMs, 4u, {matches, 8}) == 0u);
        NOVA_CHECK(matcher.Evaluate({dashReleased, 1}, kModShift, 152u * kMs, 5u, {matches, 8}) == 0u);
        NOVA_CHECK(matcher.Evaluate({dashPress, 1}, kModShift, 168u * kMs, 6u, {matches, 8}) == 1u);
        NOVA_CHECK(matches[0].comboId == kComboShiftDash);

        // Test Jump+Attack tight simultaneity chord (50ms max gap).
        const ComboActionInput jumpOnly[] = {{kActJump, true, true, false}, {kActAttack, false, false, false}};
        const ComboActionInput bothLate[] = {{kActJump, true, false, false}, {kActAttack, true, true, false}};
        const ComboActionInput bothNone[] = {{kActJump, false, false, true}, {kActAttack, false, false, true}};
        NOVA_CHECK(matcher.Evaluate({jumpOnly, 2}, kModNone, 200u * kMs, 10u, {matches, 8}) == 0u);
        NOVA_CHECK(matcher.Evaluate({bothLate, 2}, kModNone, 280u * kMs, 11u, {matches, 8}) == 0u); // 80ms > 50ms
        NOVA_CHECK(matcher.Evaluate({bothNone, 2}, kModNone, 300u * kMs, 12u, {matches, 8}) == 0u);
        NOVA_CHECK(matcher.Evaluate({jumpOnly, 2}, kModNone, 400u * kMs, 13u, {matches, 8}) == 0u);
        NOVA_CHECK(matcher.Evaluate({bothLate, 2}, kModNone, 430u * kMs, 14u, {matches, 8}) == 1u); // 30ms <= 50ms
        NOVA_CHECK(matches[0].comboId == kComboDualAttack);

        // Test Up, Up, Attack ordered sequence + deterministic priority sort (strict=30 before non-strict=15).
        matcher.ResetState();
        NOVA_CHECK(matcher.RecordActionPress(kActUp, kModNone, 1000u * kMs, 20u, {matches, 8}) == 0u);
        NOVA_CHECK(matcher.RecordActionPress(kActUp, kModNone, 1150u * kMs, 21u, {matches, 8}) == 0u);
        NOVA_CHECK(matcher.RecordActionPress(kActAttack, kModNone, 1300u * kMs, 22u, {matches, 8}) == 2u);
        NOVA_CHECK(matches[0].comboId == kComboStrictUpUpAttack && matches[1].comboId == kComboUpUpAttack);

        // Test prefix overlap (Up, Up, Up, Attack still matches both!).
        NOVA_CHECK(matcher.RecordActionPress(kActUp, kModNone, 2000u * kMs, 30u, {matches, 8}) == 0u);
        NOVA_CHECK(matcher.RecordActionPress(kActUp, kModNone, 2100u * kMs, 31u, {matches, 8}) == 0u);
        NOVA_CHECK(matcher.RecordActionPress(kActUp, kModNone, 2200u * kMs, 32u, {matches, 8}) == 0u);
        NOVA_CHECK(matcher.RecordActionPress(kActAttack, kModNone, 2300u * kMs, 33u, {matches, 8}) == 2u);
        NOVA_CHECK(matches[0].comboId == kComboStrictUpUpAttack && matches[1].comboId == kComboUpUpAttack);

        // Test strictOrder vs non-strict with intervening unrelated Jump press.
        NOVA_CHECK(matcher.RecordActionPress(kActUp, kModNone, 3000u * kMs, 40u, {matches, 8}) == 0u);
        NOVA_CHECK(matcher.RecordActionPress(kActJump, kModNone, 3050u * kMs, 41u, {matches, 8}) == 0u);
        NOVA_CHECK(matcher.RecordActionPress(kActUp, kModNone, 3100u * kMs, 42u, {matches, 8}) == 0u);
        NOVA_CHECK(matcher.RecordActionPress(kActAttack, kModNone, 3200u * kMs, 43u, {matches, 8}) == 1u);
        NOVA_CHECK(matches[0].comboId == kComboUpUpAttack);

        // Test timeout expiry (gap > 250ms).
        matcher.ResetState();
        NOVA_CHECK(matcher.RecordActionPress(kActUp, kModNone, 4000u * kMs, 50u, {matches, 8}) == 0u);
        NOVA_CHECK(matcher.RecordActionPress(kActUp, kModNone, 4300u * kMs, 51u, {matches, 8}) == 0u); // 300ms > 250ms
        NOVA_CHECK(matcher.RecordActionPress(kActAttack, kModNone, 4400u * kMs, 52u, {matches, 8}) == 0u);

        // End-to-end InputRouter -> ActionFrame -> ActionInputBuffer + InputSequenceMatcher integration.
        ActionDef comboActions[] = {
            {kActUp, ActionValueType::Button},
            {kActAttack, ActionValueType::Button},
            {kActDash, ActionValueType::Button},
        };
        InputBinding comboBindings[] = {
            {500, kActUp, DeviceKind::Keyboard, ControlCode(PhysicalKey::ArrowUp)},
            {501, kActAttack, DeviceKind::Keyboard, ControlCode(PhysicalKey::KeyZ)},
            {502, kActDash, DeviceKind::Keyboard, ControlCode(PhysicalKey::KeyX)},
        };
        ActionMap comboMap;
        NOVA_CHECK(comboMap.Load(a, {comboActions, 3}, {comboBindings, 3}));
        InputRouter comboRouter;
        NOVA_CHECK(comboRouter.Initialize(a, kScope, comboMap));
        const DeviceId kb = NOVA_GET(comboRouter.Connect(DeviceKind::Keyboard, 1));
        ActionInputBuffer frameBuf({200u * kMs, 5u});
        matcher.ResetState();

        // Real Shift+Dash via InputRouter physical ShiftLeft + KeyX.
        NOVA_CHECK(comboRouter.Collect({kb, EventKind::Down, ControlCode(PhysicalKey::ShiftLeft)}, 10));
        NOVA_CHECK(comboRouter.Collect({kb, EventKind::Down, ControlCode(PhysicalKey::KeyX)}, 11));
        const ActionFrame* cf1 = NOVA_GET(comboRouter.Step(1));
        NOVA_CHECK(frameBuf.RecordFromFrame(*cf1, 100u * kMs) == 1u);
        NOVA_CHECK(frameBuf.ConsumeBufferedAction(kActDash, 150u * kMs));
        NOVA_CHECK(matcher.EvaluateFrame(*cf1, 100u * kMs, {matches, 8}) == 1u);
        NOVA_CHECK(matches[0].comboId == kComboShiftDash);

        // Real intra-tick + cross-tick Up, Up, Attack sequence via InputRouter edges.
        NOVA_CHECK(comboRouter.Collect({kb, EventKind::Up, ControlCode(PhysicalKey::ShiftLeft)}, 20));
        NOVA_CHECK(comboRouter.Collect({kb, EventKind::Up, ControlCode(PhysicalKey::KeyX)}, 21));
        NOVA_CHECK(comboRouter.Collect({kb, EventKind::Down, ControlCode(PhysicalKey::ArrowUp)}, 22));
        NOVA_CHECK(comboRouter.Collect({kb, EventKind::Up, ControlCode(PhysicalKey::ArrowUp)}, 23));
        NOVA_CHECK(comboRouter.Collect({kb, EventKind::Down, ControlCode(PhysicalKey::ArrowUp)}, 24));
        const ActionFrame* cf2 = NOVA_GET(comboRouter.Step(2));
        NOVA_CHECK(matcher.EvaluateFrame(*cf2, 200u * kMs, {matches, 8}) == 0u);
        NOVA_CHECK(comboRouter.Collect({kb, EventKind::Down, ControlCode(PhysicalKey::KeyZ)}, 30));
        const ActionFrame* cf3 = NOVA_GET(comboRouter.Step(3));
        NOVA_CHECK(matcher.EvaluateFrame(*cf3, 300u * kMs, {matches, 8}) == 2u);
        NOVA_CHECK(matches[0].comboId == kComboStrictUpUpAttack && matches[1].comboId == kComboUpUpAttack);

        NOVA_CHECK(matcher.UnregisterPattern(kComboShiftDash) && matcher.PatternCount() == 3u);
    }

    Pass("W9-C14");
}

NOVA_TEST_NOINLINE void Core02IntraStepOrderAndTimestamp(AllocatorContext a, const ActionMap& c2Map) {
    constexpr uint64_t kMs = 1000000ULL;
    constexpr ActionId kActA = 701u;
    constexpr ActionId kActB = 702u;
    constexpr ComboId kChordHigh = 3001u;
    constexpr ComboId kSeqLow = 3003u;

    // (a1 + b1) Same-step A↓ A↑ B↓ must NOT trigger Chord A+B (but DOES trigger Sequence A->B);
    //           same-step A↓ B↓ A↑ triggers Chord A+B exactly once and NOT on the next idle step.
    {
        InputRouter r;
        NOVA_CHECK(r.Initialize(a, kScope, c2Map));
        const DeviceId kb = NOVA_GET(r.Connect(DeviceKind::Keyboard, 0));

        auto chordOnly = MakeUnique<InputSequenceMatcher>(a);
        auto seqOnly = MakeUnique<InputSequenceMatcher>(a);
        NOVA_CHECK(chordOnly && seqOnly);
        ComboPattern chordAB{};
        chordAB.comboId = kChordHigh;
        chordAB.kind = ComboKind::Chord;
        chordAB.stepCount = 2u;
        chordAB.steps[0] = kActA;
        chordAB.steps[1] = kActB;
        chordAB.maxStepGapNs = 50u * kMs;
        chordAB.priority = 30;
        NOVA_CHECK(chordOnly->RegisterPattern(chordAB));

        ComboPattern seqAB{};
        seqAB.comboId = kSeqLow;
        seqAB.kind = ComboKind::Sequence;
        seqAB.stepCount = 2u;
        seqAB.steps[0] = kActA;
        seqAB.steps[1] = kActB;
        seqAB.maxStepGapNs = 50u * kMs;
        seqAB.maxTotalWindowNs = 100u * kMs;
        seqAB.priority = 10;
        NOVA_CHECK(seqOnly->RegisterPattern(seqAB));

        NOVA_CHECK(r.Collect({kb, EventKind::Down, ControlCode(PhysicalKey::KeyJ)}, 1000u));
        NOVA_CHECK(r.Collect({kb, EventKind::Up, ControlCode(PhysicalKey::KeyJ)}, 2000u));
        NOVA_CHECK(r.Collect({kb, EventKind::Down, ControlCode(PhysicalKey::KeyK)}, 3000u));
        const ActionFrame* f1 = NOVA_GET(r.Step(1));
        NOVA_CHECK(f1->Edges().Size() == 3u);
        NOVA_CHECK(f1->Edges()[0].kind == EdgeKind::Press && f1->Edges()[0].HasTimestamp());
        NOVA_CHECK(f1->Edges()[1].kind == EdgeKind::Release && f1->Edges()[1].HasTimestamp());
        NOVA_CHECK(f1->Edges()[2].kind == EdgeKind::Press && f1->Edges()[2].HasTimestamp());
        NOVA_CHECK(f1->Edges()[1].TimestampNs() - f1->Edges()[0].TimestampNs() == 1u * kMs);
        NOVA_CHECK(f1->Edges()[2].TimestampNs() - f1->Edges()[1].TimestampNs() == 1u * kMs);

        ComboMatch out[8]{};
        NOVA_CHECK(chordOnly->EvaluateFrame(*f1, 16666667ULL, {out, 8}) == 0u);
        NOVA_CHECK(seqOnly->EvaluateFrame(*f1, 16666667ULL, {out, 8}) == 1u && out[0].comboId == kSeqLow);

        NOVA_CHECK(r.Collect({kb, EventKind::Up, ControlCode(PhysicalKey::KeyK)}, 10000u));
        const ActionFrame* f2 = NOVA_GET(r.Step(2));
        NOVA_CHECK(chordOnly->EvaluateFrame(*f2, 33333334ULL, {out, 8}) == 0u);

        NOVA_CHECK(r.Collect({kb, EventKind::Down, ControlCode(PhysicalKey::KeyJ)}, 20000u));
        NOVA_CHECK(r.Collect({kb, EventKind::Down, ControlCode(PhysicalKey::KeyK)}, 21000u));
        NOVA_CHECK(r.Collect({kb, EventKind::Up, ControlCode(PhysicalKey::KeyJ)}, 22000u));
        const ActionFrame* f3 = NOVA_GET(r.Step(3));
        NOVA_CHECK(chordOnly->EvaluateFrame(*f3, 50000001ULL, {out, 8}) == 1u && out[0].comboId == kChordHigh);

        const ActionFrame* f4 = NOVA_GET(r.Step(4));
        NOVA_CHECK(chordOnly->EvaluateFrame(*f4, 66666668ULL, {out, 8}) == 0u);
    }

    // (a3) Per-edge timestampNs: same-step A↓@1ms, B↓@12ms (11ms gap) MUST NOT bypass maxStepGapNs=10ms;
    //      next valid A↓@20ms, B↓@28ms (8ms gap) triggers once.
    {
        InputRouter r;
        NOVA_CHECK(r.Initialize(a, kScope, c2Map));
        const DeviceId kb = NOVA_GET(r.Connect(DeviceKind::Keyboard, 0));

        auto m = MakeUnique<InputSequenceMatcher>(a);
        NOVA_CHECK(m);
        ComboPattern tightChord{};
        tightChord.comboId = kChordHigh;
        tightChord.kind = ComboKind::Chord;
        tightChord.stepCount = 2u;
        tightChord.steps[0] = kActA;
        tightChord.steps[1] = kActB;
        tightChord.maxStepGapNs = 10u * kMs;
        NOVA_CHECK(m->RegisterPattern(tightChord));

        NOVA_CHECK(r.Collect({kb, EventKind::Down, ControlCode(PhysicalKey::KeyJ)}, 1000u));
        NOVA_CHECK(r.Collect({kb, EventKind::Down, ControlCode(PhysicalKey::KeyK)}, 12000u));
        const ActionFrame* f1 = NOVA_GET(r.Step(1));
        NOVA_CHECK(f1->Edges().Size() == 2u);
        NOVA_CHECK(f1->Edges()[1].TimestampNs() - f1->Edges()[0].TimestampNs() == 11u * kMs);
        ComboMatch out[8]{};
        NOVA_CHECK(m->EvaluateFrame(*f1, 16666667ULL, {out, 8}) == 0u);
        const ActionFrame* f2 = NOVA_GET(r.Step(2));
        NOVA_CHECK(m->EvaluateFrame(*f2, 33333334ULL, {out, 8}) == 0u);

        NOVA_CHECK(r.Collect({kb, EventKind::Up, ControlCode(PhysicalKey::KeyJ)}, 15000u));
        NOVA_CHECK(r.Collect({kb, EventKind::Up, ControlCode(PhysicalKey::KeyK)}, 16000u));
        const ActionFrame* f3 = NOVA_GET(r.Step(3));
        NOVA_CHECK(m->EvaluateFrame(*f3, 50000001ULL, {out, 8}) == 0u);

        NOVA_CHECK(r.Collect({kb, EventKind::Down, ControlCode(PhysicalKey::KeyJ)}, 20000u));
        NOVA_CHECK(r.Collect({kb, EventKind::Down, ControlCode(PhysicalKey::KeyK)}, 28000u));
        const ActionFrame* f4 = NOVA_GET(r.Step(4));
        NOVA_CHECK(f4->Edges()[1].TimestampNs() - f4->Edges()[0].TimestampNs() == 8u * kMs);
        NOVA_CHECK(m->EvaluateFrame(*f4, 66666668ULL, {out, 8}) == 1u && out[0].comboId == kChordHigh);
    }
}

NOVA_TEST_NOINLINE void Core02ConsumePriorityAndOverlap(AllocatorContext a, const ActionMap& c2Map) {
    constexpr uint64_t kMs = 1000000ULL;
    constexpr ActionId kActA = 701u;
    constexpr ActionId kActB = 702u;
    constexpr ActionId kActC = 703u;
    constexpr ActionId kActD = 704u;
    constexpr ComboId kChordHigh = 3001u;
    constexpr ComboId kChordLow = 3002u;
    constexpr ComboId kSeqLow = 3003u;
    constexpr ComboId kChordUnrelated = 3004u;
    constexpr ComboId kSeqHigh = 3101u;
    constexpr ComboId kSeqSelfOverlap = 3201u;

    for (int mode = 0; mode < 3; ++mode) {
        InputRouter r;
        NOVA_CHECK(r.Initialize(a, kScope, c2Map));
        const DeviceId kb = NOVA_GET(r.Connect(DeviceKind::Keyboard, 0));

        auto m = MakeUnique<InputSequenceMatcher>(a);
        NOVA_CHECK(m);
        ComboPattern lowSeq{};
        lowSeq.comboId = kSeqLow;
        lowSeq.kind = ComboKind::Sequence;
        lowSeq.stepCount = 2u;
        lowSeq.steps[0] = kActA;
        lowSeq.steps[1] = kActB;
        lowSeq.maxStepGapNs = 100u * kMs;
        lowSeq.maxTotalWindowNs = 200u * kMs;
        lowSeq.consumeOnTrigger = false;
        lowSeq.priority = 5;
        NOVA_CHECK(m->RegisterPattern(lowSeq));

        ComboPattern lowChord{};
        lowChord.comboId = kChordLow;
        lowChord.kind = ComboKind::Chord;
        lowChord.stepCount = 2u;
        lowChord.steps[0] = kActA;
        lowChord.steps[1] = kActB;
        lowChord.maxStepGapNs = 100u * kMs;
        lowChord.consumeOnTrigger = (mode == 2);
        lowChord.priority = 10;
        NOVA_CHECK(m->RegisterPattern(lowChord));

        ComboPattern highChord = lowChord;
        highChord.comboId = kChordHigh;
        highChord.consumeOnTrigger = (mode == 0);
        highChord.priority = 30;
        NOVA_CHECK(m->RegisterPattern(highChord));

        ComboPattern unrelated{};
        unrelated.comboId = kChordUnrelated;
        unrelated.kind = ComboKind::Chord;
        unrelated.stepCount = 2u;
        unrelated.steps[0] = kActC;
        unrelated.steps[1] = kActD;
        unrelated.maxStepGapNs = 100u * kMs;
        unrelated.consumeOnTrigger = false;
        unrelated.priority = 1;
        NOVA_CHECK(m->RegisterPattern(unrelated));

        NOVA_CHECK(r.Collect({kb, EventKind::Down, ControlCode(PhysicalKey::KeyJ)}, 1000u));
        NOVA_CHECK(r.Collect({kb, EventKind::Down, ControlCode(PhysicalKey::KeyK)}, 2000u));
        NOVA_CHECK(r.Collect({kb, EventKind::Down, ControlCode(PhysicalKey::KeyL)}, 3000u));
        NOVA_CHECK(r.Collect({kb, EventKind::Down, ControlCode(PhysicalKey::KeyU)}, 4000u));
        NOVA_CHECK(r.BeginStep(1));

        ComboMatch out[8]{};
        const uint32_t hits = NOVA_GET(r.EvaluateCandidateCombos(*m, 16666667ULL, {out, 8}));
        if (mode == 0) {
            NOVA_CHECK(hits == 2u && out[0].comboId == kChordHigh && out[1].comboId == kChordUnrelated);
            NOVA_CHECK(m->WasActionConsumed(kActA) && m->WasActionConsumed(kActB));
            NOVA_CHECK(!m->WasActionConsumed(kActC) && !m->WasActionConsumed(kActD));
            NOVA_CHECK(m->WasEdgeConsumed(0u) && m->WasEdgeConsumed(1u));
            NOVA_CHECK(!m->WasEdgeConsumed(2u) && !m->WasEdgeConsumed(3u));
            NOVA_CHECK(!r.ConsumeBuffered(kActA) && !r.ConsumeBuffered(kActB));
            NOVA_CHECK(r.ConsumeBuffered(kActC) && r.ConsumeBuffered(kActD));
        } else if (mode == 1) {
            NOVA_CHECK(hits == 4u && out[0].comboId == kChordHigh && out[1].comboId == kChordLow &&
                       out[2].comboId == kSeqLow && out[3].comboId == kChordUnrelated);
            NOVA_CHECK(m->LastConsumedActions().IsEmpty());
            NOVA_CHECK(r.ConsumeBuffered(kActA) && r.ConsumeBuffered(kActB));
        } else {
            NOVA_CHECK(hits == 3u && out[0].comboId == kChordHigh && out[1].comboId == kChordLow &&
                       out[2].comboId == kChordUnrelated);
            NOVA_CHECK(!r.ConsumeBuffered(kActA) && !r.ConsumeBuffered(kActB));
        }
        NOVA_CHECK(r.CommitStep(1));
        const ActionFrame* idle = NOVA_GET(r.Step(2));
        NOVA_CHECK(m->EvaluateFrame(*idle, 33333334ULL, {out, 8}) == 0u);
    }

    // Reverse priority: High Sequence (p=30, consume=true) suppresses Low Chord (p=10).
    {
        InputRouter r;
        NOVA_CHECK(r.Initialize(a, kScope, c2Map));
        const DeviceId kb = NOVA_GET(r.Connect(DeviceKind::Keyboard, 0));
        auto m = MakeUnique<InputSequenceMatcher>(a);
        NOVA_CHECK(m);
        ComboPattern lowChord{};
        lowChord.comboId = kChordLow;
        lowChord.kind = ComboKind::Chord;
        lowChord.stepCount = 2u;
        lowChord.steps[0] = kActA;
        lowChord.steps[1] = kActB;
        lowChord.maxStepGapNs = 100u * kMs;
        lowChord.priority = 10;
        NOVA_CHECK(m->RegisterPattern(lowChord));

        ComboPattern highSeq{};
        highSeq.comboId = kSeqHigh;
        highSeq.kind = ComboKind::Sequence;
        highSeq.stepCount = 2u;
        highSeq.steps[0] = kActA;
        highSeq.steps[1] = kActB;
        highSeq.maxStepGapNs = 100u * kMs;
        highSeq.maxTotalWindowNs = 200u * kMs;
        highSeq.consumeOnTrigger = true;
        highSeq.priority = 30;
        NOVA_CHECK(m->RegisterPattern(highSeq));

        NOVA_CHECK(r.Collect({kb, EventKind::Down, ControlCode(PhysicalKey::KeyJ)}, 1000u));
        NOVA_CHECK(r.Collect({kb, EventKind::Down, ControlCode(PhysicalKey::KeyK)}, 2000u));
        const ActionFrame* f1 = NOVA_GET(r.Step(1));
        ComboMatch out[8]{};
        NOVA_CHECK(m->EvaluateFrame(*f1, 16666667ULL, {out, 8}) == 1u && out[0].comboId == kSeqHigh);
        NOVA_CHECK(m->WasActionConsumed(kActA) && m->WasActionConsumed(kActB));
    }

    // c2-on / c2-off via RecordActionPress + c3 self-overlap [A, A] on A, A, A.
    for (int consumeHigh = 0; consumeHigh < 2; ++consumeHigh) {
        auto m = MakeUnique<InputSequenceMatcher>(a);
        NOVA_CHECK(m);
        ComboPattern lowSeq{};
        lowSeq.comboId = kSeqLow;
        lowSeq.kind = ComboKind::Sequence;
        lowSeq.stepCount = 2u;
        lowSeq.steps[0] = kActA;
        lowSeq.steps[1] = kActB;
        lowSeq.maxStepGapNs = 100u * kMs;
        lowSeq.maxTotalWindowNs = 200u * kMs;
        lowSeq.consumeOnTrigger = false;
        lowSeq.priority = 10;
        NOVA_CHECK(m->RegisterPattern(lowSeq));

        ComboPattern highSeq = lowSeq;
        highSeq.comboId = kSeqHigh;
        highSeq.consumeOnTrigger = (consumeHigh != 0);
        highSeq.priority = 30;
        NOVA_CHECK(m->RegisterPattern(highSeq));

        ComboMatch out[8]{};
        NOVA_CHECK(m->RecordActionPress(kActA, kModNone, 10u * kMs, 1u, {out, 8}) == 0u);
        const uint32_t hits = m->RecordActionPress(kActB, kModNone, 20u * kMs, 2u, {out, 8});
        if (consumeHigh) {
            NOVA_CHECK(hits == 1u && out[0].comboId == kSeqHigh);
        } else {
            NOVA_CHECK(hits == 2u && out[0].comboId == kSeqHigh && out[1].comboId == kSeqLow);
        }
    }

    for (int consumeSelf = 0; consumeSelf < 2; ++consumeSelf) {
        auto m = MakeUnique<InputSequenceMatcher>(a);
        NOVA_CHECK(m);
        ComboPattern selfPat{};
        selfPat.comboId = kSeqSelfOverlap;
        selfPat.kind = ComboKind::Sequence;
        selfPat.stepCount = 2u;
        selfPat.steps[0] = kActA;
        selfPat.steps[1] = kActA;
        selfPat.maxStepGapNs = 100u * kMs;
        selfPat.maxTotalWindowNs = 200u * kMs;
        selfPat.consumeOnTrigger = (consumeSelf != 0);
        NOVA_CHECK(m->RegisterPattern(selfPat));
        ComboMatch out[4]{};
        NOVA_CHECK(m->RecordActionPress(kActA, kModNone, 10u * kMs, 1u, {out, 4}) == 0u);
        NOVA_CHECK(m->RecordActionPress(kActA, kModNone, 20u * kMs, 2u, {out, 4}) == 1u);
        NOVA_CHECK(m->RecordActionPress(kActA, kModNone, 30u * kMs, 3u, {out, 4}) == (consumeSelf ? 0u : 1u));
    }
}

NOVA_TEST_NOINLINE void Core02RollbackAndFocusLost(AllocatorContext a, const ActionMap& c2Map) {
    constexpr uint64_t kMs = 1000000ULL;
    constexpr ActionId kActA = 701u;
    constexpr ActionId kActB = 702u;
    constexpr ComboId kChordHigh = 3001u;
    constexpr ComboId kSeqLow = 3003u;

    // (d3) Direct InputRouter + InputSequenceMatcher snapshot/rollback & DiscardCandidate contract.
    {
        InputRouter r;
        NOVA_CHECK(r.Initialize(a, kScope, c2Map));
        const DeviceId kb = NOVA_GET(r.Connect(DeviceKind::Keyboard, 0));

        auto m = MakeUnique<InputSequenceMatcher>(a);
        NOVA_CHECK(m);
        ComboPattern chordAB{};
        chordAB.comboId = kChordHigh;
        chordAB.kind = ComboKind::Chord;
        chordAB.stepCount = 2u;
        chordAB.steps[0] = kActA;
        chordAB.steps[1] = kActB;
        chordAB.maxStepGapNs = 50u * kMs;
        chordAB.consumeOnTrigger = true;
        chordAB.priority = 30;
        NOVA_CHECK(m->RegisterPattern(chordAB));

        InputSequenceMatcher::StateSnapshot emptySnap{};
        NOVA_CHECK(!m->RestoreState(emptySnap));
        const auto preSnap = m->CaptureState();
        NOVA_CHECK(preSnap.valid && m->RestoreState(preSnap));

        NOVA_CHECK(r.BindSequenceMatcher(m.Get()) && r.BoundSequenceMatcher() == m.Get());
        NOVA_CHECK(r.Collect({kb, EventKind::Down, ControlCode(PhysicalKey::KeyJ)}, 1000u));
        NOVA_CHECK(r.Collect({kb, EventKind::Down, ControlCode(PhysicalKey::KeyK)}, 2000u));
        NOVA_CHECK(r.Collect({kb, EventKind::Up, ControlCode(PhysicalKey::KeyJ)}, 3000u));

        NOVA_CHECK(r.BeginStep(1));
        NOVA_CHECK(m->HasOpenStepTransaction() && m->OpenStepTransactionTick() == 1u);
        ComboMatch attempt1[8]{};
        const uint32_t hits1 = NOVA_GET(r.EvaluateCandidateCombos(*m, 16666667ULL, {attempt1, 8}));
        NOVA_CHECK(hits1 == 1u && attempt1[0].comboId == kChordHigh && attempt1[0].triggerSequence == 1u);
        NOVA_CHECK(!r.ConsumeBuffered(kActA) && !r.ConsumeBuffered(kActB));

        NOVA_CHECK(r.RollbackStep(1));
        NOVA_CHECK(!m->HasOpenStepTransaction());

        NOVA_CHECK(r.BeginStep(1));
        ComboMatch retry[8]{};
        const uint32_t hitsRetry = NOVA_GET(r.EvaluateCandidateCombos(*m, 16666667ULL, {retry, 8}));
        NOVA_CHECK(hitsRetry == 1u && retry[0].comboId == kChordHigh && retry[0].triggerSequence == 1u);
        NOVA_CHECK(r.CommitStep(1));
        NOVA_CHECK(!m->HasOpenStepTransaction());

        const ActionFrame* f2 = NOVA_GET(r.Step(2));
        NOVA_CHECK(m->EvaluateFrame(*f2, 33333334ULL, {retry, 8}) == 0u);

        NOVA_CHECK(r.Collect({kb, EventKind::Up, ControlCode(PhysicalKey::KeyK)}, 10000u));
        NOVA_CHECK(r.Step(3));
        NOVA_CHECK(r.Collect({kb, EventKind::Down, ControlCode(PhysicalKey::KeyJ)}, 12000u));
        NOVA_CHECK(r.Collect({kb, EventKind::Down, ControlCode(PhysicalKey::KeyK)}, 13000u));
        NOVA_CHECK(r.BeginStep(4));
        NOVA_CHECK(NOVA_GET(r.EvaluateCandidateCombos(*m, 66666668ULL, {retry, 8})) == 1u &&
                   retry[0].triggerSequence == 2u);
        NOVA_CHECK(r.DiscardCandidate());
        NOVA_CHECK(!m->HasOpenStepTransaction());
        NOVA_CHECK(r.Collect({kb, EventKind::Up, ControlCode(PhysicalKey::KeyJ)}, 14000u));
        NOVA_CHECK(r.Collect({kb, EventKind::Up, ControlCode(PhysicalKey::KeyK)}, 15000u));
        NOVA_CHECK(r.Step(4));
        NOVA_CHECK(r.Collect({kb, EventKind::Down, ControlCode(PhysicalKey::KeyJ)}, 20000u));
        NOVA_CHECK(r.Collect({kb, EventKind::Down, ControlCode(PhysicalKey::KeyK)}, 21000u));
        NOVA_CHECK(r.BeginStep(5));
        NOVA_CHECK(NOVA_GET(r.EvaluateCandidateCombos(*m, 83333335ULL, {retry, 8})) == 1u &&
                   retry[0].triggerSequence == 2u);
        NOVA_CHECK(r.CommitStep(5));
        NOVA_CHECK(r.BindSequenceMatcher(nullptr) && r.BoundSequenceMatcher() == nullptr);
    }

    // (e3) Complete OnFocusLost clearing (both unbound EvaluateFrame and bound matcher).
    for (int bound = 0; bound < 2; ++bound) {
        InputRouter r;
        NOVA_CHECK(r.Initialize(a, kScope, c2Map));
        const DeviceId kb = NOVA_GET(r.Connect(DeviceKind::Keyboard, 0));

        auto m = MakeUnique<InputSequenceMatcher>(a);
        NOVA_CHECK(m);
        ComboPattern seqAB{};
        seqAB.comboId = kSeqLow;
        seqAB.kind = ComboKind::Sequence;
        seqAB.stepCount = 2u;
        seqAB.steps[0] = kActA;
        seqAB.steps[1] = kActB;
        seqAB.maxStepGapNs = 500u * kMs;
        seqAB.maxTotalWindowNs = 1000u * kMs;
        NOVA_CHECK(m->RegisterPattern(seqAB));

        ComboPattern chordAB{};
        chordAB.comboId = kChordHigh;
        chordAB.kind = ComboKind::Chord;
        chordAB.stepCount = 2u;
        chordAB.steps[0] = kActA;
        chordAB.steps[1] = kActB;
        chordAB.maxStepGapNs = 500u * kMs;
        NOVA_CHECK(m->RegisterPattern(chordAB));

        if (bound) {
            NOVA_CHECK(r.BindSequenceMatcher(m.Get()));
        }

        NOVA_CHECK(r.Collect({kb, EventKind::Down, ControlCode(PhysicalKey::KeyJ)}, 1000u));
        const ActionFrame* f1 = NOVA_GET(r.Step(1));
        ComboMatch out[8]{};
        NOVA_CHECK(m->EvaluateFrame(*f1, 16666667ULL, {out, 8}) == 0u);
        NOVA_CHECK(r.KeyDown(kb, ControlCode(PhysicalKey::KeyJ)));

        NOVA_CHECK(r.OnFocusLost(2000u));
        NOVA_CHECK(!r.KeyDown(kb, ControlCode(PhysicalKey::KeyJ)));
        NOVA_CHECK(!r.ConsumeBuffered(kActA));

        const ActionFrame* f2 = NOVA_GET(r.Step(2));
        NOVA_CHECK(f2->FocusLost() && f2->Edges().Size() == 1u && f2->Edges()[0].kind == EdgeKind::Cancel);
        NOVA_CHECK(m->EvaluateFrame(*f2, 33333334ULL, {out, 8}) == 0u);

        NOVA_CHECK(r.Collect({kb, EventKind::Down, ControlCode(PhysicalKey::KeyK)}, 3000u));
        const ActionFrame* f3 = NOVA_GET(r.Step(3));
        NOVA_CHECK(m->EvaluateFrame(*f3, 50000001ULL, {out, 8}) == 0u);

        NOVA_CHECK(r.Collect({kb, EventKind::Up, ControlCode(PhysicalKey::KeyK)}, 4000u));
        NOVA_CHECK(r.Collect({kb, EventKind::Down, ControlCode(PhysicalKey::KeyJ)}, 5000u));
        NOVA_CHECK(r.Collect({kb, EventKind::Up, ControlCode(PhysicalKey::KeyJ)}, 6000u));
        const ActionFrame* f4 = NOVA_GET(r.Step(4));
        NOVA_CHECK(m->EvaluateFrame(*f4, 66666668ULL, {out, 8}) == 0u);
        NOVA_CHECK(r.OnFocusLost(7000u));
        const ActionFrame* f5 = NOVA_GET(r.Step(5));
        NOVA_CHECK(f5->FocusLost() && f5->Edges().IsEmpty());
        NOVA_CHECK(m->EvaluateFrame(*f5, 83333335ULL, {out, 8}) == 0u);
        NOVA_CHECK(r.Collect({kb, EventKind::Down, ControlCode(PhysicalKey::KeyK)}, 8000u));
        const ActionFrame* f6 = NOVA_GET(r.Step(6));
        NOVA_CHECK(m->EvaluateFrame(*f6, 100000002ULL, {out, 8}) == 0u);

        NOVA_CHECK(r.Collect({kb, EventKind::Up, ControlCode(PhysicalKey::KeyK)}, 9000u));
        const ActionFrame* f7 = NOVA_GET(r.Step(7));
        NOVA_CHECK(m->EvaluateFrame(*f7, 116666669ULL, {out, 8}) == 0u);
        NOVA_CHECK(r.Collect({kb, EventKind::Down, ControlCode(PhysicalKey::KeyJ)}, 10000u));
        NOVA_CHECK(r.Collect({kb, EventKind::Down, ControlCode(PhysicalKey::KeyK)}, 11000u));
        const ActionFrame* f8 = NOVA_GET(r.Step(8));
        NOVA_CHECK(m->EvaluateFrame(*f8, 133333336ULL, {out, 8}) == 1u && out[0].comboId == kChordHigh);
    }
}

NOVA_TEST_NOINLINE void Core02Regression(AllocatorContext a) {
    constexpr ActionId kActA = 701u;
    constexpr ActionId kActB = 702u;
    constexpr ActionId kActC = 703u;
    constexpr ActionId kActD = 704u;
    ActionDef acts[] = {
        {kActA, ActionValueType::Button, AggregateMode::MaxMagnitude, 4u},
        {kActB, ActionValueType::Button, AggregateMode::MaxMagnitude, 4u},
        {kActC, ActionValueType::Button, AggregateMode::MaxMagnitude, 4u},
        {kActD, ActionValueType::Button, AggregateMode::MaxMagnitude, 4u},
    };
    InputBinding binds[] = {
        {701u, kActA, DeviceKind::Keyboard, ControlCode(PhysicalKey::KeyJ)},
        {702u, kActB, DeviceKind::Keyboard, ControlCode(PhysicalKey::KeyK)},
        {703u, kActC, DeviceKind::Keyboard, ControlCode(PhysicalKey::KeyL)},
        {704u, kActD, DeviceKind::Keyboard, ControlCode(PhysicalKey::KeyU)},
    };
    ActionMap c2Map;
    NOVA_CHECK(c2Map.Load(a, {acts, 4}, {binds, 4}));
    Core02IntraStepOrderAndTimestamp(a, c2Map);
    Core02ConsumePriorityAndOverlap(a, c2Map);
    Core02RollbackAndFocusLost(a, c2Map);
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
        Wave9InputUpgrades(a);
        Core02Regression(a);
    }
    NOVA_CHECK(!heap.ActiveBytes() && !heap.ActiveCount() && !heap.InvalidDeallocationCount() &&
               !heap.CrossContextDeallocationCount());
    printf("NOVA_INPUT_TESTS groups=%u checks=%u leaks=0\n", groups, checks);
    return groups == 12 ? 0 : 1;
}

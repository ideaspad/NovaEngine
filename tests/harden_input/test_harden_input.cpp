#include "input.hpp"

#include <float.h>
#include <limits.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <utility>

namespace {

using namespace nova;
using namespace nova::input;

uint64_t g_checks = 0;
uint32_t g_groups = 0;

constexpr InputScope kScope{11, 29, 1};
constexpr ActionId kJump = 1;
constexpr ActionId kMove = 2;
constexpr ActionId kAim = 3;
constexpr ActionId kBack = 4;
constexpr ActionId kThrottle = 5;
constexpr ActionId kChordSuper = 6;
constexpr ActionId kAnalogBtn = 7;

void CheckImpl(bool condition, const char* expr, int line) {
    ++g_checks;
    if (!condition) {
        fprintf(stderr, "FAIL line %d: %s\n", line, expr);
        exit(1);
    }
}

#define NOVA_CHECK(x) CheckImpl(static_cast<bool>(x), #x, __LINE__)

template <class T>
T MustImpl(Result<T> result, int line) {
    ++g_checks;
    if (!result) {
        const auto err = result.GetError();
        fprintf(stderr, "FAIL line %d: error=%u pos=%u msg=%.*s\n", line, static_cast<unsigned>(err.code),
                err.position, static_cast<int>(err.message.Size()), err.message.Data());
        exit(1);
    }
    return std::move(result.Value());
}

#define NOVA_GET(x) MustImpl((x), __LINE__)

uint64_t HashWord(uint64_t hash, uint64_t word) noexcept {
    return Mix64(hash ^ word);
}

uint64_t HashFloatBits(uint64_t hash, float value) noexcept {
    if (value == 0.0f) {
        value = 0.0f; // Normalize -0.0f for deterministic cross-target digest.
    }
    uint32_t bits = 0;
    memcpy(&bits, &value, sizeof(bits));
    return HashWord(hash, static_cast<uint64_t>(bits));
}

uint64_t HashFrame(uint64_t hash, const ActionFrame& frame) noexcept {
    hash = HashWord(hash, frame.Tick());
    hash = HashWord(hash, frame.Scope().session);
    hash = HashWord(hash, frame.Scope().world);
    hash = HashWord(hash, frame.Scope().player);
    hash = HashWord(hash, static_cast<uint64_t>(frame.Actions().Size()));
    for (size_t i = 0; i < frame.Actions().Size(); ++i) {
        const auto& s = frame.Actions()[i];
        hash = HashWord(hash, s.action);
        hash = HashWord(hash, static_cast<uint32_t>(s.x));
        hash = HashWord(hash, static_cast<uint32_t>(s.y));
        hash = HashWord(hash, s.heldTicks);
        const uint64_t flags = (s.held ? 1u : 0u) | (s.justPressed ? 2u : 0u) | (s.justReleased ? 4u : 0u) |
                               (s.buffered ? 8u : 0u) | (s.pointer ? 16u : 0u);
        hash = HashWord(hash, flags);
    }
    hash = HashWord(hash, static_cast<uint64_t>(frame.Edges().Size()));
    for (size_t i = 0; i < frame.Edges().Size(); ++i) {
        const auto& e = frame.Edges()[i];
        hash = HashWord(hash, e.action);
        hash = HashWord(hash, e.sequence);
        hash = HashWord(hash, static_cast<uint32_t>(e.kind));
    }
    return hash;
}

const ActionSnapshot& FindAction(const ActionFrame* frame, ActionId id) {
    NOVA_CHECK(frame != nullptr);
    const ActionSnapshot* snap = frame->Find(id);
    NOVA_CHECK(snap != nullptr);
    return *snap;
}

void AssertFramesEqual(const ActionFrame& lhs, const ActionFrame& rhs) {
    NOVA_CHECK(lhs.Tick() == rhs.Tick());
    NOVA_CHECK(lhs.Scope() == rhs.Scope());
    NOVA_CHECK(lhs.Actions().Size() == rhs.Actions().Size());
    NOVA_CHECK(lhs.Edges().Size() == rhs.Edges().Size());
    for (size_t i = 0; i < lhs.Actions().Size(); ++i) {
        NOVA_CHECK(lhs.Actions()[i] == rhs.Actions()[i]);
    }
    for (size_t i = 0; i < lhs.Edges().Size(); ++i) {
        NOVA_CHECK(lhs.Edges()[i] == rhs.Edges()[i]);
    }
}

camera::ScreenAdapter MakeScreen(uint64_t revision = 1, uint32_t width = 1000, uint32_t height = 600) {
    camera::ScreenAdapter screen;
    camera::ScreenAdapterConfig config{};
    config.designWidth = 400.0f;
    config.designHeight = 300.0f;
    config.scaleMode = camera::ScaleMode::Letterbox;
    NOVA_CHECK(screen.Configure(config));
    camera::SurfaceMetrics metrics{};
    metrics.logicalWidth = width;
    metrics.logicalHeight = height;
    metrics.rawDpr = 2.0f;
    metrics.revision = revision;
    NOVA_CHECK(screen.CommitMetrics(metrics));
    return screen;
}

struct TraceSink {
    static constexpr uint32_t kMaxPointers = 64;
    static constexpr uint32_t kMaxRaw = 4096;
    PointerEvent pointers[kMaxPointers]{};
    Array<RawEvent> raw;
    uint32_t pointerCount = 0;
    uint32_t totalPointers = 0;
    uint32_t cancelCount = 0;
    uint32_t uiCancelCount = 0;
    uint32_t gameCancelCount = 0;
    uint32_t rawCount = 0;

    explicit TraceSink(AllocatorContext alloc = {}, bool reserveRaw = false) : raw(alloc) {
        if (reserveRaw && alloc.IsValid()) {
            NOVA_CHECK(raw.Reserve(kMaxRaw));
        }
    }

    static uint64_t HitTest(void*, Vec2 pos) {
        return Rect2{{0.0f, 0.0f}, {80.0f, 80.0f}}.HasPoint(pos) ? 777u : 0u;
    }

    static void OnPointer(void* ctx, const PointerEvent& ev) {
        auto& sink = *static_cast<TraceSink*>(ctx);
        ++sink.totalPointers;
        if (ev.kind == EventKind::Cancel) {
            ++sink.cancelCount;
            if (ev.target != 0) {
                ++sink.uiCancelCount;
            } else {
                ++sink.gameCancelCount;
            }
        }
        if (sink.pointerCount < kMaxPointers) {
            sink.pointers[sink.pointerCount++] = ev;
        }
    }

    static void OnRecord(void* ctx, const RawEvent& ev) {
        auto& sink = *static_cast<TraceSink*>(ctx);
        if (sink.rawCount < kMaxRaw && sink.raw.TryPushBack(ev)) {
            ++sink.rawCount;
        }
    }

    RouteHooks Hooks(bool recordRaw = false) {
        return {this, HitTest, OnPointer, recordRaw ? OnRecord : nullptr};
    }
};

// Custom allocator wrapper that can deterministically fail the N-th allocation.
class FailingAllocator final : public IAllocator {
public:
    explicit FailingAllocator(HeapAllocator& backing, uint64_t failAtIndex) noexcept
        : m_backing(backing), m_failAt(failAtIndex), m_instanceId(NextAllocatorInstanceId()) {}

    [[nodiscard]] uint64_t InstanceId() const noexcept override { return m_instanceId; }

    [[nodiscard]] AllocatorContext Context() noexcept { return MakeAllocatorContext(*this); }

    [[nodiscard]] void* Allocate(size_t sizeBytes, size_t alignment) noexcept override {
        const uint64_t current = m_attempts++;
        if (current >= m_failAt) {
            ++m_forcedFailures;
            return nullptr;
        }
        return m_backing.Allocate(sizeBytes, alignment);
    }

    [[nodiscard]] bool Deallocate(void* ptr, size_t sizeBytes, size_t alignment) noexcept override {
        return m_backing.Deallocate(ptr, sizeBytes, alignment);
    }

    uint64_t Attempts() const noexcept { return m_attempts; }
    uint64_t ForcedFailures() const noexcept { return m_forcedFailures; }

private:
    HeapAllocator& m_backing;
    uint64_t m_failAt = 0;
    uint64_t m_attempts = 0;
    uint64_t m_forcedFailures = 0;
    uint64_t m_instanceId = 0;
};

ActionMap BuildRichMapping(AllocatorContext alloc) {
    ActionDef actions[] = {
        {kJump, ActionValueType::Button, AggregateMode::MaxMagnitude, 4},
        {kMove, ActionValueType::Axis2D, AggregateMode::MaxMagnitude, 0},
        {kAim, ActionValueType::Pointer, AggregateMode::LastChanged, 0},
        {kBack, ActionValueType::Button, AggregateMode::MaxMagnitude, 0},
        {kThrottle, ActionValueType::Axis1D, AggregateMode::SumClamp, 0},
        {kChordSuper, ActionValueType::Button, AggregateMode::MaxMagnitude, 2},
        {kAnalogBtn, ActionValueType::Button, AggregateMode::MaxMagnitude, 0},
    };
    InputBinding bindings[] = {
        {101, kJump, DeviceKind::Keyboard, 32},
        {102, kJump, DeviceKind::Gamepad, 4},
        {103, kJump, DeviceKind::Virtual, 1},
        {201, kMove, DeviceKind::Keyboard, 'D', 'A', 'W', 'S'},
        {202, kMove, DeviceKind::Gamepad, 8, 0, 0, 0, kNoSlot, {0.2f, 0.9f, 1.0f, 0.5f, 0.35f, Deadzone::Radial}},
        {301, kAim, DeviceKind::Mouse, 1},
        {302, kAim, DeviceKind::Touch, 1},
        {401, kBack, DeviceKind::Keyboard, 27},
        {402, kBack, DeviceKind::Gamepad, 7},
        {501, kThrottle, DeviceKind::Gamepad, 9, 0, 0, 0, kNoSlot, {0.1f, 0.9f, 1.0f, 0.5f, 0.4f, Deadzone::Axial}},
        {502, kThrottle, DeviceKind::Virtual, 2, 0, 0, 0, kNoSlot, {0.1f, 0.9f, 1.0f, 0.5f, 0.4f, Deadzone::Axial}},
        {601, kChordSuper, DeviceKind::Keyboard, 'Q'},
        {701, kAnalogBtn, DeviceKind::Gamepad, 10, 0, 0, 0, kNoSlot, {0.2f, 0.9f, 1.0f, 0.6f, 0.4f, Deadzone::Axial}},
    };
    ActionMap map;
    NOVA_CHECK(map.Load(alloc, {actions, 7}, {bindings, 13}));
    return map;
}

void AssertFrameInvariants(const ActionFrame& frame, const ActionMap& map) {
    const auto actions = frame.Actions();
    NOVA_CHECK(actions.Size() == map.Actions().Size());
    for (size_t i = 0; i < actions.Size(); ++i) {
        const auto& snap = actions[i];
        const auto& def = map.Actions()[i];
        NOVA_CHECK(snap.action == def.actionId);
        NOVA_CHECK(snap.pointer == (def.type == ActionValueType::Pointer));
        const Vec2 v = snap.Value();
        NOVA_CHECK(isfinite(v.x) && isfinite(v.y));
        if (snap.pointer) {
            NOVA_CHECK(snap.x >= -2048000000 && snap.x <= 2048000000);
            NOVA_CHECK(snap.y >= -2048000000 && snap.y <= 2048000000);
        } else {
            NOVA_CHECK(snap.x >= -32767 && snap.x <= 32767);
            NOVA_CHECK(snap.y >= -32767 && snap.y <= 32767);
            NOVA_CHECK(v.Length() <= 1.0001f);
        }
        if (def.type == ActionValueType::Button) {
            if (snap.held) {
                NOVA_CHECK(snap.x == 32767 && snap.y == 0);
            } else {
                NOVA_CHECK(snap.x == 0 && snap.y == 0);
            }
        } else if (def.type == ActionValueType::Axis1D) {
            NOVA_CHECK(snap.y == 0);
        }
        if (!snap.held) {
            NOVA_CHECK(snap.heldTicks == 0);
        } else {
            NOVA_CHECK(snap.heldTicks >= 1);
        }

        // Edge summary consistency with frame.Edges().
        bool sawPress = false;
        bool sawReleaseOrCancel = false;
        const auto edges = frame.Edges();
        for (size_t e = 0; e < edges.Size(); ++e) {
            if (edges[e].action == snap.action) {
                if (edges[e].kind == EdgeKind::Press) {
                    sawPress = true;
                } else {
                    sawReleaseOrCancel = true;
                }
            }
        }
        NOVA_CHECK(snap.justPressed == sawPress);
        NOVA_CHECK(snap.justReleased == sawReleaseOrCancel);
    }

    const auto edges = frame.Edges();
    for (size_t e = 0; e < edges.Size(); ++e) {
        NOVA_CHECK(map.ActionIndex(edges[e].action) != UINT32_MAX);
        NOVA_CHECK(edges[e].kind == EdgeKind::Press || edges[e].kind == EdgeKind::Release ||
                   edges[e].kind == EdgeKind::Cancel);
        if (e > 0) {
            // Multiple actions may share one FocusLost/Resync/ContextChanged sequence,
            // so sequences are non-decreasing globally and strictly increasing per action
            // for live non-cancel sequences.
            NOVA_CHECK(edges[e - 1].sequence <= edges[e].sequence);
        }
    }
}

// ============================================================================
// Group 1: HARDEN-CHORD-01
// Chord priority, composite SOCD cancellation, canonical stableBindingId
// registration-order invariance, aggregate arbitration, and padSlot isolation.
// ============================================================================
uint64_t TestChordAndPriority(AllocatorContext alloc) {
    uint64_t hash = UINT64_C(0x1010101010101001);

    // 1A. Composite Axis2D SOCD (2-key diagonal, 2-key opposing, 3-key chord, 4-key chord, partial release).
    {
        ActionMap map = BuildRichMapping(alloc);
        InputRouter router;
        NOVA_CHECK(router.Initialize(alloc, kScope, map));
        const DeviceId kb = NOVA_GET(router.Connect(DeviceKind::Keyboard, 10));

        // Opposing horizontal: D + A => X cancels to 0, not held.
        NOVA_CHECK(router.Collect({kb, EventKind::Down, 'D'}, 11));
        NOVA_CHECK(router.Collect({kb, EventKind::Down, 'A'}, 12));
        const ActionFrame* f1 = NOVA_GET(router.Step(1));
        AssertFrameInvariants(*f1, map);
        NOVA_CHECK(FindAction(f1, kMove).x == 0 && FindAction(f1, kMove).y == 0 && !FindAction(f1, kMove).held);
        hash = HashFrame(hash, *f1);

        // 4-key chord (D + A + W + S) => full cancellation {0, 0}, not held.
        NOVA_CHECK(router.Collect({kb, EventKind::Down, 'W'}, 13));
        NOVA_CHECK(router.Collect({kb, EventKind::Down, 'S'}, 14));
        const ActionFrame* f2 = NOVA_GET(router.Step(2));
        AssertFrameInvariants(*f2, map);
        NOVA_CHECK(FindAction(f2, kMove).x == 0 && FindAction(f2, kMove).y == 0 && !FindAction(f2, kMove).held);
        hash = HashFrame(hash, *f2);

        // Duplicate Down while already physically held is ignored cleanly.
        NOVA_CHECK(router.Collect({kb, EventKind::Down, 'W'}, 15));
        NOVA_CHECK(router.Collect({kb, EventKind::Down, 'D'}, 16));
        const ActionFrame* f3 = NOVA_GET(router.Step(3));
        AssertFrameInvariants(*f3, map);
        NOVA_CHECK(f3->Edges().IsEmpty() && !FindAction(f3, kMove).held);
        hash = HashFrame(hash, *f3);

        // Partial release from 4-key chord: release A => W+S cancel, D active => {+32767, 0}.
        NOVA_CHECK(router.Collect({kb, EventKind::Up, 'A'}, 17));
        const ActionFrame* f4 = NOVA_GET(router.Step(4));
        AssertFrameInvariants(*f4, map);
        NOVA_CHECK(FindAction(f4, kMove).x == 32767 && FindAction(f4, kMove).y == 0 && FindAction(f4, kMove).held &&
                   FindAction(f4, kMove).justPressed);
        hash = HashFrame(hash, *f4);

        // Release S while D+W held => diagonal {+23170, -23170}, unit circle clamped.
        NOVA_CHECK(router.Collect({kb, EventKind::Up, 'S'}, 18));
        const ActionFrame* f5 = NOVA_GET(router.Step(5));
        AssertFrameInvariants(*f5, map);
        NOVA_CHECK(FindAction(f5, kMove).x == 23170 && FindAction(f5, kMove).y == -23170 &&
                   FindAction(f5, kMove).held && FindAction(f5, kMove).heldTicks == 2);
        hash = HashFrame(hash, *f5);

        // Stray Up on already-released key produces zero edges.
        NOVA_CHECK(router.Collect({kb, EventKind::Up, 'S'}, 19));
        NOVA_CHECK(router.Collect({kb, EventKind::Up, 'A'}, 20));
        const ActionFrame* f6 = NOVA_GET(router.Step(6));
        AssertFrameInvariants(*f6, map);
        NOVA_CHECK(f6->Edges().IsEmpty() && FindAction(f6, kMove).x == 23170 && FindAction(f6, kMove).y == -23170);
        hash = HashFrame(hash, *f6);
    }

    // 1B. Registration-order invariance: 4 permutations of bindings produce identical canonical order & frames.
    {
        ActionDef defs[] = {
            {1, ActionValueType::Axis1D, AggregateMode::MaxMagnitude, 0},
            {2, ActionValueType::Axis1D, AggregateMode::LastChanged, 0},
            {3, ActionValueType::Axis2D, AggregateMode::SumClamp, 0},
        };
        InputBinding base[] = {
            {10, 1, DeviceKind::Gamepad, 1},
            {20, 1, DeviceKind::Virtual, 1},
            {5, 1, DeviceKind::Keyboard, 'K', 'J'},
            {30, 2, DeviceKind::Gamepad, 2},
            {15, 2, DeviceKind::Virtual, 2},
            {40, 3, DeviceKind::Gamepad, 3},
            {25, 3, DeviceKind::Virtual, 3},
        };
        const uint32_t perms[4][7] = {
            {0, 1, 2, 3, 4, 5, 6},
            {6, 5, 4, 3, 2, 1, 0},
            {2, 0, 5, 1, 6, 3, 4},
            {4, 6, 1, 3, 0, 2, 5},
        };
        uint64_t expectedDigest = 0;
        for (uint32_t p = 0; p < 4; ++p) {
            InputBinding ordered[7]{};
            for (uint32_t i = 0; i < 7; ++i) {
                ordered[i] = base[perms[p][i]];
            }
            ActionMap map;
            NOVA_CHECK(map.Load(alloc, {defs, 3}, {ordered, 7}));
            // Verify bindings are strictly sorted ascending by stableBindingId.
            for (size_t i = 1; i < map.Bindings().Size(); ++i) {
                NOVA_CHECK(map.Bindings()[i - 1].stableBindingId < map.Bindings()[i].stableBindingId);
            }

            InputRouter router;
            NOVA_CHECK(router.Initialize(alloc, kScope, map));
            const DeviceId kb = NOVA_GET(router.Connect(DeviceKind::Keyboard, 1));
            const DeviceId pad = NOVA_GET(router.Connect(DeviceKind::Gamepad, 2));
            const DeviceId virt = NOVA_GET(router.Connect(DeviceKind::Virtual, 3));

            uint64_t runDigest = UINT64_C(0x55AA);
            // Exact magnitude tie on action 1: pad (+0.75, id=10) vs virt (-0.75, id=20) => id=10 (+0.75) wins!
            NOVA_CHECK(router.Collect({virt, EventKind::Axis, 2, {0.6f, 0.0f}}, 4));
            NOVA_CHECK(router.Collect({pad, EventKind::Axis, 2, {-0.4f, 0.0f}}, 5));
            NOVA_CHECK(router.Collect({virt, EventKind::Axis, 1, {-0.75f, 0.0f}}, 6));
            NOVA_CHECK(router.Collect({pad, EventKind::Axis, 1, {0.75f, 0.0f}}, 7));
            // SumClamp opposing cancellation on action 3: (+0.8, 0) + (-0.8, 0) => {0, 0}, !held.
            NOVA_CHECK(router.Collect({pad, EventKind::Axis, 3, {0.8f, 0.0f}}, 8));
            NOVA_CHECK(router.Collect({virt, EventKind::Axis, 3, {-0.8f, 0.0f}}, 9));
            const ActionFrame* f1 = NOVA_GET(router.Step(1));
            AssertFrameInvariants(*f1, map);
            NOVA_CHECK(FindAction(f1, 1).x > 0);  // id=10 beats id=20 on exact tie
            NOVA_CHECK(FindAction(f1, 2).x < 0);  // pad changed later (seq 5 > seq 4) in LastChanged
            NOVA_CHECK(FindAction(f1, 3).x == 0 && FindAction(f1, 3).y == 0 && !FindAction(f1, 3).held);
            runDigest = HashFrame(runDigest, *f1);

            // Now keyboard composite (id=5) pushes -1.0f vs pad +0.75f => larger magnitude (-1.0) wins.
            NOVA_CHECK(router.Collect({kb, EventKind::Down, 'J'}, 10));
            // SumClamp orthogonal overflow: (+0.8, 0) + (0, +0.8) => unit circle {23170, 23170}.
            NOVA_CHECK(router.Collect({virt, EventKind::Axis, 3, {0.0f, 0.8f}}, 11));
            const ActionFrame* f2 = NOVA_GET(router.Step(2));
            AssertFrameInvariants(*f2, map);
            NOVA_CHECK(FindAction(f2, 1).x == -32767);
            NOVA_CHECK(FindAction(f2, 3).x == 23170 && FindAction(f2, 3).y == 23170 && FindAction(f2, 3).held);
            runDigest = HashFrame(runDigest, *f2);

            if (p == 0) {
                expectedDigest = runDigest;
            } else {
                NOVA_CHECK(runDigest == expectedDigest);
            }
        }
        hash = HashWord(hash, expectedDigest);
    }

    // 1C. Direct Aggregate tie-breaking across all 3 modes.
    {
        const Sample highId{{0.6f, 0.0f}, true, 10, 99};
        const Sample lowId{{-0.6f, 0.0f}, true, 10, 4};
        const Sample stronger{{0.8f, 0.0f}, true, 5, 200};
        const Sample zeroSample{{0.0f, 0.0f}, false, 999, 1};

        Sample out = highId;
        Aggregate(out, lowId, AggregateMode::MaxMagnitude);
        NOVA_CHECK(out.binding == 4 && out.value.x < 0.0f);
        Aggregate(out, stronger, AggregateMode::MaxMagnitude);
        NOVA_CHECK(out.binding == 200 && out.value.x > 0.7f);
        Aggregate(out, zeroSample, AggregateMode::MaxMagnitude);
        NOVA_CHECK(out.binding == 200); // Zero/inactive sample ignored.

        out = highId;
        Aggregate(out, lowId, AggregateMode::LastChanged);
        NOVA_CHECK(out.binding == 4); // Equal sequence breaks by smaller binding ID.
        Sample newer = highId;
        newer.changed = 11;
        Aggregate(out, newer, AggregateMode::LastChanged);
        NOVA_CHECK(out.binding == 99);

        Sample sum{};
        Aggregate(sum, highId, AggregateMode::SumClamp);
        Aggregate(sum, lowId, AggregateMode::SumClamp);
        NOVA_CHECK(AbsFloat(sum.value.x) < 1e-6f && sum.held);
    }

    // 1D. Chord priority layer via stacked contexts: modifier chord context blocks base Jump while passing ChordSuper.
    {
        ActionMap map = BuildRichMapping(alloc);
        InputRouter router;
        NOVA_CHECK(router.Initialize(alloc, kScope, map));
        const DeviceId kb = NOVA_GET(router.Connect(DeviceKind::Keyboard, 1));

        // Chord layer: priority 50 blocks everything lower, priority 100 whitelists kChordSuper.
        auto blockBase = NOVA_GET(router.PushContext({50, ContextBlockMode::BlockLower, {}}));
        auto allowChord = NOVA_GET(router.PushContext({100, ContextBlockMode::PassThrough, {&kChordSuper, 1}}));

        NOVA_CHECK(router.Collect({kb, EventKind::Down, 32}, 2));   // Jump (blocked & latched)
        NOVA_CHECK(router.Collect({kb, EventKind::Down, 'Q'}, 3));  // ChordSuper (whitelisted)
        const ActionFrame* f1 = NOVA_GET(router.Step(1));
        AssertFrameInvariants(*f1, map);
        NOVA_CHECK(FindAction(f1, kChordSuper).justPressed && FindAction(f1, kChordSuper).held);
        NOVA_CHECK(!FindAction(f1, kJump).held && !FindAction(f1, kJump).justPressed);
        hash = HashFrame(hash, *f1);

        // Release chord layer while Jump key is still physically held -> Jump stays latched (no bleed-through).
        router.PopContext(allowChord);
        router.PopContext(blockBase);
        const ActionFrame* f2 = NOVA_GET(router.Step(2));
        AssertFrameInvariants(*f2, map);
        NOVA_CHECK(!FindAction(f2, kJump).held && !FindAction(f2, kJump).justPressed);
        hash = HashFrame(hash, *f2);

        // Physical Up then Down on Jump finally fires Jump.
        NOVA_CHECK(router.Collect({kb, EventKind::Up, 32}, 4));
        NOVA_CHECK(router.Collect({kb, EventKind::Down, 32}, 5));
        const ActionFrame* f3 = NOVA_GET(router.Step(3));
        AssertFrameInvariants(*f3, map);
        NOVA_CHECK(FindAction(f3, kJump).justPressed && FindAction(f3, kJump).held);
        hash = HashFrame(hash, *f3);
    }

    // 1E. PadSlot isolation and wildcard/composite collision validation.
    {
        ActionDef defs[] = {{1, ActionValueType::Button}, {2, ActionValueType::Button}};
        // Distinct padSlots sharing code 10 on Gamepad => ALLOWED and isolated!
        InputBinding distinctPads[] = {
            {1, 1, DeviceKind::Gamepad, 10, 0, 0, 0, 0},
            {2, 2, DeviceKind::Gamepad, 10, 0, 0, 0, 1},
        };
        ActionMap padMap;
        NOVA_CHECK(padMap.Load(alloc, {defs, 2}, {distinctPads, 2}));
        InputRouter router;
        NOVA_CHECK(router.Initialize(alloc, kScope, padMap));
        const DeviceId p0 = NOVA_GET(router.Connect(DeviceKind::Gamepad, 1));
        const DeviceId p1 = NOVA_GET(router.Connect(DeviceKind::Gamepad, 2));
        NOVA_CHECK(NOVA_GET(router.PadSlot(p0)) == 0 && NOVA_GET(router.PadSlot(p1)) == 1);
        NOVA_CHECK(router.Collect({p0, EventKind::Down, 10}, 3));
        const ActionFrame* f1 = NOVA_GET(router.Step(1));
        NOVA_CHECK(FindAction(f1, 1).held && !FindAction(f1, 2).held);
        NOVA_CHECK(router.Collect({p1, EventKind::Down, 10}, 4));
        const ActionFrame* f2 = NOVA_GET(router.Step(2));
        NOVA_CHECK(FindAction(f2, 1).held && FindAction(f2, 2).held);
        hash = HashFrame(hash, *f2);

        // Wildcard padSlot (kNoSlot) MUST collide with explicit padSlot=0 on same code.
        InputBinding wildcardCollide[] = {
            {1, 1, DeviceKind::Gamepad, 10, 0, 0, 0, kNoSlot},
            {2, 2, DeviceKind::Gamepad, 10, 0, 0, 0, 0},
        };
        ActionMap bad;
        NOVA_CHECK(bad.Load(alloc, {defs, 2}, {wildcardCollide, 2}).Code() == ErrorCode::AlreadyExists);

        // Composite malformed codes: missing downCode, duplicate codes, composite on Button, Override onto secondary code.
        ActionDef axis2dDef{1, ActionValueType::Axis2D};
        InputBinding missingDown{1, 1, DeviceKind::Keyboard, 'D', 'A', 'W', 0};
        NOVA_CHECK(bad.Load(alloc, {&axis2dDef, 1}, {&missingDown, 1}).Code() == ErrorCode::InvalidArgument);
        InputBinding dupComp{1, 1, DeviceKind::Keyboard, 'D', 'A', 'W', 'D'};
        NOVA_CHECK(bad.Load(alloc, {&axis2dDef, 1}, {&dupComp, 1}).Code() == ErrorCode::InvalidArgument);
        InputBinding buttonComp{1, 1, DeviceKind::Keyboard, 'D', 'A', 0, 0};
        NOVA_CHECK(bad.Load(alloc, {&defs[0], 1}, {&buttonComp, 1}).Code() == ErrorCode::InvalidArgument);

        ActionDef twoDefs[] = {{1, ActionValueType::Axis2D}, {2, ActionValueType::Button}};
        InputBinding validComp[] = {
            {1, 1, DeviceKind::Keyboard, 'D', 'A', 'W', 'S'},
            {2, 2, DeviceKind::Keyboard, 'X'},
        };
        NOVA_CHECK(bad.Load(alloc, {twoDefs, 2}, {validComp, 2}));
        // Override binding 1 primaryCode onto its own negativeCode 'A' => InvalidArgument.
        NOVA_CHECK(bad.Override({1, 'A'}).Code() == ErrorCode::InvalidArgument);
        // Override binding 2 onto binding 1's upCode 'W' => AlreadyExists.
        NOVA_CHECK(bad.Override({2, 'W'}).Code() == ErrorCode::AlreadyExists);
        // Override binding 2 onto unused 'Z' => Ok.
        NOVA_CHECK(bad.Override({2, 'Z'}));
    }

    ++g_groups;
    printf("HARDEN-CHORD-01 ok hash=%016llx\n", static_cast<unsigned long long>(hash));
    return hash;
}

// ============================================================================
// Group 2: HARDEN-DEADZONE-02
// Deadzone clamping (radial & axial), calibration rejection matrix,
// hysteresis boundaries, anti-chatter, subnormal/zero safety, quantization.
// ============================================================================
uint64_t TestDeadzoneAndCalibration(AllocatorContext alloc) {
    uint64_t hash = UINT64_C(0x2020202020202002);

    // 2A. Exhaustive malformed Calibration rejection matrix.
    {
        const ActionDef def{1, ActionValueType::Axis2D};
        const Calibration good{0.2f, 0.8f, 1.0f, 0.6f, 0.4f, Deadzone::Radial};
        ActionMap map;

        const float nonFinite[] = {NAN, -NAN, INFINITY, -INFINITY};
        for (float bad : nonFinite) {
            for (int field = 0; field < 5; ++field) {
                InputBinding b{1, 1, DeviceKind::Gamepad, 1};
                b.calibration = good;
                if (field == 0) b.calibration.inner = bad;
                if (field == 1) b.calibration.outer = bad;
                if (field == 2) b.calibration.scale = bad;
                if (field == 3) b.calibration.press = bad;
                if (field == 4) b.calibration.release = bad;
                NOVA_CHECK(map.Load(alloc, {&def, 1}, {&b, 1}).Code() == ErrorCode::InvalidArgument);
            }
        }

        const Calibration badCals[] = {
            {-0.01f, 0.8f, 1.0f, 0.6f, 0.4f, Deadzone::Radial},    // inner < 0
            {0.8f, 0.8f, 1.0f, 0.6f, 0.4f, Deadzone::Radial},      // inner == outer
            {0.85f, 0.8f, 1.0f, 0.6f, 0.4f, Deadzone::Radial},     // inner > outer
            {0.2f, 1.001f, 1.0f, 0.6f, 0.4f, Deadzone::Radial},    // outer > 1
            {0.0f, 0.0f, 1.0f, 0.6f, 0.4f, Deadzone::Radial},      // outer == 0
            {0.2f, 0.8f, 0.0f, 0.6f, 0.4f, Deadzone::Radial},      // scale == 0
            {0.2f, 0.8f, -0.0f, 0.6f, 0.4f, Deadzone::Radial},     // scale == -0
            {0.2f, 0.8f, 1024.01f, 0.6f, 0.4f, Deadzone::Radial},  // scale > 1024
            {0.2f, 0.8f, -1024.01f, 0.6f, 0.4f, Deadzone::Radial}, // scale < -1024
            {0.2f, 0.8f, 1.0f, 0.6f, -0.01f, Deadzone::Radial},    // release < 0
            {0.2f, 0.8f, 1.0f, 0.6f, 0.6f, Deadzone::Radial},      // release == press
            {0.2f, 0.8f, 1.0f, 0.4f, 0.6f, Deadzone::Radial},      // release > press
            {0.2f, 0.8f, 1.0f, 1.001f, 0.4f, Deadzone::Radial},    // press > 1
            {0.2f, 0.8f, 1.0f, 0.6f, 0.4f, static_cast<Deadzone>(2)},
            {0.2f, 0.8f, 1.0f, 0.6f, 0.4f, static_cast<Deadzone>(255)},
        };
        for (const auto& cal : badCals) {
            InputBinding b{1, 1, DeviceKind::Gamepad, 1};
            b.calibration = cal;
            NOVA_CHECK(map.Load(alloc, {&def, 1}, {&b, 1}).Code() == ErrorCode::InvalidArgument);
        }

        // Valid extreme calibration boundaries MUST be accepted.
        const Calibration validExtremes[] = {
            {0.0f, 1.0f, 1.0f, 1.0f, 0.0f, Deadzone::Radial},
            {0.0f, 1e-4f, 1024.0f, 0.5f, 0.0f, Deadzone::Radial},
            {0.999f, 1.0f, -1024.0f, 1.0f, 0.999f, Deadzone::Axial},
        };
        for (const auto& cal : validExtremes) {
            InputBinding b{1, 1, DeviceKind::Gamepad, 1};
            b.calibration = cal;
            NOVA_CHECK(map.Load(alloc, {&def, 1}, {&b, 1}));
        }
    }

    // 2B. Radial deadzone dense angle x radius sweep: inner=0, monotonicity, rotational invariance, unit cap.
    {
        InputBinding b{7, 1, DeviceKind::Gamepad, 1};
        b.calibration = {0.2f, 0.85f, 1.0f, 0.55f, 0.35f, Deadzone::Radial};

        constexpr float kPi = 3.14159265358979323846f;
        float refMag[29]{};
        for (int a = 0; a < 16; ++a) {
            const float angle = (2.0f * kPi * static_cast<float>(a)) / 16.0f;
            const float cx = cosf(angle);
            const float sy = sinf(angle);
            float prevMag = 0.0f;
            for (int rIdx = 0; rIdx <= 28; ++rIdx) {
                const float r = static_cast<float>(rIdx) * 0.05f; // 0.00 .. 1.40
                const Vec2 in{r * cx, r * sy};
                const Sample s = Process(b, ActionValueType::Axis2D, in, false, 1);
                const float mag = s.value.Length();
                NOVA_CHECK(isfinite(s.value.x) && isfinite(s.value.y) && isfinite(mag));
                NOVA_CHECK(mag <= 1.00001f);
                NOVA_CHECK(mag + 1e-5f >= prevMag); // Monotonicity along ray.
                if (r <= 0.1999f) {
                    NOVA_CHECK(s.value.x == 0.0f && s.value.y == 0.0f && !s.held);
                } else if (r >= 0.8501f) {
                    NOVA_CHECK(AbsFloat(mag - 1.0f) <= 1e-4f && s.held);
                    // Direction preserved: dot product with unit ray ~= 1.
                    const float dot = s.value.x * cx + s.value.y * sy;
                    NOVA_CHECK(dot >= 0.9995f);
                }
                if (a == 0) {
                    refMag[rIdx] = mag;
                } else {
                    NOVA_CHECK(AbsFloat(mag - refMag[rIdx]) <= 2e-4f); // Rotational symmetry.
                }
                prevMag = mag;
            }
        }
        // Hash deterministic cardinal & diagonal checkpoints (avoid libm cosf/sinf ULP differences across platforms).
        const Vec2 checkpoints[] = {
            {0.0f, 0.0f},   {0.2f, 0.0f},   {0.25f, 0.0f}, {0.3f, 0.4f},  {0.6f, 0.6f},
            {0.85f, 0.0f},  {1.0f, 1.0f},   {-1.0f, 0.5f}, {0.0f, -0.525f},
        };
        for (const auto& pt : checkpoints) {
            const Sample s = Process(b, ActionValueType::Axis2D, pt, false, 1);
            hash = HashFloatBits(hash, s.value.x);
            hash = HashFloatBits(hash, s.value.y);
            hash = HashWord(hash, s.held ? 1u : 0u);
        }

        // Zero, -0.0f, and tiny/subnormal inputs with inner == 0: must never divide by zero or emit NaN.
        b.calibration.inner = 0.0f;
        const Vec2 tinyCases[] = {
            {0.0f, 0.0f}, {-0.0f, -0.0f}, {1e-30f, 1e-30f}, {1e-20f, 0.0f}, {FLT_MIN, 0.0f}, {1e-40f, -1e-40f},
        };
        for (const auto& pt : tinyCases) {
            const Sample s = Process(b, ActionValueType::Axis2D, pt, false, 1);
            NOVA_CHECK(isfinite(s.value.x) && isfinite(s.value.y));
            NOVA_CHECK(s.value.Length() <= 1.00001f);
        }

        // Extreme positive and negative scale (+/-1024) still strictly unit-circle clamped.
        b.calibration = {0.1f, 0.9f, 1024.0f, 0.5f, 0.4f, Deadzone::Radial};
        const Sample posHuge = Process(b, ActionValueType::Axis2D, {0.11f, 0.11f}, false, 1);
        NOVA_CHECK(AbsFloat(posHuge.value.Length() - 1.0f) <= 1e-4f && posHuge.held);
        b.calibration.scale = -1024.0f;
        const Sample negHuge = Process(b, ActionValueType::Axis2D, {0.11f, 0.11f}, false, 1);
        NOVA_CHECK(AbsFloat(negHuge.value.Length() - 1.0f) <= 1e-4f && negHuge.held);
        NOVA_CHECK(negHuge.value.x < 0.0f && negHuge.value.y < 0.0f);
    }

    // 2C. Axial deadzone, Axis1D/Button Y-stripping, and negative scale inversion.
    {
        InputBinding b{9, 1, DeviceKind::Gamepad, 1};
        b.calibration = {0.2f, 0.8f, 1.0f, 0.5f, 0.4f, Deadzone::Axial};
        // Axial zeroes Y <= 0.2 independently while keeping X.
        const Sample ax1 = Process(b, ActionValueType::Axis2D, {0.5f, 0.19f}, false, 1);
        NOVA_CHECK(AbsFloat(ax1.value.x - 0.5f) < 1e-5f && ax1.value.y == 0.0f && ax1.held);
        // Axial corner {0.9, 0.9} remaps to {1, 1} then LimitMagnitude clamps to {0.7071, 0.7071}.
        const Sample axCorner = Process(b, ActionValueType::Axis2D, {0.9f, 0.9f}, false, 1);
        NOVA_CHECK(AbsFloat(axCorner.value.Length() - 1.0f) <= 1e-4f);
        NOVA_CHECK(AbsFloat(axCorner.value.x - axCorner.value.y) <= 1e-5f);
        // Axis1D and Button strip Y component completely.
        const Sample a1d = Process(b, ActionValueType::Axis1D, {0.0f, 0.95f}, false, 1);
        NOVA_CHECK(a1d.value.x == 0.0f && a1d.value.y == 0.0f && !a1d.held);
        const Sample btn = Process(b, ActionValueType::Button, {0.0f, 0.95f}, false, 1);
        NOVA_CHECK(btn.value.x == 0.0f && btn.value.y == 0.0f && !btn.held);
        // Button with negative scale still outputs {+1.0f, 0.0f} when active.
        b.calibration.scale = -1.0f;
        const Sample btnNeg = Process(b, ActionValueType::Button, {0.8f, 0.0f}, false, 1);
        NOVA_CHECK(btnNeg.held && btnNeg.value.x == 1.0f && btnNeg.value.y == 0.0f);
        hash = HashFloatBits(hash, ax1.value.x);
        hash = HashFloatBits(hash, axCorner.value.x);
    }

    // 2D. Hysteresis exact boundary & anti-chatter oscillation in InputRouter.
    {
        ActionDef def{1, ActionValueType::Axis1D, AggregateMode::MaxMagnitude, 0};
        InputBinding bind{1, 1, DeviceKind::Gamepad, 5};
        bind.calibration = {0.0f, 1.0f, 1.0f, 0.6f, 0.4f, Deadzone::Axial};
        ActionMap map;
        NOVA_CHECK(map.Load(alloc, {&def, 1}, {&bind, 1}));
        InputRouter router;
        NOVA_CHECK(router.Initialize(alloc, kScope, map));
        const DeviceId pad = NOVA_GET(router.Connect(DeviceKind::Gamepad, 1));

        // Direct exact threshold checks:
        NOVA_CHECK(!Process(bind, ActionValueType::Axis1D, {0.5999f, 0.0f}, false, 1).held);
        NOVA_CHECK(Process(bind, ActionValueType::Axis1D, {0.6f, 0.0f}, false, 1).held);
        NOVA_CHECK(Process(bind, ActionValueType::Axis1D, {0.4001f, 0.0f}, true, 1).held);
        NOVA_CHECK(!Process(bind, ActionValueType::Axis1D, {0.4f, 0.0f}, true, 1).held);

        // 20 oscillations strictly inside (0.4, 0.6) while unheld => 0 press edges!
        uint64_t t = 10;
        for (int i = 0; i < 20; ++i) {
            const float val = (i % 2 == 0) ? 0.59f : 0.41f;
            NOVA_CHECK(router.Collect({pad, EventKind::Axis, 5, {val, 0.0f}}, t++));
        }
        const ActionFrame* f1 = NOVA_GET(router.Step(1));
        NOVA_CHECK(!FindAction(f1, 1).held && f1->Edges().IsEmpty());

        // Cross press threshold (0.6f) => 1 Press edge.
        NOVA_CHECK(router.Collect({pad, EventKind::Axis, 5, {0.6f, 0.0f}}, t++));
        const ActionFrame* f2 = NOVA_GET(router.Step(2));
        NOVA_CHECK(FindAction(f2, 1).held && FindAction(f2, 1).justPressed && f2->Edges().Size() == 1);

        // 20 oscillations strictly inside (0.4, 0.6) while held => stays held, 0 release edges!
        for (int i = 0; i < 20; ++i) {
            const float val = (i % 2 == 0) ? 0.41f : 0.59f;
            NOVA_CHECK(router.Collect({pad, EventKind::Axis, 5, {val, 0.0f}}, t++));
        }
        const ActionFrame* f3 = NOVA_GET(router.Step(3));
        NOVA_CHECK(FindAction(f3, 1).held && f3->Edges().IsEmpty() && FindAction(f3, 1).heldTicks == 2);

        // Drop to exact release threshold (0.4f) => 1 Release edge.
        NOVA_CHECK(router.Collect({pad, EventKind::Axis, 5, {0.4f, 0.0f}}, t++));
        const ActionFrame* f4 = NOVA_GET(router.Step(4));
        NOVA_CHECK(!FindAction(f4, 1).held && FindAction(f4, 1).justReleased && f4->Edges().Size() == 1 &&
                   f4->Edges()[0].kind == EdgeKind::Release);
        hash = HashFrame(hash, *f4);
    }

    // 2E. RawQueue axis bounds rejection & extreme pointer coordinate quantization clamping.
    {
        ActionMap map = BuildRichMapping(alloc);
        InputRouter router;
        NOVA_CHECK(router.Initialize(alloc, kScope, map));
        NOVA_CHECK(router.SetSurface(MakeScreen(1)));
        const DeviceId pad = NOVA_GET(router.Connect(DeviceKind::Gamepad, 1));
        const DeviceId mouse = NOVA_GET(router.Connect(DeviceKind::Mouse, 2));

        // RawQueue rejects |axis| > 1, NaN, Inf, code==0; accepts exact +/-1.0f square corner.
        NOVA_CHECK(router.Collect({pad, EventKind::Axis, 8, {1.0001f, 0.0f}}, 3).Code() == ErrorCode::InvalidArgument);
        NOVA_CHECK(router.Collect({pad, EventKind::Axis, 8, {0.0f, -1.0001f}}, 4).Code() == ErrorCode::InvalidArgument);
        NOVA_CHECK(router.Collect({pad, EventKind::Axis, 8, {NAN, 0.0f}}, 5).Code() == ErrorCode::InvalidArgument);
        NOVA_CHECK(router.Collect({pad, EventKind::Axis, 8, {0.0f, INFINITY}}, 6).Code() == ErrorCode::InvalidArgument);
        NOVA_CHECK(router.Collect({pad, EventKind::Axis, 0, {0.5f, 0.0f}}, 7).Code() == ErrorCode::InvalidArgument);
        NOVA_CHECK(router.Collect({pad, EventKind::Axis, 8, {1.0f, -1.0f}}, 8));

        // Extreme pointer drag beyond viewport clamps safely to Q24.8 +/-2048000000 without UB.
        NOVA_CHECK(router.Collect({mouse, EventKind::Down, 1, {500.0f, 300.0f}}, 9));
        NOVA_CHECK(router.Collect({mouse, EventKind::MouseMove, 1, {1e9f, -1e9f}}, 10));
        const ActionFrame* f1 = NOVA_GET(router.Step(1));
        AssertFrameInvariants(*f1, map);
        NOVA_CHECK(FindAction(f1, kMove).x == 23170 && FindAction(f1, kMove).y == -23170);
        NOVA_CHECK(FindAction(f1, kAim).x == 2048000000 && FindAction(f1, kAim).y == -2048000000);
        hash = HashFrame(hash, *f1);
    }

    ++g_groups;
    printf("HARDEN-DEADZONE-02 ok hash=%016llx\n", static_cast<unsigned long long>(hash));
    return hash;
}

// ============================================================================
// Group 3: HARDEN-FOCUS-03
// Focus-loss release across all device/action/pointer types, unpublished staged
// press discard, buffer clearing, rebind cancellation, clock baseline reset,
// context preservation, recovery without intervening Up, and replay parity.
// ============================================================================
uint64_t TestFocusLossRelease(AllocatorContext alloc) {
    uint64_t hash = UINT64_C(0x3030303030303003);

    // 3A. Full active holds (KB button + WASD + Gamepad Axis1D/Axis2D + Mouse UI + Touch UI & Game) -> OnFocusLost.
    {
        TraceSink sink(alloc, true);
        ActionMap map = BuildRichMapping(alloc);
        InputRouter router;
        NOVA_CHECK(router.Initialize(alloc, kScope, map, InputSource::Live, 128, sink.Hooks(true)));
        NOVA_CHECK(router.SetSurface(MakeScreen(1)));

        const DeviceId kb = NOVA_GET(router.Connect(DeviceKind::Keyboard, 100));
        const DeviceId pad = NOVA_GET(router.Connect(DeviceKind::Gamepad, 110));
        const DeviceId mouse = NOVA_GET(router.Connect(DeviceKind::Mouse, 120));
        const DeviceId touch = NOVA_GET(router.Connect(DeviceKind::Touch, 130));

        NOVA_CHECK(router.Collect({kb, EventKind::Down, 32}, 200));                        // kJump (buffered=4)
        NOVA_CHECK(router.Collect({kb, EventKind::Down, 'D'}, 210));                       // kMove
        NOVA_CHECK(router.Collect({pad, EventKind::Axis, 9, {0.8f, 0.0f}}, 220));          // kThrottle
        NOVA_CHECK(router.Collect({pad, EventKind::Axis, 10, {0.85f, 0.0f}}, 230));        // kAnalogBtn
        NOVA_CHECK(router.Collect({mouse, EventKind::Down, 1, {120.0f, 40.0f}}, 240));     // UI target (777)
        NOVA_CHECK(router.Collect({touch, EventKind::Down, 1, {140.0f, 60.0f}, 11}, 250)); // Touch UI (777)
        NOVA_CHECK(router.Collect({touch, EventKind::Down, 1, {500.0f, 300.0f}, 22}, 260));// Touch Game (kAim)
        NOVA_CHECK(router.Collect({touch, EventKind::Down, 1, {560.0f, 320.0f}, 33}, 270));// Touch Game #2

        const ActionFrame* f1 = NOVA_GET(router.Step(1));
        AssertFrameInvariants(*f1, map);
        NOVA_CHECK(router.CaptureCount() == 4);
        NOVA_CHECK(FindAction(f1, kJump).held && FindAction(f1, kJump).buffered);
        NOVA_CHECK(FindAction(f1, kMove).held && FindAction(f1, kAim).held);
        NOVA_CHECK(FindAction(f1, kThrottle).held && FindAction(f1, kAnalogBtn).held);
        hash = HashFrame(hash, *f1);

        // Single OnFocusLost must release EVERYTHING and cancel all 4 pointer captures (2 UI + 2 Game).
        NOVA_CHECK(router.OnFocusLost(500));
        NOVA_CHECK(router.CaptureCount() == 0);
        NOVA_CHECK(sink.cancelCount == 4 && sink.uiCancelCount == 2 && sink.gameCancelCount == 2);

        const ActionFrame* f2 = NOVA_GET(router.Step(2));
        AssertFrameInvariants(*f2, map);
        for (size_t i = 0; i < f2->Actions().Size(); ++i) {
            const auto& s = f2->Actions()[i];
            NOVA_CHECK(!s.held && s.x == 0 && s.y == 0 && s.heldTicks == 0 && !s.buffered);
        }
        NOVA_CHECK(FindAction(f2, kJump).justReleased && FindAction(f2, kMove).justReleased &&
                   FindAction(f2, kAim).justReleased && FindAction(f2, kThrottle).justReleased &&
                   FindAction(f2, kAnalogBtn).justReleased);
        NOVA_CHECK(!router.ConsumeBuffered(kJump));
        NOVA_CHECK(f2->Edges().Size() == 5);
        for (size_t e = 0; e < f2->Edges().Size(); ++e) {
            NOVA_CHECK(f2->Edges()[e].kind == EdgeKind::Cancel);
        }
        hash = HashFrame(hash, *f2);

        // Clock baseline reset check: record timestamp at FocusLost, then simulate huge background jump AND clock drop.
        const uint64_t tsAtFocusLost = sink.raw.Data()[sink.rawCount - 1].timestampUs;
        NOVA_CHECK(router.Stats().clockResets == 0);
        // Immediate recovery without intervening Up, after 10 billion us sleep:
        NOVA_CHECK(router.Collect({kb, EventKind::Down, 32}, 10000000500ULL));
        NOVA_CHECK(router.Collect({pad, EventKind::Axis, 10, {0.85f, 0.0f}}, 10000000550ULL));
        const ActionFrame* f3 = NOVA_GET(router.Step(3));
        AssertFrameInvariants(*f3, map);
        NOVA_CHECK(FindAction(f3, kJump).justPressed && FindAction(f3, kJump).held);
        NOVA_CHECK(FindAction(f3, kAnalogBtn).justPressed && FindAction(f3, kAnalogBtn).held);
        const uint64_t tsAfterWake = sink.raw.Data()[sink.rawCount - 2].timestampUs;
        const uint64_t tsSecondAfterWake = sink.raw.Data()[sink.rawCount - 1].timestampUs;
        NOVA_CHECK(tsAfterWake == tsAtFocusLost);           // Background time NOT added.
        NOVA_CHECK(tsSecondAfterWake == tsAtFocusLost + 50);// Subsequent delta resumes normally.
        NOVA_CHECK(router.Stats().clockResets == 0);        // Baseline reset did not count as clock reset.

        // Backward host timestamp right after FocusLost also resets baseline cleanly without clockResets++.
        NOVA_CHECK(router.OnFocusLost(10000000600ULL));
        const uint64_t tsAtSecondLost = sink.raw.Data()[sink.rawCount - 1].timestampUs;
        NOVA_CHECK(router.Collect({kb, EventKind::Down, 32}, 42));
        const ActionFrame* f4 = NOVA_GET(router.Step(4));
        AssertFrameInvariants(*f4, map);
        NOVA_CHECK(sink.raw.Data()[sink.rawCount - 1].timestampUs == tsAtSecondLost);
        NOVA_CHECK(router.Stats().clockResets == 0);
        hash = HashFrame(hash, *f4);

        // Back-to-back idempotent OnFocusLost when nothing is held emits 0 edges.
        NOVA_CHECK(router.OnFocusLost(50));
        NOVA_CHECK(router.Step(5));
        NOVA_CHECK(router.OnFocusLost(60));
        const ActionFrame* f6 = NOVA_GET(router.Step(6));
        NOVA_CHECK(f6->Edges().IsEmpty() && !FindAction(f6, kJump).justReleased);
        hash = HashFrame(hash, *f6);
    }

    // 3B. Unpublished same-tick staged press discarded by OnFocusLost + same-tick Release->FocusLost no double edge.
    {
        ActionMap map = BuildRichMapping(alloc);
        InputRouter router;
        NOVA_CHECK(router.Initialize(alloc, kScope, map));
        const DeviceId kb = NOVA_GET(router.Connect(DeviceKind::Keyboard, 1));

        // Staged Down in tick 1 (never published) then OnFocusLost before Step(1) => 0 edges!
        NOVA_CHECK(router.Collect({kb, EventKind::Down, 32}, 2));
        NOVA_CHECK(router.Pump());
        NOVA_CHECK(router.OnFocusLost(3));
        const ActionFrame* f1 = NOVA_GET(router.Step(1));
        AssertFrameInvariants(*f1, map);
        NOVA_CHECK(f1->Edges().IsEmpty() && !FindAction(f1, kJump).held && !FindAction(f1, kJump).justPressed &&
                   !FindAction(f1, kJump).justReleased && !FindAction(f1, kJump).buffered);

        // Publish hold on tick 2, then in tick 3 send Up followed by OnFocusLost => single Cancel edge, no double release.
        NOVA_CHECK(router.Collect({kb, EventKind::Down, 32}, 4));
        NOVA_CHECK(FindAction(NOVA_GET(router.Step(2)), kJump).held);
        NOVA_CHECK(router.Collect({kb, EventKind::Up, 32}, 5));
        NOVA_CHECK(router.OnFocusLost(6));
        const ActionFrame* f3 = NOVA_GET(router.Step(3));
        AssertFrameInvariants(*f3, map);
        NOVA_CHECK(f3->Edges().Size() == 1 && f3->Edges()[0].kind == EdgeKind::Cancel &&
                   FindAction(f3, kJump).justReleased && !FindAction(f3, kJump).buffered);
        hash = HashFrame(hash, *f3);

        // Buffer from earlier tick cleared by OnFocusLost even when key is already released.
        NOVA_CHECK(router.Collect({kb, EventKind::Down, 32}, 7));
        NOVA_CHECK(router.Collect({kb, EventKind::Up, 32}, 8));
        const ActionFrame* f4 = NOVA_GET(router.Step(4));
        NOVA_CHECK(!FindAction(f4, kJump).held && FindAction(f4, kJump).buffered);
        NOVA_CHECK(router.OnFocusLost(9));
        const ActionFrame* f5 = NOVA_GET(router.Step(5));
        NOVA_CHECK(!FindAction(f5, kJump).buffered && !router.ConsumeBuffered(kJump) && f5->Edges().IsEmpty());
        hash = HashFrame(hash, *f5);
    }

    // 3C. Rebind cancellation in BOTH WaitingDown and WaitingUp + context preserved across FocusLost.
    {
        ActionMap map = BuildRichMapping(alloc);
        InputRouter router;
        NOVA_CHECK(router.Initialize(alloc, kScope, map));
        const DeviceId kb = NOVA_GET(router.Connect(DeviceKind::Keyboard, 1));

        NOVA_CHECK(router.BeginRebind(101));
        NOVA_CHECK(router.Rebinding() == RebindState::WaitingDown);
        NOVA_CHECK(router.OnFocusLost(2));
        NOVA_CHECK(router.Rebinding() == RebindState::Canceled && router.BindingCode(101) == 32);

        NOVA_CHECK(router.BeginRebind(101));
        NOVA_CHECK(router.Collect({kb, EventKind::Down, 'F'}, 3));
        NOVA_CHECK(router.Rebinding() == RebindState::WaitingUp);
        NOVA_CHECK(router.OnFocusLost(4));
        NOVA_CHECK(router.Rebinding() == RebindState::Canceled && router.BindingCode(101) == 32);
        NOVA_CHECK(router.Step(1));

        // Context remains active after FocusLost; after PopContext, fresh Down works immediately.
        auto modal = NOVA_GET(router.PushContext({20, ContextBlockMode::ConsumeMatched, {&kJump, 1}}));
        NOVA_CHECK(router.Collect({kb, EventKind::Down, 32}, 5)); // Latched under modal.
        NOVA_CHECK(router.OnFocusLost(6));                        // Clears latch, keeps modal active!
        NOVA_CHECK(modal.Active());
        NOVA_CHECK(router.Collect({kb, EventKind::Down, 32}, 7)); // Still blocked by modal!
        NOVA_CHECK(!FindAction(NOVA_GET(router.Step(2)), kJump).held);
        NOVA_CHECK(router.OnFocusLost(8));
        router.PopContext(modal);
        NOVA_CHECK(router.Collect({kb, EventKind::Down, 32}, 9)); // Immediately works post-focus + post-pop.
        const ActionFrame* f3 = NOVA_GET(router.Step(3));
        NOVA_CHECK(FindAction(f3, kJump).justPressed && FindAction(f3, kJump).held);
        hash = HashFrame(hash, *f3);

        // Sanitization: Collect with EventKind::FocusLost and bogus stale device/code still succeeds.
        HostEvent bogus{};
        bogus.device = {999u, 777u};
        bogus.kind = EventKind::FocusLost;
        bogus.code = 12345u;
        bogus.value = {NAN, INFINITY};
        NOVA_CHECK(router.Collect(bogus, 10));
        const ActionFrame* f4 = NOVA_GET(router.Step(4));
        NOVA_CHECK(!FindAction(f4, kJump).held && FindAction(f4, kJump).justReleased);
        hash = HashFrame(hash, *f4);
    }

    // 3D. Multi-device Disconnect vs OnFocusLost, plus device-level Cancel(code=0) without disconnecting.
    {
        ActionMap map = BuildRichMapping(alloc);
        InputRouter router;
        NOVA_CHECK(router.Initialize(alloc, kScope, map));
        const DeviceId kb = NOVA_GET(router.Connect(DeviceKind::Keyboard, 1));
        const DeviceId pad = NOVA_GET(router.Connect(DeviceKind::Gamepad, 2));

        NOVA_CHECK(router.Collect({kb, EventKind::Down, 32}, 3));
        NOVA_CHECK(router.Collect({pad, EventKind::Down, 4}, 4));
        NOVA_CHECK(FindAction(NOVA_GET(router.Step(1)), kJump).held);

        // Device-level Cancel(code=0) on gamepad cancels pad control only; keyboard still holds Jump, pad stays connected!
        NOVA_CHECK(router.Collect({pad, EventKind::Cancel, 0}, 5));
        const ActionFrame* f2 = NOVA_GET(router.Step(2));
        NOVA_CHECK(FindAction(f2, kJump).held && f2->Edges().IsEmpty());
        NOVA_CHECK(router.PadSlot(pad)); // Still connected!

        // Re-press pad, release keyboard, then Disconnect pad => Jump canceled.
        NOVA_CHECK(router.Collect({pad, EventKind::Down, 4}, 6));
        NOVA_CHECK(router.Collect({kb, EventKind::Up, 32}, 7));
        NOVA_CHECK(FindAction(NOVA_GET(router.Step(3)), kJump).held);
        NOVA_CHECK(router.Collect({pad, EventKind::Disconnect}, 8));
        const ActionFrame* f4 = NOVA_GET(router.Step(4));
        NOVA_CHECK(!FindAction(f4, kJump).held && FindAction(f4, kJump).justReleased &&
                   f4->Edges()[0].kind == EdgeKind::Cancel);
        hash = HashFrame(hash, *f4);
    }

    ++g_groups;
    printf("HARDEN-FOCUS-03 ok hash=%016llx\n", static_cast<unsigned long long>(hash));
    return hash;
}

// ============================================================================
// Group 4: HARDEN-CTX-04
// Context stack priority (INT32_MIN..INT32_MAX), equal-priority LIFO tie-break,
// middle pop, exact 16-slot capacity, 64-action MSB bitmask, modal vs scoped
// pointer cancel, malformed PushContext, digital/composite/analog release latch,
// and ContextToken RAII / move / cross-router / outliving safety.
// ============================================================================
uint64_t TestContextStackAndLatch(AllocatorContext alloc) {
    uint64_t hash = UINT64_C(0x4040404040404004);

    // 4A. Priority extremes, equal-priority LIFO tie-break, and middle-pop unwinding.
    {
        ActionMap map = BuildRichMapping(alloc);
        InputRouter router;
        NOVA_CHECK(router.Initialize(alloc, kScope, map));
        const DeviceId kb = NOVA_GET(router.Connect(DeviceKind::Keyboard, 1));

        auto cMin = NOVA_GET(router.PushContext({INT32_MIN, ContextBlockMode::BlockLower, {&kJump, 1}}));
        auto cMax = NOVA_GET(router.PushContext({INT32_MAX, ContextBlockMode::PassThrough, {&kJump, 1}}));
        // INT32_MAX PassThrough overrides INT32_MIN BlockLower.
        NOVA_CHECK(router.Collect({kb, EventKind::Down, 32}, 2));
        NOVA_CHECK(FindAction(NOVA_GET(router.Step(1)), kJump).held);
        NOVA_CHECK(router.Collect({kb, EventKind::Up, 32}, 3));
        NOVA_CHECK(router.Step(2));
        router.PopContext(cMax);

        // Now INT32_MIN BlockLower blocks kJump!
        NOVA_CHECK(router.Collect({kb, EventKind::Down, 32}, 4));
        NOVA_CHECK(!FindAction(NOVA_GET(router.Step(3)), kJump).held);
        NOVA_CHECK(router.Collect({kb, EventKind::Up, 32}, 5));
        NOVA_CHECK(router.Step(4));
        router.PopContext(cMin);

        // Equal priority (10): Push A(Block) -> B(Pass) -> C(Consume) -> middle-pop B -> pop C -> falls to A(Block)!
        auto pA = NOVA_GET(router.PushContext({10, ContextBlockMode::BlockLower, {&kJump, 1}}));
        auto pB = NOVA_GET(router.PushContext({10, ContextBlockMode::PassThrough, {&kJump, 1}}));
        // B wins over A (equal priority, newer token id).
        NOVA_CHECK(router.Collect({kb, EventKind::Down, 32}, 6));
        NOVA_CHECK(FindAction(NOVA_GET(router.Step(5)), kJump).held);

        auto pC = NOVA_GET(router.PushContext({10, ContextBlockMode::ConsumeMatched, {&kJump, 1}}));
        // C wins over B => kJump canceled & latched.
        const ActionFrame* f6 = NOVA_GET(router.Step(6));
        NOVA_CHECK(!FindAction(f6, kJump).held && FindAction(f6, kJump).justReleased);
        NOVA_CHECK(router.Collect({kb, EventKind::Up, 32}, 7));
        NOVA_CHECK(router.Step(7));

        // Middle-pop B while A and C stay active; then pop C -> A must take effect immediately!
        router.PopContext(pB);
        router.PopContext(pC);
        NOVA_CHECK(router.Collect({kb, EventKind::Down, 32}, 8));
        NOVA_CHECK(!FindAction(NOVA_GET(router.Step(8)), kJump).held);
        NOVA_CHECK(router.Collect({kb, EventKind::Up, 32}, 9));
        NOVA_CHECK(router.Step(9));
        router.PopContext(pA);

        // Empty PassThrough is a no-op marker and NEVER overrides a lower BlockLower.
        auto lowerBlock = NOVA_GET(router.PushContext({1, ContextBlockMode::BlockLower, {}}));
        auto emptyPass = NOVA_GET(router.PushContext({999, ContextBlockMode::PassThrough, {}}));
        NOVA_CHECK(router.Collect({kb, EventKind::Down, 32}, 10));
        const ActionFrame* f10 = NOVA_GET(router.Step(10));
        NOVA_CHECK(!FindAction(f10, kJump).held);
        hash = HashFrame(hash, *f10);
    }

    // 4B. Exact 16-context capacity ceiling + slot reuse across 100 push/pop churn cycles.
    {
        ActionMap map = BuildRichMapping(alloc);
        InputRouter router;
        NOVA_CHECK(router.Initialize(alloc, kScope, map));
        ContextToken slots[16];
        for (int i = 0; i < 16; ++i) {
            slots[i] = NOVA_GET(router.PushContext({i, ContextBlockMode::PassThrough, {&kBack, 1}}));
            NOVA_CHECK(slots[i].Active());
        }
        // 17th push MUST fail OutOfCapacity.
        NOVA_CHECK(router.PushContext({99, ContextBlockMode::BlockLower, {}}).Code() == ErrorCode::OutOfCapacity);
        // Pop slot 7, verify immediate reuse.
        router.PopContext(slots[7]);
        NOVA_CHECK(!slots[7].Active());
        slots[7] = NOVA_GET(router.PushContext({77, ContextBlockMode::ConsumeMatched, {&kJump, 1}}));
        NOVA_CHECK(slots[7].Active());
        NOVA_CHECK(router.PushContext({100, ContextBlockMode::BlockLower, {}}).Code() == ErrorCode::OutOfCapacity);
        for (int i = 0; i < 16; ++i) {
            slots[i].Reset();
        }
        for (int c = 0; c < 100; ++c) {
            auto t = NOVA_GET(router.PushContext({c, ContextBlockMode::BlockLower, {&kJump, 1}}));
            NOVA_CHECK(t.Active());
            router.PopContext(t);
            NOVA_CHECK(!t.Active());
        }
    }

    // 4C. 64-action MSB bitmask (index 0, 31, 32, 63) guardrail: no 32-bit shift UB or aliasing.
    {
        ActionDef defs[kMaxActions]{};
        InputBinding binds[kMaxActions]{};
        for (uint32_t i = 0; i < kMaxActions; ++i) {
            defs[i] = {i + 1u, ActionValueType::Button, AggregateMode::MaxMagnitude, 0};
            binds[i] = {i + 1u, i + 1u, DeviceKind::Keyboard, i + 100u};
        }
        ActionMap map64;
        NOVA_CHECK(map64.Load(alloc, {defs, kMaxActions}, {binds, kMaxActions}));
        InputRouter router;
        NOVA_CHECK(router.Initialize(alloc, kScope, map64));
        const DeviceId kb = NOVA_GET(router.Connect(DeviceKind::Keyboard, 1));

        // Block action #1 (idx 0) and action #64 (idx 63); leave #32 (idx 31) and #33 (idx 32) unblocked.
        const ActionId blockedIds[2] = {1u, 64u};
        auto guard = NOVA_GET(router.PushContext({10, ContextBlockMode::ConsumeMatched, {blockedIds, 2}}));
        NOVA_CHECK(router.Collect({kb, EventKind::Down, 100u}, 2)); // action 1 (idx 0)
        NOVA_CHECK(router.Collect({kb, EventKind::Down, 131u}, 3)); // action 32 (idx 31)
        NOVA_CHECK(router.Collect({kb, EventKind::Down, 132u}, 4)); // action 33 (idx 32)
        NOVA_CHECK(router.Collect({kb, EventKind::Down, 163u}, 5)); // action 64 (idx 63)
        const ActionFrame* f1 = NOVA_GET(router.Step(1));
        AssertFrameInvariants(*f1, map64);
        NOVA_CHECK(!FindAction(f1, 1u).held && !FindAction(f1, 64u).held);
        NOVA_CHECK(FindAction(f1, 32u).held && FindAction(f1, 33u).held);
        hash = HashFrame(hash, *f1);

        // Global BlockLower + PassThrough whitelist ONLY action #64 (idx 63).
        const ActionId allow64 = 64u;
        auto modal = NOVA_GET(router.PushContext({20, ContextBlockMode::BlockLower, {}}));
        auto pass64 = NOVA_GET(router.PushContext({30, ContextBlockMode::PassThrough, {&allow64, 1}}));
        NOVA_CHECK(router.Collect({kb, EventKind::Up, 163u}, 6));
        NOVA_CHECK(router.Collect({kb, EventKind::Down, 163u}, 7));
        const ActionFrame* f2 = NOVA_GET(router.Step(2));
        AssertFrameInvariants(*f2, map64);
        NOVA_CHECK(FindAction(f2, 64u).held && !FindAction(f2, 32u).held && !FindAction(f2, 33u).held);
        hash = HashFrame(hash, *f2);
    }

    // 4D. Scoped BlockLower vs Global Modal pointer cancellation + malformed PushContext rejection.
    {
        TraceSink sink;
        ActionMap map = BuildRichMapping(alloc);
        InputRouter router;
        NOVA_CHECK(router.Initialize(alloc, kScope, map, InputSource::Live, 64, sink.Hooks()));
        NOVA_CHECK(router.SetSurface(MakeScreen(1)));
        const DeviceId touch = NOVA_GET(router.Connect(DeviceKind::Touch, 1));

        // 1 UI capture + 1 Game capture.
        NOVA_CHECK(router.Collect({touch, EventKind::Down, 1, {120.0f, 40.0f}, 1}, 2));
        NOVA_CHECK(router.Collect({touch, EventKind::Down, 1, {500.0f, 300.0f}, 2}, 3));
        NOVA_CHECK(router.Pump() && router.CaptureCount() == 2);

        // Non-empty BlockLower({kAim}) cancels ONLY the game capture, preserving UI capture!
        auto scopedBlock = NOVA_GET(router.PushContext({10, ContextBlockMode::BlockLower, {&kAim, 1}}));
        NOVA_CHECK(router.CaptureCount() == 1 && sink.gameCancelCount == 1 && sink.uiCancelCount == 0);

        // Empty BlockLower({}) is a global modal and cancels the remaining UI capture too!
        auto globalModal = NOVA_GET(router.PushContext({20, ContextBlockMode::BlockLower, {}}));
        NOVA_CHECK(router.CaptureCount() == 0 && sink.uiCancelCount == 1);

        // Malformed PushContext inputs:
        NOVA_CHECK(router.PushContext({1, ContextBlockMode::ConsumeMatched, {}}).Code() == ErrorCode::InvalidArgument);
        // Foundation Span ARR-01 normalizes {nullptr, N} to size 0, so ConsumeMatched rejects it cleanly.
        const Span<const ActionId> nullSpan(nullptr, 1);
        NOVA_CHECK(nullSpan.Size() == 0 && nullSpan.Data() == nullptr);
        NOVA_CHECK(router.PushContext({1, ContextBlockMode::ConsumeMatched, nullSpan}).Code() ==
                   ErrorCode::InvalidArgument);
        const ActionId validArr[2] = {kJump, kJump};
        NOVA_CHECK(router.PushContext({1, ContextBlockMode::ConsumeMatched, {validArr, kMaxActions + 1}}).Code() ==
                   ErrorCode::InvalidArgument);
        NOVA_CHECK(router.PushContext({1, static_cast<ContextBlockMode>(3), {&kJump, 1}}).Code() ==
                   ErrorCode::InvalidArgument);
        const ActionId withUnknown[2] = {kJump, 9999u};
        const auto notFound = router.PushContext({1, ContextBlockMode::ConsumeMatched, {withUnknown, 2}});
        NOVA_CHECK(notFound.Code() == ErrorCode::NotFound && notFound.GetError().position == 2);
        // Duplicate action IDs in list accepted idempotently.
        auto dupOk = NOVA_GET(router.PushContext({1, ContextBlockMode::ConsumeMatched, {validArr, 2}}));
        NOVA_CHECK(dupOk.Active());
    }

    // 4E. Deep Release Latch: composite 2D per-bit partial latch + analog Axis2D latch + analog Button latch.
    {
        ActionMap map = BuildRichMapping(alloc);
        InputRouter router;
        NOVA_CHECK(router.Initialize(alloc, kScope, map));
        const DeviceId kb = NOVA_GET(router.Connect(DeviceKind::Keyboard, 1));
        const DeviceId pad = NOVA_GET(router.Connect(DeviceKind::Gamepad, 2));

        // Hold W+D (composite 2D), Gamepad stick at {0.85, 0} (inner=0.2), Gamepad trigger at 0.85 (inner=0.2, rel=0.4, press=0.6).
        NOVA_CHECK(router.Collect({kb, EventKind::Down, 'W'}, 3));
        NOVA_CHECK(router.Collect({kb, EventKind::Down, 'D'}, 4));
        NOVA_CHECK(router.Collect({pad, EventKind::Axis, 10, {0.85f, 0.0f}}, 5));
        const ActionFrame* f1 = NOVA_GET(router.Step(1));
        NOVA_CHECK(FindAction(f1, kMove).x == 23170 && FindAction(f1, kMove).y == -23170);
        NOVA_CHECK(FindAction(f1, kAnalogBtn).held);

        // Push modal -> cancels all and latches W, D, and analog trigger.
        auto modal = NOVA_GET(router.PushContext({50, ContextBlockMode::BlockLower, {}}));
        // Also press & release kBack while blocked -> must NOT stay latched after pop!
        NOVA_CHECK(router.Collect({kb, EventKind::Down, 27}, 6));
        NOVA_CHECK(router.Collect({kb, EventKind::Up, 27}, 7));
        const ActionFrame* f2 = NOVA_GET(router.Step(2));
        NOVA_CHECK(!FindAction(f2, kMove).held && !FindAction(f2, kAnalogBtn).held && !FindAction(f2, kBack).held);
        router.PopContext(modal);

        // 1) kBack was pressed+released while blocked -> fresh Down fires immediately!
        NOVA_CHECK(router.Collect({kb, EventKind::Down, 27}, 8));
        // 2) Composite 2D partial unlatch: release ONLY 'W' and re-press 'W' while 'D' stays physically held (latched).
        NOVA_CHECK(router.Collect({kb, EventKind::Up, 'W'}, 9));
        NOVA_CHECK(router.Collect({kb, EventKind::Down, 'W'}, 10));
        // 3) Analog Button at 0.35 (below release=0.4, ABOVE inner=0.2) MUST stay latched!
        NOVA_CHECK(router.Collect({pad, EventKind::Axis, 10, {0.35f, 0.0f}}, 11));
        NOVA_CHECK(router.Collect({pad, EventKind::Axis, 10, {0.85f, 0.0f}}, 12));
        const ActionFrame* f3 = NOVA_GET(router.Step(3));
        AssertFrameInvariants(*f3, map);
        NOVA_CHECK(FindAction(f3, kBack).justPressed);
        NOVA_CHECK(FindAction(f3, kMove).x == 0 && FindAction(f3, kMove).y == -32767); // Pure North; D still latched!
        NOVA_CHECK(!FindAction(f3, kAnalogBtn).held);                                  // Still latched!
        hash = HashFrame(hash, *f3);

        // Unlatch D (Up then Down) => diagonal restored; drop analog trigger <= inner (0.2) then >= 0.6 => fires!
        NOVA_CHECK(router.Collect({kb, EventKind::Up, 'D'}, 13));
        NOVA_CHECK(router.Collect({kb, EventKind::Down, 'D'}, 14));
        NOVA_CHECK(router.Collect({pad, EventKind::Axis, 10, {0.2f, 0.0f}}, 15)); // Clears analogLatch!
        NOVA_CHECK(router.Collect({pad, EventKind::Axis, 10, {0.75f, 0.0f}}, 16));
        const ActionFrame* f4 = NOVA_GET(router.Step(4));
        AssertFrameInvariants(*f4, map);
        NOVA_CHECK(FindAction(f4, kMove).x == 23170 && FindAction(f4, kMove).y == -23170);
        NOVA_CHECK(FindAction(f4, kAnalogBtn).justPressed && FindAction(f4, kAnalogBtn).held);
        hash = HashFrame(hash, *f4);

        // Analog Axis2D radial release latch check.
        NOVA_CHECK(router.Collect({kb, EventKind::Up, 'W'}, 17));
        NOVA_CHECK(router.Collect({kb, EventKind::Up, 'D'}, 18));
        NOVA_CHECK(router.Collect({pad, EventKind::Axis, 8, {0.9f, 0.0f}}, 19));
        NOVA_CHECK(FindAction(NOVA_GET(router.Step(5)), kMove).held);
        auto blockMove = NOVA_GET(router.PushContext({10, ContextBlockMode::ConsumeMatched, {&kMove, 1}}));
        NOVA_CHECK(!FindAction(NOVA_GET(router.Step(6)), kMove).held);
        router.PopContext(blockMove);
        // Outside inner (0.2) stays latched:
        NOVA_CHECK(router.Collect({pad, EventKind::Axis, 8, {0.8f, 0.0f}}, 20));
        NOVA_CHECK(!FindAction(NOVA_GET(router.Step(7)), kMove).held && FindAction(NOVA_GET(router.Step(8)), kMove).x == 0);
        // Inside inner (0.15) clears analogLatch, then {0.9, 0} activates:
        NOVA_CHECK(router.Collect({pad, EventKind::Axis, 8, {0.15f, 0.0f}}, 21));
        NOVA_CHECK(router.Collect({pad, EventKind::Axis, 8, {0.9f, 0.0f}}, 22));
        const ActionFrame* f9 = NOVA_GET(router.Step(9));
        NOVA_CHECK(FindAction(f9, kMove).justPressed && FindAction(f9, kMove).x == 32767);
        hash = HashFrame(hash, *f9);
    }

    // 4F. ContextToken RAII: move-construct, move-assign (pops old), self-move, cross-router PopContext no-op, outlive router.
    {
        ActionMap map = BuildRichMapping(alloc);
        ContextToken outlived;
        {
            InputRouter rA;
            InputRouter rB;
            NOVA_CHECK(rA.Initialize(alloc, kScope, map));
            NOVA_CHECK(rB.Initialize(alloc, {11, 30, 2}, map));
            const DeviceId kbA = NOVA_GET(rA.Connect(DeviceKind::Keyboard, 1));

            auto t1 = NOVA_GET(rA.PushContext({10, ContextBlockMode::ConsumeMatched, {&kJump, 1}}));
            ContextToken t2(std::move(t1));
            NOVA_CHECK(!t1.Active() && t2.Active());

            // Cross-router PopContext must be a complete no-op!
            rB.PopContext(t2);
            NOVA_CHECK(t2.Active());
            NOVA_CHECK(rA.Collect({kbA, EventKind::Down, 32}, 2));
            NOVA_CHECK(!FindAction(NOVA_GET(rA.Step(1)), kJump).held);
            NOVA_CHECK(rA.Collect({kbA, EventKind::Up, 32}, 3));
            NOVA_CHECK(rA.Step(2));

            // Move-assignment pops previous context (kJump) and transfers new context (kBack).
            auto tBack = NOVA_GET(rA.PushContext({10, ContextBlockMode::ConsumeMatched, {&kBack, 1}}));
            t2 = std::move(tBack);
            NOVA_CHECK(!tBack.Active() && t2.Active());
            // kJump is now UNBLOCKED while kBack is BLOCKED!
            NOVA_CHECK(rA.Collect({kbA, EventKind::Down, 32}, 4));
            NOVA_CHECK(rA.Collect({kbA, EventKind::Down, 27}, 5));
            const ActionFrame* f3 = NOVA_GET(rA.Step(3));
            NOVA_CHECK(FindAction(f3, kJump).held && !FindAction(f3, kBack).held);
            hash = HashFrame(hash, *f3);

            // Self-move assignment via pointer indirection (avoid -Wself-move) stays active and valid.
            ContextToken* alias = &t2;
            t2 = std::move(*alias);
            NOVA_CHECK(t2.Active());

            outlived = std::move(t2);
        }
        NOVA_CHECK(!outlived.Active());
        outlived.Reset();
    }

    ++g_groups;
    printf("HARDEN-CTX-04 ok hash=%016llx\n", static_cast<unsigned long long>(hash));
    return hash;
}

// ============================================================================
// Group 5: HARDEN-MALFORMED-05
// Exhaustive malformed API inputs, capacity ceilings (16 devices, 4 gamepads,
// 64 actions, 256 bindings, 32 captures, cap-1 ring), deterministic OOM
// rollback with 0 leaks, and strict zero hot-path allocation verification.
// ============================================================================
uint64_t TestMalformedCapacitiesAndOom(HeapAllocator& heap) {
    const AllocatorContext alloc = heap.Context();
    uint64_t hash = UINT64_C(0x5050505050505005);

    // 5A. RawQueue & InputRouter malformed initialization and event matrix.
    {
        RawQueue q;
        const AllocatorContext nullAlloc{};
        NOVA_CHECK(q.Initialize(nullAlloc, 16).Code() == ErrorCode::InvalidArgument);
        NOVA_CHECK(q.Initialize(alloc, 0).Code() == ErrorCode::InvalidArgument);
        NOVA_CHECK(q.Initialize(alloc, 65537).Code() == ErrorCode::InvalidArgument);
        // Capacity 1 ring: 1 event fits, 2nd overflows -> Resync, recovers cleanly.
        NOVA_CHECK(q.Initialize(alloc, 1));
        NOVA_CHECK(q.Initialize(alloc, 1).Code() == ErrorCode::InvalidArgument); // Double init rejected.
        const DeviceId kb = NOVA_GET(q.Connect(DeviceKind::Keyboard, 1, {}));
        NOVA_CHECK(q.Count() == 1);
        NOVA_CHECK(q.Push({kb, EventKind::Down, 32}, 2, {}).Code() == ErrorCode::OutOfCapacity);
        RawEvent ev{};
        NOVA_CHECK(q.Pop(ev) && ev.event.kind == EventKind::Resync);
        NOVA_CHECK(q.Stats().overflows == 1 && q.Stats().resyncs == 1 && q.Stats().dropped == 2);

        // Reserved/malformed HostEvents:
        NOVA_CHECK(q.Push({kb, EventKind::Connect, 1}, 3, {}).Code() == ErrorCode::InvalidArgument);
        NOVA_CHECK(q.Push({kb, EventKind::Resync, 1}, 4, {}).Code() == ErrorCode::InvalidArgument);
        NOVA_CHECK(q.Push({kb, static_cast<EventKind>(99), 1}, 5, {}).Code() == ErrorCode::InvalidArgument);
        NOVA_CHECK(q.Push({kb, EventKind::Down, 0}, 6, {}).Code() == ErrorCode::InvalidArgument);
        NOVA_CHECK(q.Push({kb, EventKind::Up, 0}, 7, {}).Code() == ErrorCode::InvalidArgument);
        NOVA_CHECK(q.Push({kb, EventKind::Up, 32, {}, 0, true}, 8, {}).Code() == ErrorCode::InvalidArgument);
        NOVA_CHECK(q.Push({kb, EventKind::MouseMove, 1}, 9, {}).Code() == ErrorCode::InvalidArgument);
        NOVA_CHECK(q.Push({kb, EventKind::TouchMove, 1}, 10, {}).Code() == ErrorCode::InvalidArgument);

        const DeviceId pad = NOVA_GET(q.Connect(DeviceKind::Gamepad, 11, {}));
        NOVA_CHECK(q.Pop(ev));
        NOVA_CHECK(q.Push({pad, EventKind::Down, 4, {}, 0, true}, 12, {}).Code() == ErrorCode::InvalidArgument);

        // Uninitialized router & bad Initialize arguments.
        ActionMap map = BuildRichMapping(alloc);
        InputRouter uninit;
        NOVA_CHECK(!uninit.Step(1) && !uninit.Pump() && !uninit.Connect(DeviceKind::Keyboard, 1) &&
                   !uninit.ConsumeBuffered(kJump) && uninit.Rebinding() == RebindState::Idle &&
                   uninit.BindingCode(101) == 0 && uninit.CaptureCount() == 0 && uninit.Tick() == 0);
        NOVA_CHECK(uninit.Initialize(nullAlloc, kScope, map).Code() == ErrorCode::InvalidArgument);
        NOVA_CHECK(uninit.Initialize(alloc, {0, 1, 0}, map).Code() == ErrorCode::InvalidArgument);
        NOVA_CHECK(uninit.Initialize(alloc, {1, 0, 0}, map).Code() == ErrorCode::InvalidArgument);
        NOVA_CHECK(uninit.Initialize(alloc, kScope, map, static_cast<InputSource>(3)).Code() ==
                   ErrorCode::InvalidArgument);
        NOVA_CHECK(uninit.Initialize(alloc, kScope, map));
        NOVA_CHECK(uninit.Initialize(alloc, kScope, map).Code() == ErrorCode::InvalidArgument); // Double init.

        // Uncommitted ScreenAdapter & minimized ScreenAdapter.
        camera::ScreenAdapter uncommitted;
        NOVA_CHECK(uninit.SetSurface(uncommitted).Code() == ErrorCode::InvalidState);
        // Minimized surface (0x0 logical size) safely ignores pointer input without crashing.
        camera::ScreenAdapter minimized;
        camera::ScreenAdapterConfig cfg{};
        cfg.designWidth = 400.0f;
        cfg.designHeight = 300.0f;
        NOVA_CHECK(minimized.Configure(cfg));
        camera::SurfaceMetrics zm{};
        zm.logicalWidth = 0;
        zm.logicalHeight = 0;
        zm.rawDpr = 1.0f;
        zm.revision = 5;
        NOVA_CHECK(minimized.CommitMetrics(zm));
        NOVA_CHECK(uninit.SetSurface(minimized));
        const DeviceId m = NOVA_GET(uninit.Connect(DeviceKind::Mouse, 1));
        NOVA_CHECK(uninit.Collect({m, EventKind::Down, 1, {100.0f, 100.0f}}, 2));
        NOVA_CHECK(uninit.Pump() && uninit.CaptureCount() == 0);

        // Bad BeginRebind calls & Escape cancel during both WaitingDown and WaitingUp.
        NOVA_CHECK(uninit.BeginRebind(999999).Code() == ErrorCode::InvalidArgument);
        NOVA_CHECK(uninit.BeginRebind(101, 27, 0).Code() == ErrorCode::InvalidArgument);
        const DeviceId k = NOVA_GET(uninit.Connect(DeviceKind::Keyboard, 3));
        NOVA_CHECK(uninit.BeginRebind(101, 27, 10));
        NOVA_CHECK(uninit.BeginRebind(101, 27, 10).Code() == ErrorCode::InvalidState);
        NOVA_CHECK(uninit.Collect({k, EventKind::Down, 27}, 4)); // Escape during WaitingDown
        NOVA_CHECK(uninit.Rebinding() == RebindState::Canceled);
        NOVA_CHECK(uninit.BeginRebind(101, 27, 10));
        NOVA_CHECK(uninit.Collect({k, EventKind::Down, 'B'}, 5));
        NOVA_CHECK(uninit.Rebinding() == RebindState::WaitingUp);
        NOVA_CHECK(uninit.Collect({k, EventKind::Down, 27}, 6)); // Escape during WaitingUp
        NOVA_CHECK(uninit.Rebinding() == RebindState::Canceled && uninit.BindingCode(101) == 32);

        // Non-consecutive steps: 0, 2 before 1, duplicate 1.
        NOVA_CHECK(uninit.Step(0).Code() == ErrorCode::InvalidArgument);
        NOVA_CHECK(uninit.Step(2).Code() == ErrorCode::InvalidArgument);
        NOVA_CHECK(uninit.Step(1));
        NOVA_CHECK(uninit.Step(1).Code() == ErrorCode::InvalidArgument);
    }

    // 5B. ActionMap malformed & exact 64-action / 256-binding ceiling.
    {
        ActionMap map;
        ActionDef d{1};
        InputBinding b{1, 1, DeviceKind::Keyboard, 32};
        NOVA_CHECK(map.Load(AllocatorContext{}, {&d, 1}, {&b, 1}).Code() == ErrorCode::InvalidArgument);
        NOVA_CHECK(map.Load(alloc, {}, {&b, 1}).Code() == ErrorCode::InvalidArgument);
        NOVA_CHECK(map.Load(alloc, {&d, 1}, {}).Code() == ErrorCode::InvalidArgument);
        ActionDef badId{0};
        NOVA_CHECK(map.Load(alloc, {&badId, 1}, {&b, 1}).Code() == ErrorCode::InvalidArgument);
        ActionDef badPtrAgg{1, ActionValueType::Pointer, AggregateMode::MaxMagnitude};
        InputBinding mouseB{1, 1, DeviceKind::Mouse, 1};
        NOVA_CHECK(map.Load(alloc, {&badPtrAgg, 1}, {&mouseB, 1}).Code() == ErrorCode::InvalidArgument);
        ActionDef ptrDef{1, ActionValueType::Pointer, AggregateMode::LastChanged};
        NOVA_CHECK(map.Load(alloc, {&ptrDef, 1}, {&b, 1}).Code() == ErrorCode::InvalidArgument); // KB on Pointer
        InputBinding badPadOnKb{1, 1, DeviceKind::Keyboard, 32, 0, 0, 0, 0};
        NOVA_CHECK(map.Load(alloc, {&d, 1}, {&badPadOnKb, 1}).Code() == ErrorCode::InvalidArgument);
        InputBinding badPadSlot{1, 1, DeviceKind::Gamepad, 32, 0, 0, 0, 4};
        NOVA_CHECK(map.Load(alloc, {&d, 1}, {&badPadSlot, 1}).Code() == ErrorCode::InvalidArgument);

        // Exact ceiling: 64 actions + 256 bindings succeeds; 65 actions or 257 bindings fails OutOfCapacity!
        ActionDef maxActions[kMaxActions + 1]{};
        InputBinding maxBindings[kMaxBindings + 1]{};
        for (uint32_t i = 0; i <= kMaxActions; ++i) {
            maxActions[i] = {i + 1u, ActionValueType::Button, AggregateMode::MaxMagnitude, 0};
        }
        for (uint32_t i = 0; i <= kMaxBindings; ++i) {
            const uint32_t actionIdx = i % kMaxActions;
            maxBindings[i] = {i + 1u, actionIdx + 1u, DeviceKind::Keyboard, i + 1000u};
        }
        NOVA_CHECK(map.Load(alloc, {maxActions, kMaxActions}, {maxBindings, kMaxBindings}));
        NOVA_CHECK(map.Actions().Size() == kMaxActions && map.Bindings().Size() == kMaxBindings);
        NOVA_CHECK(map.Load(alloc, {maxActions, kMaxActions + 1}, {maxBindings, kMaxBindings}).Code() ==
                   ErrorCode::OutOfCapacity);
        NOVA_CHECK(map.Load(alloc, {maxActions, kMaxActions}, {maxBindings, kMaxBindings + 1}).Code() ==
                   ErrorCode::OutOfCapacity);
        // Existing valid map must remain intact after failed loads!
        NOVA_CHECK(map.Actions().Size() == kMaxActions && map.Bindings().Size() == kMaxBindings && map.Revision() == 1);
    }

    // 5C. 16-device ceiling, 32-capture ceiling + overflow resync recovery.
    {
        ActionMap map = BuildRichMapping(alloc);
        InputRouter router;
        NOVA_CHECK(router.Initialize(alloc, kScope, map, InputSource::Live, 128));
        NOVA_CHECK(router.SetSurface(MakeScreen(1)));

        DeviceId devs[kDeviceLimit]{};
        for (uint32_t i = 0; i < kDeviceLimit; ++i) {
            const DeviceKind kind = (i < kPadLimit) ? DeviceKind::Gamepad : DeviceKind::Touch;
            devs[i] = NOVA_GET(router.Connect(kind, i + 1));
        }
        // 17th device rejected!
        NOVA_CHECK(router.Connect(DeviceKind::Keyboard, 100).Code() == ErrorCode::OutOfCapacity);
        // Disconnect slot 7, reconnect reuses slot 7 with incremented generation, stale handle rejected!
        const DeviceId old7 = devs[7];
        NOVA_CHECK(router.Collect({old7, EventKind::Disconnect}, 101));
        const DeviceId new7 = NOVA_GET(router.Connect(DeviceKind::Touch, 102));
        NOVA_CHECK(new7.index == old7.index && new7.generation == old7.generation + 1);
        NOVA_CHECK(router.Collect({old7, EventKind::Down, 1, {500.0f, 300.0f}, 1}, 103).Code() ==
                   ErrorCode::InvalidHandle);

        // 32 simultaneous touch captures succeed; 33rd overflows capture table & triggers clean Resync!
        for (uint32_t f = 0; f < 32; ++f) {
            NOVA_CHECK(router.Collect({new7, EventKind::Down, 1, {500.0f + float(f), 300.0f}, f + 1u}, 200 + f));
        }
        NOVA_CHECK(router.Pump() && router.CaptureCount() == 32);
        NOVA_CHECK(router.Collect({new7, EventKind::Down, 1, {500.0f, 310.0f}, 999u}, 250));
        NOVA_CHECK(router.Pump().Code() == ErrorCode::OutOfCapacity);
        NOVA_CHECK(router.CaptureCount() == 0 && router.Stats().resyncs == 1);
        const ActionFrame* recovered = NOVA_GET(router.Step(1));
        AssertFrameInvariants(*recovered, map);
        NOVA_CHECK(!FindAction(recovered, kAim).held);
        hash = HashFrame(hash, *recovered);
    }

    // 5D. Deterministic OOM injection across ActionMap::Load, RawQueue::Initialize, InputRouter::Initialize.
    {
        ActionMap existing = BuildRichMapping(alloc);
        const uint64_t origRev = existing.Revision();
        const size_t origActions = existing.Actions().Size();
        const size_t origBindings = existing.Bindings().Size();

        // Fail allocation #0 and #1 on ActionMap::Load -> OutOfMemory, existing map untouched!
        for (uint64_t failAt = 0; failAt < 2; ++failAt) {
            FailingAllocator failAlloc(heap, failAt);
            const auto res = existing.Load(failAlloc.Context(), existing.Actions(), existing.Bindings());
            NOVA_CHECK(res.Code() == ErrorCode::OutOfMemory);
            NOVA_CHECK(existing.Revision() == origRev && existing.Actions().Size() == origActions &&
                       existing.Bindings().Size() == origBindings);
        }

        // Fail allocation #0 on RawQueue::Initialize -> OutOfMemory, Capacity() == 0.
        {
            FailingAllocator failAlloc(heap, 0);
            RawQueue q;
            NOVA_CHECK(q.Initialize(failAlloc.Context(), 64).Code() == ErrorCode::OutOfMemory);
            NOVA_CHECK(q.Capacity() == 0);
        }

        // Fail allocations #0..#7 on InputRouter::Initialize (state, owner, actions, bindings, ring, 3x edge buffers)
        // -> OutOfMemory, clean rollback, zero leaks!
        for (uint64_t failAt = 0; failAt < 8; ++failAt) {
            const uint64_t activeBefore = heap.ActiveCount();
            {
                FailingAllocator failAlloc(heap, failAt);
                InputRouter r;
                const auto res = r.Initialize(failAlloc.Context(), kScope, existing, InputSource::Live, 64);
                NOVA_CHECK(res.Code() == ErrorCode::OutOfMemory);
                NOVA_CHECK(failAlloc.ForcedFailures() >= 1);
            }
            NOVA_CHECK(heap.ActiveCount() == activeBefore);
        }
    }

    // 5E. Strict zero hot-path allocation check across 200 ticks of full input activity.
    {
        ActionMap map = BuildRichMapping(alloc);
        InputRouter router;
        NOVA_CHECK(router.Initialize(alloc, kScope, map, InputSource::Live, 128));
        NOVA_CHECK(router.SetSurface(MakeScreen(1)));

        const uint64_t allocsBeforeHot = heap.TotalAllocationCount();
        const uint64_t deallocsBeforeHot = heap.TotalDeallocationCount();

        const DeviceId kb = NOVA_GET(router.Connect(DeviceKind::Keyboard, 1));
        const DeviceId pad = NOVA_GET(router.Connect(DeviceKind::Gamepad, 2));
        const DeviceId touch = NOVA_GET(router.Connect(DeviceKind::Touch, 3));
        uint64_t us = 10;
        for (uint64_t tick = 1; tick <= 200; ++tick) {
            NOVA_CHECK(router.Collect({kb, (tick % 2) ? EventKind::Down : EventKind::Up, 32}, us++));
            NOVA_CHECK(router.Collect({pad, EventKind::Axis, 8, {0.5f, -0.5f}}, us++));
            if (tick % 10 == 0) {
                auto tok = NOVA_GET(router.PushContext({10, ContextBlockMode::ConsumeMatched, {&kJump, 1}}));
                NOVA_CHECK(router.Pump());
                router.PopContext(tok);
            }
            if (tick % 25 == 0) {
                NOVA_CHECK(router.Collect({touch, EventKind::Down, 1, {500.0f, 300.0f}, tick}, us++));
                NOVA_CHECK(router.OnFocusLost(us++));
            }
            if (tick % 40 == 0) {
                NOVA_CHECK(router.SetSurface(MakeScreen(tick)));
            }
            if (tick % 50 == 0) {
                NOVA_CHECK(router.BeginRebind(101, 27, 2));
                NOVA_CHECK(router.Collect({kb, EventKind::Down, 27}, us++));
            }
            const ActionFrame* frame = NOVA_GET(router.Step(tick));
            (void)router.ConsumeBuffered(kJump);
            hash = HashWord(hash, static_cast<uint64_t>(frame->Actions().Size()));
        }
        NOVA_CHECK(heap.TotalAllocationCount() == allocsBeforeHot);
        NOVA_CHECK(heap.TotalDeallocationCount() == deallocsBeforeHot);
    }

    // 5F. Round 6/7 key_codes & raw_events validation, overflow rollback, and boundary matrix.
    {
        // Bijective round-trip across every defined PhysicalKey enum code (binary-search table integrity).
        const PhysicalKey knownKeys[] = {
            PhysicalKey::Backspace, PhysicalKey::Tab, PhysicalKey::Enter, PhysicalKey::Pause, PhysicalKey::CapsLock,
            PhysicalKey::Escape, PhysicalKey::Space, PhysicalKey::PageUp, PhysicalKey::PageDown, PhysicalKey::End,
            PhysicalKey::Home, PhysicalKey::ArrowLeft, PhysicalKey::ArrowUp, PhysicalKey::ArrowRight,
            PhysicalKey::ArrowDown, PhysicalKey::PrintScreen, PhysicalKey::Insert, PhysicalKey::Delete,
            PhysicalKey::Digit0, PhysicalKey::Digit5, PhysicalKey::Digit9, PhysicalKey::KeyA, PhysicalKey::KeyM,
            PhysicalKey::KeyZ, PhysicalKey::Numpad0, PhysicalKey::Numpad9, PhysicalKey::NumpadMultiply,
            PhysicalKey::NumpadAdd, PhysicalKey::NumpadSubtract, PhysicalKey::NumpadDecimal, PhysicalKey::NumpadDivide,
            PhysicalKey::F1, PhysicalKey::F12, PhysicalKey::F13, PhysicalKey::F24, PhysicalKey::NumpadEnter,
            PhysicalKey::NumpadEqual, PhysicalKey::NumpadComma, PhysicalKey::NumLock, PhysicalKey::ScrollLock,
            PhysicalKey::ContextMenu, PhysicalKey::ShiftLeft, PhysicalKey::ShiftRight, PhysicalKey::ControlLeft,
            PhysicalKey::ControlRight, PhysicalKey::AltLeft, PhysicalKey::AltRight, PhysicalKey::MetaLeft,
            PhysicalKey::MetaRight, PhysicalKey::Semicolon, PhysicalKey::Equal, PhysicalKey::Comma, PhysicalKey::Minus,
            PhysicalKey::Period, PhysicalKey::Slash, PhysicalKey::Backquote, PhysicalKey::BracketLeft,
            PhysicalKey::Backslash, PhysicalKey::BracketRight, PhysicalKey::Quote, PhysicalKey::IntlBackslash,
            PhysicalKey::IntlRo, PhysicalKey::IntlYen, PhysicalKey::MouseLeft, PhysicalKey::MouseRight,
            PhysicalKey::MouseMiddle, PhysicalKey::MouseBack, PhysicalKey::MouseForward, PhysicalKey::MouseWheel,
            PhysicalKey::MouseHover, PhysicalKey::TouchPrimary,
        };
        for (size_t i = 0; i < sizeof(knownKeys) / sizeof(knownKeys[0]); ++i) {
            const PhysicalKey k = knownKeys[i];
            const StringView w3c = W3cCodeFromPhysicalKey(k);
            NOVA_CHECK(!w3c.IsEmpty() && w3c.Data() != nullptr);
            NOVA_CHECK(PhysicalKeyFromW3cCode(w3c) == k);
            NOVA_CHECK(ControlCodeFromW3cCode(w3c) == ControlCode(k));
            hash = HashWord(hash, ControlCode(k));
        }

        // Unknown / gap / out-of-range PhysicalKey codes must return empty StringView.
        const uint32_t unknownCodes[] = {
            0u, 1u, 7u, 10u, 12u, 14u, 21u, 26u, 31u, 41u, 47u, 58u, 64u, 91u, 95u, 108u, 139u, 143u, 147u, 159u,
            168u, 185u, 193u, 218u, 223u, 229u, 255u, 263u, 271u, 273u, 512u, UINT32_MAX,
        };
        for (size_t i = 0; i < sizeof(unknownCodes) / sizeof(unknownCodes[0]); ++i) {
            NOVA_CHECK(W3cCodeFromPhysicalKey(static_cast<PhysicalKey>(unknownCodes[i])).IsEmpty());
        }

        // PhysicalKeyFromW3cCode length-filter, null-pointer, case-sensitivity, embedded-NUL, and near-miss rejections.
        const char nulF1[3] = {'F', '1', '\0'};
        const char nulKeyA[5] = {'K', 'e', 'y', 'A', '\0'};
        const StringView badNames[] = {
            StringView(),
            StringView(nullptr, 0),
            StringView(""),
            StringView("F"),
            StringView("A"),
            StringView("f1"),
            StringView("keya"),
            StringView("KEYA"),
            StringView("space"),
            StringView(" F1"),
            StringView("F1 "),
            StringView("F0"),
            StringView("F25"),
            StringView("Key"),
            StringView("MouseLeft2"),
            StringView("SuperLongNonExistentW3cPhysicalKeyNameExceedingMaxLength"),
            StringView(nulF1, 3),
            StringView(nulKeyA, 5),
        };
        for (size_t i = 0; i < sizeof(badNames) / sizeof(badNames[0]); ++i) {
            NOVA_CHECK(PhysicalKeyFromW3cCode(badNames[i]) == PhysicalKey::None);
            NOVA_CHECK(ControlCodeFromW3cCode(badNames[i]) == 0u);
        }

        // ModifierBitForCode & IsModifierCode exhaustive mapping + ComposeHostUs/SplitHostUs round-trip.
        NOVA_CHECK(ModifierBitForCode(ControlCode(PhysicalKey::ShiftLeft)) == kModShift &&
                   ModifierBitForCode(ControlCode(PhysicalKey::ShiftRight)) == kModShift &&
                   ModifierBitForCode(ControlCode(PhysicalKey::ControlLeft)) == kModCtrl &&
                   ModifierBitForCode(ControlCode(PhysicalKey::ControlRight)) == kModCtrl &&
                   ModifierBitForCode(ControlCode(PhysicalKey::AltLeft)) == kModAlt &&
                   ModifierBitForCode(ControlCode(PhysicalKey::AltRight)) == kModAlt &&
                   ModifierBitForCode(ControlCode(PhysicalKey::MetaLeft)) == kModMeta &&
                   ModifierBitForCode(ControlCode(PhysicalKey::MetaRight)) == kModMeta &&
                   ModifierBitForCode(ControlCode(PhysicalKey::CapsLock)) == kModCapsLock &&
                   ModifierBitForCode(ControlCode(PhysicalKey::NumLock)) == kModNumLock);
        NOVA_CHECK(IsModifierCode(ControlCode(PhysicalKey::ShiftLeft)) &&
                   IsModifierCode(ControlCode(PhysicalKey::NumLock)) &&
                   !IsModifierCode(ControlCode(PhysicalKey::Space)) &&
                   !IsModifierCode(ControlCode(PhysicalKey::KeyA)) && !IsModifierCode(0u) &&
                   !IsModifierCode(UINT32_MAX));

        const uint64_t tsSamples[] = {0u, 1u, UINT32_MAX, UINT64_C(0x100000000), UINT64_C(0xDEADBEEF12345678),
                                      UINT64_MAX};
        for (size_t i = 0; i < sizeof(tsSamples) / sizeof(tsSamples[0]); ++i) {
            uint32_t hi = 0;
            uint32_t lo = 0;
            SplitHostUs(tsSamples[i], hi, lo);
            NOVA_CHECK(ComposeHostUs(hi, lo) == tsSamples[i]);
            hash = HashWord(hash, tsSamples[i] ^ (static_cast<uint64_t>(hi) << 1u));
        }

        // Uninitialized RawQueue fail-closed checks (InvalidState distinct from InvalidArgument).
        {
            RawQueue uninitQ;
            RawEvent dummy{};
            NOVA_CHECK(uninitQ.Capacity() == 0u && uninitQ.Count() == 0u && !uninitQ.Pop(dummy));
            NOVA_CHECK(uninitQ.Connect(DeviceKind::Keyboard, 1u, {}).Code() == ErrorCode::InvalidState);
            NOVA_CHECK(uninitQ.Connect(static_cast<DeviceKind>(99), 1u, {}).Code() == ErrorCode::InvalidState);
            NOVA_CHECK(uninitQ.ValidateHostEvent({{}, EventKind::FocusLost}).Code() == ErrorCode::InvalidState);
            NOVA_CHECK(uninitQ.Push({{}, EventKind::FocusLost}, 1u, {}).Code() == ErrorCode::InvalidState);
            RawEvent rep{};
            rep.sequence = 1u;
            rep.event.kind = EventKind::FocusLost;
            NOVA_CHECK(uninitQ.Replay(rep).Code() == ErrorCode::InvalidState);
        }

        // Initialized RawQueue: invalid DeviceKind -> InvalidArgument; Connect overflow rollback frees pad slot;
        // Resync overflow metadata resets source/padSlot; Disconnect clears padSlot cleanly.
        {
            RawQueue q;
            NOVA_CHECK(q.Initialize(alloc, 1));
            NOVA_CHECK(q.Connect(static_cast<DeviceKind>(5), 1u, {}).Code() == ErrorCode::InvalidArgument);
            NOVA_CHECK(q.Connect(static_cast<DeviceKind>(255), 1u, {}).Code() == ErrorCode::InvalidArgument);

            // Connect gamepad 0 (fills the single ring slot), then attempt gamepad 1 without popping ->
            // ring overflows to Resync AND rolls back gamepad 1 active+slot so all 4 slots remain usable!
            const DeviceId p0 = NOVA_GET(q.Connect(DeviceKind::Gamepad, 10u, {}));
            NOVA_CHECK(NOVA_GET(q.PadSlot(p0)) == 0u);
            NOVA_CHECK(q.Connect(DeviceKind::Gamepad, 11u, {}).Code() == ErrorCode::OutOfCapacity);

            RawEvent resyncEv{};
            NOVA_CHECK(q.Pop(resyncEv) && resyncEv.event.kind == EventKind::Resync &&
                       resyncEv.event.device == DeviceId{} && resyncEv.source == DeviceKind{} &&
                       resyncEv.padSlot == kNoSlot);
            NOVA_CHECK(!q.Pop(resyncEv));

            // Slots 1, 2, 3 must all be free (proving rolled-back Connect did NOT leak padSlot 1).
            DeviceId pads[4]{p0, {}, {}, {}};
            for (uint32_t s = 1; s < kPadLimit; ++s) {
                pads[s] = NOVA_GET(q.Connect(DeviceKind::Gamepad, 20u + s, {}));
                NOVA_CHECK(NOVA_GET(q.PadSlot(pads[s])) == s);
                NOVA_CHECK(q.Pop(resyncEv) && resyncEv.event.kind == EventKind::Connect && resyncEv.padSlot == s);
            }
            // 5th gamepad fails OutOfCapacity; disconnecting pad 1 frees slot 1 for reuse.
            NOVA_CHECK(q.Connect(DeviceKind::Gamepad, 30u, {}).Code() == ErrorCode::OutOfCapacity);
            NOVA_CHECK(q.Push({pads[1], EventKind::Disconnect}, 31u, {}));
            NOVA_CHECK(q.Pop(resyncEv) && resyncEv.event.kind == EventKind::Disconnect);
            NOVA_CHECK(q.PadSlot(pads[1]).Code() == ErrorCode::InvalidHandle);
            const DeviceId p1New = NOVA_GET(q.Connect(DeviceKind::Gamepad, 32u, {}));
            NOVA_CHECK(NOVA_GET(q.PadSlot(p1New)) == 1u);
            NOVA_CHECK(q.Pop(resyncEv));

            // ValidateHostEvent & Push: out-of-range EventKind, Wheel non-finite / bad device / bad modifiers.
            const DeviceId mouse = NOVA_GET(q.Connect(DeviceKind::Mouse, 40u, {}));
            NOVA_CHECK(q.Pop(resyncEv));
            const HostEvent badEvents[] = {
                {mouse, EventKind::Connect, 0u},
                {mouse, EventKind::Resync, 0u},
                {mouse, static_cast<EventKind>(11), 0u},
                {mouse, static_cast<EventKind>(255), 0u},
                {mouse, EventKind::Wheel, 0u, {NAN, 0.0f}},
                {mouse, EventKind::Wheel, 0u, {0.0f, INFINITY}},
                {mouse, EventKind::Wheel, 0u, {0.0f, -INFINITY}},
                {mouse, EventKind::Wheel, 0u, {1.0f, 0.0f}, 0u, true},
                {mouse, EventKind::Wheel, 0u, {1.0f, 0.0f}, 0u, false, static_cast<uint8_t>(kModAll + 1u)},
                {p0, EventKind::Wheel, 0u, {0.0f, 1.0f}},
            };
            const uint64_t seqBeforeBad = q.Sequence();
            for (size_t i = 0; i < sizeof(badEvents) / sizeof(badEvents[0]); ++i) {
                NOVA_CHECK(q.ValidateHostEvent(badEvents[i]).Code() == ErrorCode::InvalidArgument);
                NOVA_CHECK(q.Push(badEvents[i], 50u + i, {}).Code() == ErrorCode::InvalidArgument);
            }
            NOVA_CHECK(q.Sequence() == seqBeforeBad && q.Count() == 0u);
            hash = HashWord(hash, seqBeforeBad);
        }

        // RawQueue::Replay Round 6/7 metadata guards & Connect overflow rollback.
        {
            RawQueue rq;
            NOVA_CHECK(rq.Initialize(alloc, 1));
            uint64_t seq = 0u;
            uint64_t ts = 100u;

            // Global events (FocusLost / Resync) carrying non-empty device or non-kNoSlot padSlot must be rejected!
            RawEvent badFocus{};
            badFocus.sequence = seq + 1u;
            badFocus.timestampUs = ts;
            badFocus.event.kind = EventKind::FocusLost;
            badFocus.event.device = DeviceId{0u, 1u};
            badFocus.padSlot = kNoSlot;
            NOVA_CHECK(rq.Replay(badFocus).Code() == ErrorCode::InvalidArgument);

            badFocus.event.device = DeviceId{};
            badFocus.padSlot = 0u;
            NOVA_CHECK(rq.Replay(badFocus).Code() == ErrorCode::InvalidArgument);

            RawEvent badResync = badFocus;
            badResync.event.kind = EventKind::Resync;
            NOVA_CHECK(rq.Replay(badResync).Code() == ErrorCode::InvalidArgument);

            // Non-gamepad Connect with padSlot != kNoSlot rejected; gamepad with padSlot >= kPadLimit rejected.
            RawEvent badKb{};
            badKb.sequence = seq + 1u;
            badKb.timestampUs = ts;
            badKb.source = DeviceKind::Keyboard;
            badKb.padSlot = 0u;
            badKb.event.kind = EventKind::Connect;
            badKb.event.device = DeviceId{0u, 1u};
            NOVA_CHECK(rq.Replay(badKb).Code() == ErrorCode::InvalidArgument);

            RawEvent badPad = badKb;
            badPad.source = DeviceKind::Gamepad;
            badPad.padSlot = kPadLimit;
            NOVA_CHECK(rq.Replay(badPad).Code() == ErrorCode::InvalidArgument);

            // Replay valid Gamepad Connect (slot 0, padSlot 0) filling cap=1 ring.
            RawEvent pad0Conn{};
            pad0Conn.sequence = ++seq;
            pad0Conn.timestampUs = ts;
            pad0Conn.source = DeviceKind::Gamepad;
            pad0Conn.padSlot = 0u;
            pad0Conn.event.kind = EventKind::Connect;
            pad0Conn.event.device = DeviceId{0u, 1u};
            NOVA_CHECK(rq.Replay(pad0Conn));

            // Replay second Gamepad Connect (slot 1, padSlot 1) while ring full -> OutOfCapacity + rollback!
            RawEvent pad1Conn{};
            pad1Conn.sequence = ++seq;
            pad1Conn.timestampUs = ts + 1u;
            pad1Conn.source = DeviceKind::Gamepad;
            pad1Conn.padSlot = 1u;
            pad1Conn.event.kind = EventKind::Connect;
            pad1Conn.event.device = DeviceId{1u, 1u};
            NOVA_CHECK(rq.Replay(pad1Conn).Code() == ErrorCode::OutOfCapacity);
            NOVA_CHECK(!rq.Connected(DeviceId{1u, 1u}));

            // Pop Resync and verify padSlot 1 & device index 1 can be replayed with next generation (not leaked!).
            RawEvent popped{};
            NOVA_CHECK(rq.Pop(popped) && popped.event.kind == EventKind::Resync &&
                       popped.source == DeviceKind{} && popped.padSlot == kNoSlot);

            // Duplicate active padSlot 0 rejected with DuplicateKey.
            RawEvent dupPadSlot = pad1Conn;
            dupPadSlot.sequence = ++seq;
            dupPadSlot.timestampUs = ts + 2u;
            dupPadSlot.padSlot = 0u;
            dupPadSlot.event.device = DeviceId{1u, 2u};
            NOVA_CHECK(rq.Replay(dupPadSlot).Code() == ErrorCode::DuplicateKey);

            // Valid replay of padSlot 1 succeeds (proving rollback freed padSlot 1).
            RawEvent pad1Retry = dupPadSlot;
            pad1Retry.padSlot = 1u;
            NOVA_CHECK(rq.Replay(pad1Retry));
            NOVA_CHECK(rq.Pop(popped));
            NOVA_CHECK(NOVA_GET(rq.PadSlot(DeviceId{1u, 2u})) == 1u);

            // Disconnect pad1 via Replay clears slot so padSlot 1 can be re-connected on another index.
            RawEvent pad1Disc{};
            pad1Disc.sequence = ++seq;
            pad1Disc.timestampUs = ts + 3u;
            pad1Disc.source = DeviceKind::Gamepad;
            pad1Disc.padSlot = 1u;
            pad1Disc.event.kind = EventKind::Disconnect;
            pad1Disc.event.device = DeviceId{1u, 2u};
            NOVA_CHECK(rq.Replay(pad1Disc));
            NOVA_CHECK(rq.Pop(popped));
            NOVA_CHECK(!rq.Connected(DeviceId{1u, 2u}));

            RawEvent pad2Reuse{};
            pad2Reuse.sequence = ++seq;
            pad2Reuse.timestampUs = ts + 4u;
            pad2Reuse.source = DeviceKind::Gamepad;
            pad2Reuse.padSlot = 1u;
            pad2Reuse.event.kind = EventKind::Connect;
            pad2Reuse.event.device = DeviceId{2u, 1u};
            NOVA_CHECK(rq.Replay(pad2Reuse));
            NOVA_CHECK(rq.Pop(popped));
            NOVA_CHECK(NOVA_GET(rq.PadSlot(DeviceId{2u, 1u})) == 1u);

            // Regressive timestamp, non-increasing sequence, invalid source rejected.
            RawEvent badTs = pad2Reuse;
            badTs.sequence = ++seq;
            badTs.timestampUs = ts; // < ts + 4u
            badTs.event.kind = EventKind::Down;
            badTs.event.code = 4u;
            NOVA_CHECK(rq.Replay(badTs).Code() == ErrorCode::InvalidArgument);
            hash = HashWord(hash, rq.Sequence());
        }
    }

    ++g_groups;
    printf("HARDEN-MALFORMED-05 ok hot_allocs=0 hash=%016llx\n", static_cast<unsigned long long>(hash));
    return hash;
}

// ============================================================================
// Group 6: HARDEN-PROP-06
// Deterministic PCG32 property-based chaos (1,200 ticks) with per-tick
// structural invariants + 300-tick triple-mode (Live == RawReplay == LogicalReplay)
// lockstep parity across contexts, focus loss, surfaces, chords, and deadzones.
// ============================================================================
uint64_t TestPropertyChaosAndTripleReplay(AllocatorContext alloc) {
    uint64_t hash = UINT64_C(0x6060606060606006);

    // 6A. 1,200-tick seeded property chaos.
    {
        Pcg32 rng(UINT64_C(0x20261215494E5055), 8);
        TraceSink sink;
        ActionMap map = BuildRichMapping(alloc);
        InputRouter router;
        NOVA_CHECK(router.Initialize(alloc, kScope, map, InputSource::Live, 256, sink.Hooks()));
        uint64_t surfaceRev = 1;
        NOVA_CHECK(router.SetSurface(MakeScreen(surfaceRev)));

        DeviceId kb = NOVA_GET(router.Connect(DeviceKind::Keyboard, 1));
        DeviceId pad = NOVA_GET(router.Connect(DeviceKind::Gamepad, 2));
        DeviceId mouse = NOVA_GET(router.Connect(DeviceKind::Mouse, 3));
        DeviceId touch = NOVA_GET(router.Connect(DeviceKind::Touch, 4));
        DeviceId virt = NOVA_GET(router.Connect(DeviceKind::Virtual, 5));

        ContextToken ctxSlots[8];
        uint64_t hostUs = 100;
        const uint32_t kbCodes[7] = {32, 'W', 'A', 'S', 'D', 27, 'Q'};
        const ActionId ctxActions[7] = {kJump, kMove, kAim, kBack, kThrottle, kChordSuper, kAnalogBtn};

        for (uint64_t tick = 1; tick <= 1200; ++tick) {
            const uint32_t ops = 4 + (rng.NextU32() % 8);
            for (uint32_t op = 0; op < ops; ++op) {
                hostUs += 1 + (rng.NextU32() % 17);
                const uint32_t choice = rng.NextU32() % 100;
                if (choice < 25) {
                    const uint32_t code = kbCodes[rng.NextU32() % 7];
                    const bool down = (rng.NextU32() & 1u) != 0;
                    const bool repeat = down && ((rng.NextU32() % 6) == 0);
                    (void)router.Collect({kb, down ? EventKind::Down : EventKind::Up, code, {}, 0, repeat}, hostUs);
                } else if (choice < 48) {
                    const uint32_t axisChoice = rng.NextU32() % 3;
                    const uint32_t axisCode = (axisChoice == 0) ? 8u : (axisChoice == 1 ? 9u : 10u);
                    const float ax = rng.NextFloat01() * 2.0f - 1.0f;
                    const float ay = rng.NextFloat01() * 2.0f - 1.0f;
                    (void)router.Collect({pad, EventKind::Axis, axisCode, {ax, ay}}, hostUs);
                } else if (choice < 56) {
                    const float vx = rng.NextFloat01() * 2.0f - 1.0f;
                    (void)router.Collect({virt, EventKind::Axis, 2, {vx, 0.0f}}, hostUs);
                } else if (choice < 68) {
                    const uint32_t kindIdx = rng.NextU32() % 4;
                    const EventKind ek = (kindIdx == 0)
                                             ? EventKind::Down
                                             : (kindIdx == 1 ? EventKind::MouseMove
                                                             : (kindIdx == 2 ? EventKind::Up : EventKind::Cancel));
                    const float px = rng.NextFloat01() * 1100.0f - 50.0f;
                    const float py = rng.NextFloat01() * 700.0f - 50.0f;
                    (void)router.Collect({mouse, ek, 1, {px, py}}, hostUs);
                } else if (choice < 78) {
                    const uint64_t finger = 1u + (rng.NextU32() % 6);
                    const uint32_t kindIdx = rng.NextU32() % 4;
                    const EventKind ek = (kindIdx == 0)
                                             ? EventKind::Down
                                             : (kindIdx == 1 ? EventKind::TouchMove
                                                             : (kindIdx == 2 ? EventKind::Up : EventKind::Cancel));
                    const float px = rng.NextFloat01() * 1000.0f;
                    const float py = rng.NextFloat01() * 600.0f;
                    (void)router.Collect({touch, ek, 1, {px, py}, finger}, hostUs);
                } else if (choice < 86) {
                    const uint32_t slot = rng.NextU32() % 8;
                    if (ctxSlots[slot].Active()) {
                        router.PopContext(ctxSlots[slot]);
                    } else {
                        const int32_t prio = static_cast<int32_t>(rng.NextU32() % 5) - 2;
                        const uint32_t mIdx = rng.NextU32() % 3;
                        const ActionId act = ctxActions[rng.NextU32() % 7];
                        InputContext ic{};
                        ic.priority = prio * 10;
                        if (mIdx == 0) {
                            ic.mode = ContextBlockMode::PassThrough;
                            ic.actions = {&act, 1};
                        } else if (mIdx == 1) {
                            ic.mode = ContextBlockMode::ConsumeMatched;
                            ic.actions = {&act, 1};
                        } else {
                            ic.mode = ContextBlockMode::BlockLower;
                            if ((rng.NextU32() & 1u) != 0) {
                                ic.actions = {&act, 1};
                            }
                        }
                        auto pushed = router.PushContext(ic);
                        if (pushed) {
                            ctxSlots[slot] = std::move(pushed.Value());
                        }
                    }
                } else if (choice < 90) {
                    (void)router.OnFocusLost(hostUs);
                } else if (choice < 93) {
                    (void)router.Pump();
                } else if (choice < 96) {
                    (void)router.ConsumeBuffered(kJump);
                    (void)router.ConsumeBuffered(kChordSuper);
                } else if (choice < 98) {
                    NOVA_CHECK(router.SetSurface(MakeScreen(++surfaceRev)));
                } else {
                    // Disconnect & reconnect gamepad cleanly.
                    NOVA_CHECK(router.Collect({pad, EventKind::Disconnect}, hostUs));
                    pad = NOVA_GET(router.Connect(DeviceKind::Gamepad, hostUs + 1));
                }
            }

            const ActionFrame* frame = NOVA_GET(router.Step(tick));
            AssertFrameInvariants(*frame, map);
            NOVA_CHECK(router.CaptureCount() <= 32);
            hash = HashFrame(hash, *frame);
        }
    }

    // 6B. 300-tick triple-mode lockstep replay parity (Live == RawReplay == LogicalReplay)
    // including context push/pop, surface revisions, focus-loss, chords, and radial/axial deadzones.
    {
        Pcg32 rng(UINT64_C(0x202612155245504C), 3);
        TraceSink liveSink(alloc, true);
        TraceSink rawSink;
        ActionMap map = BuildRichMapping(alloc);

        InputRouter live;
        InputRouter rawReplay;
        InputRouter logicalReplay;
        NOVA_CHECK(live.Initialize(alloc, kScope, map, InputSource::Live, 256, liveSink.Hooks(true)));
        NOVA_CHECK(rawReplay.Initialize(alloc, kScope, map, InputSource::RawReplay, 256, rawSink.Hooks()));
        NOVA_CHECK(logicalReplay.Initialize(alloc, kScope, map, InputSource::LogicalReplay, 256));

        uint64_t surfaceRev = 1;
        auto screen = MakeScreen(surfaceRev);
        NOVA_CHECK(live.SetSurface(screen));
        NOVA_CHECK(rawReplay.SetSurface(screen));

        const DeviceId kb = NOVA_GET(live.Connect(DeviceKind::Keyboard, 1));
        const DeviceId pad = NOVA_GET(live.Connect(DeviceKind::Gamepad, 2));
        const DeviceId mouse = NOVA_GET(live.Connect(DeviceKind::Mouse, 3));
        uint32_t replayedRaw = 0;

        auto syncRaw = [&]() {
            while (replayedRaw < liveSink.rawCount) {
                NOVA_CHECK(rawReplay.ReplayRaw(liveSink.raw.Data()[replayedRaw++]));
            }
        };
        syncRaw();

        ContextToken liveCtx;
        ContextToken rawCtx;
        uint64_t hostUs = 50;
        const uint32_t kbCodes[6] = {32, 'W', 'A', 'S', 'D', 'Q'};

        for (uint64_t tick = 1; tick <= 300; ++tick) {
            const uint32_t ops = 3 + (rng.NextU32() % 4);
            for (uint32_t op = 0; op < ops; ++op) {
                hostUs += 3;
                const uint32_t c = rng.NextU32() % 20;
                if (c < 8) {
                    const uint32_t code = kbCodes[rng.NextU32() % 6];
                    const bool down = (rng.NextU32() & 1u) != 0;
                    NOVA_CHECK(live.Collect({kb, down ? EventKind::Down : EventKind::Up, code}, hostUs));
                } else if (c < 14) {
                    const float ax = rng.NextFloat01() * 2.0f - 1.0f;
                    const float ay = rng.NextFloat01() * 2.0f - 1.0f;
                    NOVA_CHECK(live.Collect({pad, EventKind::Axis, 8, {ax, ay}}, hostUs));
                } else if (c < 17) {
                    const uint32_t mKind = rng.NextU32() % 3;
                    const EventKind ek = (mKind == 0) ? EventKind::Down
                                                      : (mKind == 1 ? EventKind::MouseMove : EventKind::Up);
                    const float px = rng.NextFloat01() * 900.0f + 50.0f;
                    const float py = rng.NextFloat01() * 500.0f + 50.0f;
                    NOVA_CHECK(live.Collect({mouse, ek, 1, {px, py}}, hostUs));
                } else if (c == 17) {
                    NOVA_CHECK(live.OnFocusLost(hostUs));
                } else if (c == 18) {
                    // Synchronized control transition: flush raw records before bumping context/surface revision.
                    NOVA_CHECK(live.Pump());
                    syncRaw();
                    if (liveCtx.Active()) {
                        live.PopContext(liveCtx);
                        rawReplay.PopContext(rawCtx);
                    } else {
                        const InputContext ic{20, ContextBlockMode::ConsumeMatched, {&kJump, 1}};
                        liveCtx = NOVA_GET(live.PushContext(ic));
                        rawCtx = NOVA_GET(rawReplay.PushContext(ic));
                    }
                } else {
                    NOVA_CHECK(live.Pump());
                    syncRaw();
                    auto nextScreen = MakeScreen(++surfaceRev);
                    NOVA_CHECK(live.SetSurface(nextScreen));
                    NOVA_CHECK(rawReplay.SetSurface(nextScreen));
                }
            }

            const ActionFrame* liveFrame = NOVA_GET(live.Step(tick));
            syncRaw();
            NOVA_CHECK(logicalReplay.ReplayLogical(*liveFrame));
            const ActionFrame* rawFrame = NOVA_GET(rawReplay.Step(tick));
            const ActionFrame* logicalFrame = NOVA_GET(logicalReplay.Step(tick));

            AssertFrameInvariants(*liveFrame, map);
            AssertFramesEqual(*liveFrame, *rawFrame);
            AssertFramesEqual(*liveFrame, *logicalFrame);
            hash = HashFrame(hash, *liveFrame);
        }
        NOVA_CHECK(liveSink.totalPointers == rawSink.totalPointers);
        NOVA_CHECK(liveSink.cancelCount == rawSink.cancelCount);
    }

    ++g_groups;
    printf("HARDEN-PROP-06 ok hash=%016llx\n", static_cast<unsigned long long>(hash));
    return hash;
}

// ============================================================================
// Group 7: HARDEN-C14-07 (docs/input.md §6 all 5 counterexamples + memory/cost + 0-alloc)
// Split into noinline sub-helpers to stay well within default 64 KiB WASM stack.
// ============================================================================
struct C14UiHarness {
    uint64_t primaryButtonId = 0xCAFE0001ULL;
    uint64_t secondaryButtonId = 0xCAFE0002ULL;
    Rect2 primaryRect{{10.0f, 10.0f}, {90.0f, 60.0f}};
    Rect2 secondaryRect{{200.0f, 10.0f}, {90.0f, 60.0f}};
    uint32_t primaryCommandId = 4242u;
    uint32_t secondaryCommandId = 4343u;
    uint32_t hitCalls = 0u;
    uint32_t pointerCalls = 0u;
    uint32_t moveCalls = 0u;
    uint32_t cancelCalls = 0u;
    uint32_t clickCalls = 0u;
    uint64_t lastClickedTarget = 0u;
    uint32_t uiEmitCount = 0u;
    InputRouter* reenterRouter = nullptr;
    bool reenterRejected = false;

    static uint64_t Hit(void* ctx, Vec2 pos) {
        auto& h = *static_cast<C14UiHarness*>(ctx);
        ++h.hitCalls;
        if (h.reenterRouter != nullptr) {
            const auto r1 = h.reenterRouter->Pump();
            const auto r2 = h.reenterRouter->CancelTarget(h.primaryButtonId);
            if (r1.Code() == ErrorCode::InvalidState && r2.Code() == ErrorCode::InvalidState) {
                h.reenterRejected = true;
            }
        }
        if (h.primaryRect.HasPoint(pos)) {
            return h.primaryButtonId;
        }
        if (h.secondaryRect.HasPoint(pos)) {
            return h.secondaryButtonId;
        }
        return 0u;
    }

    static void OnPointer(void* ctx, const PointerEvent& ev) {
        auto& h = *static_cast<C14UiHarness*>(ctx);
        ++h.pointerCalls;
        if (ev.kind == EventKind::MouseMove || ev.kind == EventKind::TouchMove) {
            ++h.moveCalls;
        } else if (ev.kind == EventKind::Cancel) {
            ++h.cancelCalls;
        } else if (ev.kind == EventKind::Up && ev.target != 0u && ev.clickEligible) {
            ++h.clickCalls;
            h.lastClickedTarget = ev.target;
        }
    }

    static bool EmitUi(void* ctx, const PointerEvent& ev, UiCommandRecord& out) {
        auto& h = *static_cast<C14UiHarness*>(ctx);
        if (ev.kind == EventKind::Up && ev.target != 0u && ev.clickEligible) {
            out.target = ev.target;
            out.commandId = (ev.target == h.primaryButtonId) ? h.primaryCommandId : h.secondaryCommandId;
            out.arg0 = static_cast<int64_t>(ev.pointer);
            out.arg1 = static_cast<int64_t>(ev.code);
            ++h.uiEmitCount;
            return true;
        }
        return false;
    }

    RouteHooks Hooks(void (*rec)(void*, const RawEvent&) = nullptr) {
        return {this, Hit, OnPointer, rec, EmitUi};
    }
};

#if defined(__GNUC__) || defined(__clang__)
__attribute__((noinline))
#endif
uint64_t TestC14_CE1_CustomBindingsAndEmpty(AllocatorContext alloc) {
    uint64_t hash = UINT64_C(0xC1400001);
    // CE-1: Replace ALL action IDs, binding IDs, control codes, and pause key;
    // click arbitrary UI button -> 1 UI command & 0 gameplay edges; blank area -> caller mapping only.
    constexpr ActionId kCustomWalk = 0xA001ULL;
    constexpr ActionId kCustomDash = 0xA002ULL;
    constexpr ActionId kCustomPause = 0xA003ULL;
    constexpr ActionId kCustomAim = 0xA004ULL;
    const ActionDef defs[4] = {
        {kCustomWalk, ActionValueType::Axis2D, AggregateMode::SumClamp, 0u},
        {kCustomDash, ActionValueType::Button, AggregateMode::MaxMagnitude, 2u},
        {kCustomPause, ActionValueType::Button, AggregateMode::MaxMagnitude, 0u},
        {kCustomAim, ActionValueType::Pointer, AggregateMode::LastChanged, 0u},
    };
    const InputBinding binds[4] = {
        {9001u, kCustomWalk, DeviceKind::Keyboard, 'L', 'H', 'K', 'J'},
        {9002u, kCustomDash, DeviceKind::Keyboard, 'F'},
        {9003u, kCustomPause, DeviceKind::Keyboard, 'M'},
        {9004u, kCustomAim, DeviceKind::Mouse, 1u},
    };
    ActionMap customMap;
    NOVA_CHECK(customMap.Load(alloc, {defs, 4}, {binds, 4}));

    C14UiHarness ui{};
    ui.primaryButtonId = 0xBEEF7777ULL;
    ui.primaryCommandId = 7771u;
    InputRouter router;
    NOVA_CHECK(router.Initialize(alloc, kScope, customMap, InputSource::Live, 64, ui.Hooks()));
    NOVA_CHECK(router.SetSurface(MakeScreen(1)));
    const DeviceId kb = NOVA_GET(router.Connect(DeviceKind::Keyboard, 10));
    const DeviceId mouse = NOVA_GET(router.Connect(DeviceKind::Mouse, 20));

    // Click arbitrary UI button (design {30, 30} -> host {160, 60} under 1000x600 Letterbox of 400x300).
    NOVA_CHECK(router.Collect({mouse, EventKind::Down, 1u, {160.0f, 60.0f}}, 30));
    NOVA_CHECK(router.Collect({mouse, EventKind::Up, 1u, {160.0f, 60.0f}}, 40));
    const ActionFrame* f1 = NOVA_GET(router.Step(1));
    AssertFrameInvariants(*f1, customMap);
    NOVA_CHECK(f1->Edges().IsEmpty() && !FindAction(f1, kCustomAim).held && !FindAction(f1, kCustomDash).held);
    NOVA_CHECK(router.PublishedUiCommands().Size() == 1u);
    NOVA_CHECK(router.PublishedUiCommands()[0].commandId == 7771u &&
               router.PublishedUiCommands()[0].target == 0xBEEF7777ULL);
    hash = HashFrame(hash, *f1);

    // Operate on blank area + custom keys + custom pause key ('M'): old default keys ('D','P',Space) do NOTHING.
    NOVA_CHECK(router.Collect({kb, EventKind::Down, 'D'}, 50));
    NOVA_CHECK(router.Collect({kb, EventKind::Down, 'P'}, 51));
    NOVA_CHECK(router.Collect({kb, EventKind::Down, 'L'}, 52));
    NOVA_CHECK(router.Collect({kb, EventKind::Down, 'M'}, 53));
    NOVA_CHECK(router.Collect({mouse, EventKind::Down, 1u, {500.0f, 300.0f}}, 54));
    const ActionFrame* f2 = NOVA_GET(router.Step(2));
    AssertFrameInvariants(*f2, customMap);
    NOVA_CHECK(router.PublishedUiCommands().IsEmpty());
    NOVA_CHECK(FindAction(f2, kCustomWalk).x == 32767 && FindAction(f2, kCustomPause).justPressed &&
               FindAction(f2, kCustomAim).held);
    hash = HashFrame(hash, *f2);

    // Explicit empty mapping retains generic UI routing with 0 gameplay actions.
    ActionMap emptyMap;
    NOVA_CHECK(emptyMap.LoadEmpty(alloc) && emptyMap.IsExplicitEmpty() && emptyMap.Actions().IsEmpty());
    C14UiHarness genericUi{};
    InputRouter generic;
    NOVA_CHECK(generic.Initialize(alloc, kScope, emptyMap, InputSource::Live, 32, genericUi.Hooks()));
    NOVA_CHECK(generic.SetSurface(MakeScreen(1)));
    const DeviceId gm = NOVA_GET(generic.Connect(DeviceKind::Mouse, 1));
    NOVA_CHECK(generic.Collect({gm, EventKind::Down, 1u, {160.0f, 60.0f}}, 2));
    NOVA_CHECK(generic.Collect({gm, EventKind::Up, 1u, {160.0f, 60.0f}}, 3));
    const ActionFrame* gf1 = NOVA_GET(generic.Step(1));
    NOVA_CHECK(gf1->Actions().IsEmpty() && gf1->Edges().IsEmpty());
    NOVA_CHECK(generic.PublishedUiCommands().Size() == 1u &&
               generic.PublishedUiCommands()[0].commandId == genericUi.primaryCommandId);
    return hash;
}

#if defined(__GNUC__) || defined(__clang__)
__attribute__((noinline))
#endif
uint64_t TestC14_CE2_CaptureCancelAndRecovery(AllocatorContext alloc) {
    uint64_t hash = UINT64_C(0xC1400002);
    ActionMap map = BuildRichMapping(alloc);

    // Helper lambda to run a clean post-recovery click and verify it hits EXACTLY once.
    auto verifyFreshClickOnce = [](InputRouter& router, DeviceId dev, C14UiHarness& ui, uint64_t& us,
                                   uint64_t expectedTarget, Vec2 hostPt) {
        const uint32_t beforeClicks = ui.clickCalls;
        NOVA_CHECK(router.Collect({dev, EventKind::Down, 1u, hostPt}, us++));
        NOVA_CHECK(router.Collect({dev, EventKind::Up, 1u, hostPt}, us++));
        NOVA_CHECK(router.Pump());
        NOVA_CHECK(ui.clickCalls == beforeClicks + 1u && ui.lastClickedTarget == expectedTarget);
    };

    // Round 1: Drag out and drag back in (no Pump in between -> RawQueue must preserve intermediate Move)
    // + secondary button release + black bar no-capture + reentrancy guard.
    {
        C14UiHarness ui{};
        InputRouter router;
        NOVA_CHECK(router.Initialize(alloc, kScope, map, InputSource::Live, 64, ui.Hooks()));
        NOVA_CHECK(router.SetSurface(MakeScreen(1)));
        const DeviceId mouse = NOVA_GET(router.Connect(DeviceKind::Mouse, 1));
        uint64_t us = 10;

        // Black bar (Letterbox left bar x=20 < 100): zero capture, zero hitTest, zero pointer notify!
        const uint32_t hitsBeforeBar = ui.hitCalls;
        const uint32_t ptrsBeforeBar = ui.pointerCalls;
        NOVA_CHECK(router.Collect({mouse, EventKind::Down, 1u, {20.0f, 150.0f}}, us++));
        NOVA_CHECK(router.Collect({mouse, EventKind::Up, 1u, {20.0f, 150.0f}}, us++));
        NOVA_CHECK(router.Pump() && router.CaptureCount() == 0u);
        NOVA_CHECK(ui.hitCalls == hitsBeforeBar && ui.pointerCalls == ptrsBeforeBar);

        // Hover moves STILL coalesce when no pointer is pressed.
        NOVA_CHECK(router.Collect({mouse, EventKind::MouseMove, 0u, {160.0f, 60.0f}}, us++));
        NOVA_CHECK(router.Collect({mouse, EventKind::MouseMove, 0u, {162.0f, 62.0f}}, us++));
        NOVA_CHECK(router.Stats().coalesced == 1u && router.Pump());

        // Drag out and drag back in WITHOUT pumping in between: RawQueue preserves both Moves -> 0 clicks!
        ui.moveCalls = 0u;
        NOVA_CHECK(router.Collect({mouse, EventKind::Down, 1u, {160.0f, 60.0f}}, us++));
        NOVA_CHECK(router.Collect({mouse, EventKind::MouseMove, 0u, {500.0f, 300.0f}}, us++)); // Outside button
        NOVA_CHECK(router.Collect({mouse, EventKind::MouseMove, 0u, {160.0f, 60.0f}}, us++));  // Back inside
        // Secondary button Down + Up while primary is captured must NOT terminate or click primary capture!
        NOVA_CHECK(router.Collect({mouse, EventKind::Down, 2u, {160.0f, 60.0f}}, us++));
        NOVA_CHECK(router.Collect({mouse, EventKind::Up, 2u, {160.0f, 60.0f}}, us++));
        NOVA_CHECK(router.Pump() && router.CaptureCount() == 1u && ui.moveCalls == 2u && ui.clickCalls == 0u);
        NOVA_CHECK(router.Collect({mouse, EventKind::Up, 1u, {160.0f, 60.0f}}, us++) && router.Pump());
        NOVA_CHECK(router.CaptureCount() == 0u && ui.clickCalls == 0u);

        // Reentrancy guard inside callback.
        ui.reenterRouter = &router;
        NOVA_CHECK(router.Collect({mouse, EventKind::MouseMove, 0u, {160.0f, 60.0f}}, us++) && router.Pump());
        NOVA_CHECK(ui.reenterRejected);
        ui.reenterRouter = nullptr;

        // Post-recovery first fresh click hits ONCE.
        verifyFreshClickOnce(router, mouse, ui, us, ui.primaryButtonId, {160.0f, 60.0f});
        hash = HashWord(hash, ui.clickCalls);
    }

    // Round 2..7: FocusLost, Rotation (SetSurface), Locale switch (CancelAllCaptures), Device loss (Disconnect),
    // Same-depth window replacement (CancelTarget + target ID swap), Early capture loss (CancelCapture).
    {
        C14UiHarness ui{};
        InputRouter router;
        NOVA_CHECK(router.Initialize(alloc, kScope, map, InputSource::Live, 64, ui.Hooks()));
        NOVA_CHECK(router.SetSurface(MakeScreen(1, 1000, 600)));
        DeviceId mouse = NOVA_GET(router.Connect(DeviceKind::Mouse, 1));
        uint64_t us = 100;

        // 2) Focus loss: 1 cancel, duplicate Cancel/Up -> 0 clicks, fresh click hits once.
        NOVA_CHECK(router.Collect({mouse, EventKind::Down, 1u, {160.0f, 60.0f}}, us++) && router.Pump());
        NOVA_CHECK(router.OnFocusLost(us++));
        NOVA_CHECK(ui.cancelCalls == 1u && router.CaptureCount() == 0u);
        NOVA_CHECK(router.Collect({mouse, EventKind::Cancel, 1u, {160.0f, 60.0f}}, us++));
        NOVA_CHECK(router.Collect({mouse, EventKind::Up, 1u, {160.0f, 60.0f}}, us++) && router.Pump());
        NOVA_CHECK(ui.cancelCalls == 1u && ui.clickCalls == 0u);
        verifyFreshClickOnce(router, mouse, ui, us, ui.primaryButtonId, {160.0f, 60.0f});

        // 3) Rotation / surface change (1000x600 -> 600x1000 rev 2): 1 cancel, stale Up -> 0 clicks, fresh click hits once.
        ui.cancelCalls = 0u;
        ui.clickCalls = 0u;
        NOVA_CHECK(router.Collect({mouse, EventKind::Down, 1u, {160.0f, 60.0f}}, us++) && router.Pump());
        NOVA_CHECK(router.SetSurface(MakeScreen(2, 600, 1000)));
        NOVA_CHECK(ui.cancelCalls == 1u && router.CaptureCount() == 0u);
        // Under 600x1000 Letterbox of 400x300: scale=1.5, offset={0, 275}; design {30, 30} => host {45, 320}.
        NOVA_CHECK(router.Collect({mouse, EventKind::Up, 1u, {45.0f, 320.0f}}, us++) && router.Pump());
        NOVA_CHECK(ui.clickCalls == 0u);
        verifyFreshClickOnce(router, mouse, ui, us, ui.primaryButtonId, {45.0f, 320.0f});
        NOVA_CHECK(router.SetSurface(MakeScreen(3, 1000, 600)));

        // 4) Locale switch (CancelAllCaptures): 1 cancel, stale Up -> 0 clicks, fresh click hits once.
        ui.cancelCalls = 0u;
        ui.clickCalls = 0u;
        NOVA_CHECK(router.Collect({mouse, EventKind::Down, 1u, {160.0f, 60.0f}}, us++) && router.Pump());
        NOVA_CHECK(router.CancelAllCaptures(true) && router.CancelAllCaptures(true));
        NOVA_CHECK(ui.cancelCalls == 1u && router.CaptureCount() == 0u);
        NOVA_CHECK(router.Collect({mouse, EventKind::Up, 1u, {160.0f, 60.0f}}, us++) && router.Pump());
        NOVA_CHECK(ui.clickCalls == 0u);
        verifyFreshClickOnce(router, mouse, ui, us, ui.primaryButtonId, {160.0f, 60.0f});

        // 5) Device loss: Disconnect cancels once, old DeviceId rejected (InvalidHandle), new device clicks once.
        ui.cancelCalls = 0u;
        ui.clickCalls = 0u;
        const DeviceId oldMouse = mouse;
        NOVA_CHECK(router.Collect({oldMouse, EventKind::Down, 1u, {160.0f, 60.0f}}, us++) && router.Pump());
        NOVA_CHECK(router.Collect({oldMouse, EventKind::Disconnect}, us++));
        NOVA_CHECK(ui.cancelCalls == 1u && router.CaptureCount() == 0u);
        NOVA_CHECK(router.Collect({oldMouse, EventKind::Up, 1u, {160.0f, 60.0f}}, us++).Code() ==
                   ErrorCode::InvalidHandle);
        mouse = NOVA_GET(router.Connect(DeviceKind::Mouse, us++));
        NOVA_CHECK(mouse.index == oldMouse.index && mouse.generation == oldMouse.generation + 1u);
        verifyFreshClickOnce(router, mouse, ui, us, ui.primaryButtonId, {160.0f, 60.0f});

        // 6) Same-depth window replacement: CancelTarget(old) + swap primaryButtonId -> stale Up 0 clicks, fresh click hits new!
        ui.cancelCalls = 0u;
        ui.clickCalls = 0u;
        const uint64_t oldWindowBtn = ui.primaryButtonId;
        const uint64_t newWindowBtn = 0xCAFE9999ULL;
        NOVA_CHECK(router.Collect({mouse, EventKind::Down, 1u, {160.0f, 60.0f}}, us++) && router.Pump());
        NOVA_CHECK(router.CancelTarget(oldWindowBtn) && router.CancelTarget(oldWindowBtn));
        ui.primaryButtonId = newWindowBtn;
        NOVA_CHECK(ui.cancelCalls == 1u && router.CaptureCount() == 0u);
        NOVA_CHECK(router.Collect({mouse, EventKind::Up, 1u, {160.0f, 60.0f}}, us++) && router.Pump());
        NOVA_CHECK(ui.clickCalls == 0u);
        verifyFreshClickOnce(router, mouse, ui, us, newWindowBtn, {160.0f, 60.0f});

        // 7) Early capture loss (CancelCapture): 1 cancel, repeat CancelCapture/Up 0 clicks, fresh click hits once.
        ui.cancelCalls = 0u;
        ui.clickCalls = 0u;
        NOVA_CHECK(router.Collect({mouse, EventKind::Down, 1u, {160.0f, 60.0f}}, us++) && router.Pump());
        NOVA_CHECK(router.CancelCapture(mouse, 0u) && router.CancelCapture(mouse, 0u));
        NOVA_CHECK(ui.cancelCalls == 1u && router.CaptureCount() == 0u);
        NOVA_CHECK(router.Collect({mouse, EventKind::Up, 1u, {160.0f, 60.0f}}, us++) && router.Pump());
        NOVA_CHECK(ui.clickCalls == 0u);
        verifyFreshClickOnce(router, mouse, ui, us, newWindowBtn, {160.0f, 60.0f});
        hash = HashWord(hash, ui.clickCalls);
    }

    // Multi-touch: 2nd finger on SAME target cancels click eligibility on that target (no fallback when 2nd lifts),
    // while finger 3 on independent target keeps click eligibility and is unaffected by canceling finger 1!
    {
        C14UiHarness ui{};
        InputRouter router;
        NOVA_CHECK(router.Initialize(alloc, kScope, map, InputSource::Live, 64, ui.Hooks()));
        NOVA_CHECK(router.SetSurface(MakeScreen(1, 1000, 600)));
        const DeviceId touch = NOVA_GET(router.Connect(DeviceKind::Touch, 1));
        uint64_t us = 10;

        // Finger 1 & 2 on primaryButton (host {160,60}), Finger 3 on secondaryButton (design {220,30} -> host {540,60}).
        NOVA_CHECK(router.Collect({touch, EventKind::Down, 1u, {160.0f, 60.0f}, 1u}, us++));
        NOVA_CHECK(router.Collect({touch, EventKind::Down, 1u, {170.0f, 65.0f}, 2u}, us++));
        NOVA_CHECK(router.Collect({touch, EventKind::Down, 1u, {540.0f, 60.0f}, 3u}, us++));
        NOVA_CHECK(router.Pump() && router.CaptureCount() == 3u);
        // Cancel finger 1 -> does NOT affect finger 3!
        NOVA_CHECK(router.CancelCapture(touch, 1u) && ui.cancelCalls == 1u && router.CaptureCount() == 2u);
        // Lift finger 2 (was multi-touch on primaryButton) -> 0 clicks (no fallback to click!).
        NOVA_CHECK(router.Collect({touch, EventKind::Up, 1u, {170.0f, 65.0f}, 2u}, us++) && router.Pump());
        NOVA_CHECK(ui.clickCalls == 0u && router.CaptureCount() == 1u);
        // Lift finger 3 (independent region secondaryButton) -> 1 click on secondaryButton!
        NOVA_CHECK(router.Collect({touch, EventKind::Up, 1u, {540.0f, 60.0f}, 3u}, us++) && router.Pump());
        NOVA_CHECK(ui.clickCalls == 1u && ui.lastClickedTarget == ui.secondaryButtonId && router.CaptureCount() == 0u);
        hash = HashWord(hash, ui.lastClickedTarget);
    }
    return hash;
}

#if defined(__GNUC__) || defined(__clang__)
__attribute__((noinline))
#endif
uint64_t TestC14_CE3_Rec05PauseRollbackRetry(AllocatorContext alloc) {
    uint64_t hash = UINT64_C(0xC1400003);
    ActionMap map = BuildRichMapping(alloc);

    // 3A. REC-05 Pause before/during hold + zero-step menu UI + release latch + Down->Up->Down + buffer boundary.
    {
        C14UiHarness ui{};
        InputRouter router;
        NOVA_CHECK(router.Initialize(alloc, kScope, map, InputSource::Live, 64, ui.Hooks()));
        NOVA_CHECK(router.SetSurface(MakeScreen(1, 1000, 600)));
        const DeviceId kb = NOVA_GET(router.Connect(DeviceKind::Keyboard, 1));
        const DeviceId mouse = NOVA_GET(router.Connect(DeviceKind::Mouse, 2));
        uint64_t us = 10;

        // Hold 'D' BEFORE pause.
        NOVA_CHECK(router.Collect({kb, EventKind::Down, 'D'}, us++));
        NOVA_CHECK(FindAction(NOVA_GET(router.Step(1)), kMove).x == 32767);

        // Enter pause (block gameplay actions while keeping menu UI interactive).
        const ActionId gameplayActions[3] = {kJump, kMove, kAim};
        auto pauseCtx = NOVA_GET(router.PushContext({100, ContextBlockMode::BlockLower, {gameplayActions, 3}}));
        // Hold 'A' DURING pause + run 4 zero-step Pumps + click menu UI button during pause!
        NOVA_CHECK(router.Collect({kb, EventKind::Down, 'A'}, us++));
        for (int z = 0; z < 4; ++z) {
            NOVA_CHECK(router.Pump() && router.Tick() == 1u);
        }
        NOVA_CHECK(router.Collect({mouse, EventKind::Down, 1u, {160.0f, 60.0f}}, us++));
        NOVA_CHECK(router.Collect({mouse, EventKind::Up, 1u, {160.0f, 60.0f}}, us++) && router.Pump());
        NOVA_CHECK(ui.clickCalls == 1u);

        // Exit pause while 'D' and 'A' are STILL held -> axis MUST stay 0 until release!
        router.PopContext(pauseCtx);
        const ActionFrame* f2 = NOVA_GET(router.Step(2));
        NOVA_CHECK(FindAction(f2, kMove).x == 0 && !FindAction(f2, kMove).held);
        // Repeat/duplicate Down before Up stays 0!
        NOVA_CHECK(router.Collect({kb, EventKind::Down, 'D', {}, 0, true}, us++));
        NOVA_CHECK(router.Collect({kb, EventKind::Down, 'A', {}, 0, true}, us++));
        const ActionFrame* f3 = NOVA_GET(router.Step(3));
        NOVA_CHECK(FindAction(f3, kMove).x == 0 && !FindAction(f3, kMove).held);

        // Release both, then re-press 'D' -> activates EXACTLY ONCE!
        NOVA_CHECK(router.Collect({kb, EventKind::Up, 'D'}, us++));
        NOVA_CHECK(router.Collect({kb, EventKind::Up, 'A'}, us++));
        NOVA_CHECK(router.Collect({kb, EventKind::Down, 'D'}, us++));
        const ActionFrame* f4 = NOVA_GET(router.Step(4));
        NOVA_CHECK(FindAction(f4, kMove).x == 32767 && FindAction(f4, kMove).justPressed && f4->Edges().Size() == 1u);
        hash = HashFrame(hash, *f4);

        // OnHostSuspend (blur / Alt-Tab) clears digital physical key bits so returning without a keyup
        // never swallows the first fresh keypress, while still ignoring OS key-repeat and keeping
        // analogLatch active for polled gamepad sticks until centered.
        const DeviceId pad = NOVA_GET(router.Connect(DeviceKind::Gamepad, us++));
        NOVA_CHECK(router.Collect({pad, EventKind::Axis, 9u, {0.8f, 0.0f}}, us++));
        NOVA_CHECK(router.OnHostSuspend(us++, true));
        const ActionFrame* f5 = NOVA_GET(router.Step(5));
        NOVA_CHECK(!FindAction(f5, kMove).held && FindAction(f5, kMove).x == 0);
        NOVA_CHECK(!FindAction(f5, kThrottle).held && FindAction(f5, kThrottle).x == 0);
        // OS repeat is still ignored; polled gamepad stick outside deadzone remains analog-latched.
        NOVA_CHECK(router.Collect({kb, EventKind::Down, 'D', {}, 0, true}, us++));
        NOVA_CHECK(router.Collect({pad, EventKind::Axis, 9u, {0.75f, 0.0f}}, us++));
        const ActionFrame* f6 = NOVA_GET(router.Step(6));
        NOVA_CHECK(!FindAction(f6, kMove).held && !FindAction(f6, kThrottle).held);
        // Fresh non-repeat Down('D') fires immediately on first press (NO Alt-Tab swallow!);
        // gamepad releases analogLatch once centered inside inner deadzone (<= 0.1).
        NOVA_CHECK(router.Collect({kb, EventKind::Down, 'D'}, us++));
        NOVA_CHECK(router.Collect({pad, EventKind::Axis, 9u, {0.05f, 0.0f}}, us++));
        NOVA_CHECK(router.Collect({pad, EventKind::Axis, 9u, {0.75f, 0.0f}}, us++));
        const ActionFrame* f7 = NOVA_GET(router.Step(7));
        NOVA_CHECK(FindAction(f7, kMove).justPressed && FindAction(f7, kMove).x == 32767);
        NOVA_CHECK(FindAction(f7, kThrottle).justPressed && FindAction(f7, kThrottle).held);
        NOVA_CHECK(router.Collect({kb, EventKind::Up, 'D'}, us++));
        NOVA_CHECK(router.Collect({pad, EventKind::Axis, 9u, {0.0f, 0.0f}}, us++));
        NOVA_CHECK(router.Step(8));

        // Same-tick Down -> Up -> Down keeps BOTH Press edges and final held == true.
        NOVA_CHECK(router.Collect({kb, EventKind::Down, 32}, us++));
        NOVA_CHECK(router.Collect({kb, EventKind::Up, 32}, us++));
        NOVA_CHECK(router.Collect({kb, EventKind::Down, 32}, us++));
        const ActionFrame* f9 = NOVA_GET(router.Step(9));
        NOVA_CHECK(FindAction(f9, kJump).held && f9->Edges().Size() == 3u &&
                   f9->Edges()[0].kind == EdgeKind::Press && f9->Edges()[1].kind == EdgeKind::Release &&
                   f9->Edges()[2].kind == EdgeKind::Press);
        hash = HashFrame(hash, *f9);

        // Buffer boundary (kJump bufferTicks = 4: ticks 9,10,11,12 buffered; tick 12 last-tick consume; tick 13 expired).
        NOVA_CHECK(router.Collect({kb, EventKind::Up, 32}, us++));
        NOVA_CHECK(FindAction(NOVA_GET(router.Step(10)), kJump).buffered);
        NOVA_CHECK(FindAction(NOVA_GET(router.Step(11)), kJump).buffered);
        NOVA_CHECK(FindAction(NOVA_GET(router.Step(12)), kJump).buffered);
        NOVA_CHECK(router.ConsumeBuffered(kJump) && !router.ConsumeBuffered(kJump)); // Last tick N succeeds!
        NOVA_CHECK(!FindAction(NOVA_GET(router.Step(13)), kJump).buffered);         // Next tick N+1 expired!

        // Cancel immediately clears active buffer.
        NOVA_CHECK(router.Collect({kb, EventKind::Down, 32}, us++));
        NOVA_CHECK(FindAction(NOVA_GET(router.Step(14)), kJump).buffered);
        NOVA_CHECK(router.OnFocusLost(us++));
        NOVA_CHECK(!FindAction(NOVA_GET(router.Step(15)), kJump).buffered && !router.ConsumeBuffered(kJump));
    }

    // 3B. Fixed-step candidate rollback/retry vs no-failure control (bit-for-bit identical, 0 duplicate UI hit-test!).
    {
        C14UiHarness ctrlUi{};
        C14UiHarness failUi{};
        InputRouter ctrl;
        InputRouter faulty;
        NOVA_CHECK(ctrl.Initialize(alloc, kScope, map, InputSource::Live, 64, ctrlUi.Hooks()));
        NOVA_CHECK(faulty.Initialize(alloc, kScope, map, InputSource::Live, 64, failUi.Hooks()));
        NOVA_CHECK(ctrl.SetSurface(MakeScreen(1)) && faulty.SetSurface(MakeScreen(1)));

        const DeviceId cKb = NOVA_GET(ctrl.Connect(DeviceKind::Keyboard, 1));
        const DeviceId cMouse = NOVA_GET(ctrl.Connect(DeviceKind::Mouse, 2));
        const DeviceId fKb = NOVA_GET(faulty.Connect(DeviceKind::Keyboard, 1));
        const DeviceId fMouse = NOVA_GET(faulty.Connect(DeviceKind::Mouse, 2));

        // Tick 1: identical baseline commit.
        NOVA_CHECK(ctrl.Collect({cKb, EventKind::Down, 'D'}, 10) && faulty.Collect({fKb, EventKind::Down, 'D'}, 10));
        const ActionFrame* c1 = NOVA_GET(ctrl.Step(1));
        const ActionFrame* f1 = NOVA_GET(faulty.Step(1));
        AssertFramesEqual(*c1, *f1);

        // Tick 2 input: Jump press (buffered) + UI button click (emits UiCommandRecord).
        auto feedTick2 = [](InputRouter& r, DeviceId kb, DeviceId mouse) {
            NOVA_CHECK(r.Collect({kb, EventKind::Down, 32}, 20));
            NOVA_CHECK(r.Collect({mouse, EventKind::Down, 1u, {160.0f, 60.0f}}, 21));
            NOVA_CHECK(r.Collect({mouse, EventKind::Up, 1u, {160.0f, 60.0f}}, 22));
        };
        feedTick2(ctrl, cKb, cMouse);
        feedTick2(faulty, fKb, fMouse);

        // Control executes tick 2 normally without failure.
        const ActionFrame* c2Cand = NOVA_GET(ctrl.BeginStep(2));
        NOVA_CHECK(FindAction(c2Cand, kJump).buffered && ctrl.ConsumeBuffered(kJump));
        UiCommandRecord cCmd{};
        NOVA_CHECK(ctrl.ConsumeNextUiCommand(cCmd) && cCmd.commandId == ctrlUi.primaryCommandId);
        const ActionFrame* c2Pub = NOVA_GET(ctrl.CommitStep(2));

        // Faulty executes tick 2, consumes buffer + UI command, receives late tick-3 input, then FAILS (RollbackStep)!
        const ActionFrame* f2First = NOVA_GET(faulty.BeginStep(2));
        AssertFramesEqual(*c2Cand, *f2First);
        NOVA_CHECK(faulty.Tick() == 1u && faulty.PublishedFrame()->Tick() == 1u);
        NOVA_CHECK(faulty.ConsumeBuffered(kJump) && !faulty.ConsumeBuffered(kJump));
        UiCommandRecord fCmd{};
        NOVA_CHECK(faulty.ConsumeNextUiCommand(fCmd) && fCmd == cCmd && !faulty.ConsumeNextUiCommand(fCmd));
        const uint32_t hitsAfterFirst = failUi.hitCalls;
        const uint32_t ptrsAfterFirst = failUi.pointerCalls;
        // Late tick-3 input arrives while tick-2 candidate is open -> isolated!
        NOVA_CHECK(faulty.Collect({fKb, EventKind::Up, 'D'}, 30));
        NOVA_CHECK(faulty.Metrics().lateEvents == 1u);
        // Inject failure & rollback!
        NOVA_CHECK(faulty.RollbackStep(2));
        NOVA_CHECK(faulty.Tick() == 1u && faulty.Phase() == StepPhase::RollbackPendingRetry);
        NOVA_CHECK(faulty.PublishedFrame()->Tick() == 1u);
        NOVA_CHECK(faulty.Pump().Code() == ErrorCode::InvalidState); // Cannot pump future input into retry candidate!

        // Retry tick 2 on faulty: NO re-hit-test, NO duplicate pointer callbacks, restored buffer & UI cursor!
        const ActionFrame* f2Retry = NOVA_GET(faulty.BeginStep(2));
        NOVA_CHECK(failUi.hitCalls == hitsAfterFirst && failUi.pointerCalls == ptrsAfterFirst);
        AssertFramesEqual(*c2Cand, *f2Retry);
        NOVA_CHECK(faulty.ConsumeBuffered(kJump) && !faulty.ConsumeBuffered(kJump));
        UiCommandRecord fCmdRetry{};
        NOVA_CHECK(faulty.ConsumeNextUiCommand(fCmdRetry) && fCmdRetry == cCmd &&
                   !faulty.ConsumeNextUiCommand(fCmdRetry));
        const ActionFrame* f2Pub = NOVA_GET(faulty.CommitStep(2));
        AssertFramesEqual(*c2Pub, *f2Pub);
        NOVA_CHECK(faulty.PublishedUiCommands().Size() == 1u && ctrl.PublishedUiCommands().Size() == 1u &&
                   faulty.PublishedUiCommands()[0] == ctrl.PublishedUiCommands()[0]);
        hash = HashFrame(hash, *f2Pub);

        // Tick 3: control receives the same 'D' Up; both match bit-for-bit on ticks 3..5!
        NOVA_CHECK(ctrl.Collect({cKb, EventKind::Up, 'D'}, 30));
        for (uint64_t t = 3; t <= 5; ++t) {
            if (t == 4) {
                NOVA_CHECK(ctrl.Collect({cKb, EventKind::Up, 32}, 40) &&
                           faulty.Collect({fKb, EventKind::Up, 32}, 40));
            }
            const ActionFrame* cp = NOVA_GET(ctrl.Step(t));
            const ActionFrame* fp = NOVA_GET(faulty.Step(t));
            AssertFramesEqual(*cp, *fp);
            hash = HashFrame(hash, *fp);
        }

        // DiscardCandidate cleanly aborts a rolled-back candidate on world switch/cancel.
        NOVA_CHECK(faulty.Collect({fKb, EventKind::Down, 32}, 60));
        NOVA_CHECK(faulty.BeginStep(6));
        NOVA_CHECK(faulty.RollbackStep(6));
        NOVA_CHECK(faulty.DiscardCandidate() && faulty.Phase() == StepPhase::Idle && faulty.Tick() == 5u);
    }
    return hash;
}

#if defined(__GNUC__) || defined(__clang__)
__attribute__((noinline))
#endif
uint64_t TestC14_CE4_OverflowClockAndWrap(AllocatorContext alloc) {
    uint64_t hash = UINT64_C(0xC1400004);
    ActionMap map = BuildRichMapping(alloc);

    // 4A. Capacity 2 ring + 3 non-coalescable events -> 3 dropped + 1 Resync, cancels holds/captures/buffers,
    // next complete press+release recovers cleanly.
    {
        C14UiHarness ui{};
        InputRouter router;
        NOVA_CHECK(router.Initialize(alloc, kScope, map, InputSource::Live, 2, ui.Hooks()));
        NOVA_CHECK(router.SetSurface(MakeScreen(1)));
        const DeviceId kb = NOVA_GET(router.Connect(DeviceKind::Keyboard, 1));
        const DeviceId mouse = NOVA_GET(router.Connect(DeviceKind::Mouse, 2));
        NOVA_CHECK(router.Collect({kb, EventKind::Down, 32}, 3));
        NOVA_CHECK(router.Collect({mouse, EventKind::Down, 1u, {160.0f, 60.0f}}, 4));
        NOVA_CHECK(FindAction(NOVA_GET(router.Step(1)), kJump).held && router.CaptureCount() == 1u);

        NOVA_CHECK(router.Collect({kb, EventKind::Down, 'W'}, 5));
        NOVA_CHECK(router.Collect({kb, EventKind::Down, 'D'}, 6));
        NOVA_CHECK(router.Collect({kb, EventKind::Up, 32}, 7).Code() == ErrorCode::OutOfCapacity);
        const QueueStats st = router.Stats();
        NOVA_CHECK(st.dropped == 3u && st.resyncs == 1u && st.overflows == 1u);
        NOVA_CHECK(router.CaptureCount() == 0u && ui.cancelCalls == 1u);
        const ActionFrame* f2 = NOVA_GET(router.Step(2));
        NOVA_CHECK(!FindAction(f2, kJump).held && !FindAction(f2, kJump).buffered && !FindAction(f2, kMove).held);
        // Complete press + release recovers cleanly.
        NOVA_CHECK(router.Collect({kb, EventKind::Down, 32}, 8) && router.Collect({kb, EventKind::Up, 32}, 9));
        const ActionFrame* f3 = NOVA_GET(router.Step(3));
        NOVA_CHECK(f3->Edges().Size() == 2u && f3->Edges()[0].kind == EdgeKind::Press &&
                   f3->Edges()[1].kind == EdgeKind::Release);
        hash = HashFrame(hash, *f3);
    }

    // 4B. 4097th edge overflow WITH trailing queued event -> zero partial commit on published, clean recovery!
    {
        InputRouter router;
        NOVA_CHECK(router.Initialize(alloc, kScope, map, InputSource::Live, 64));
        const DeviceId kb = NOVA_GET(router.Connect(DeviceKind::Keyboard, 1));
        NOVA_CHECK(router.Collect({kb, EventKind::Down, 32}, 2));
        NOVA_CHECK(FindAction(NOVA_GET(router.Step(1)), kJump).held);
        for (uint32_t i = 0; i < 4096u; ++i) {
            const EventKind ek = (i % 2u == 0u) ? EventKind::Up : EventKind::Down;
            NOVA_CHECK(router.Collect({kb, ek, 32}, 10u + i) && router.Pump());
        }
        // Push 4097th edge + a trailing event ('D' Down) in the same batch: neither may partially commit!
        NOVA_CHECK(router.Collect({kb, EventKind::Up, 32}, 5000u));
        NOVA_CHECK(router.Collect({kb, EventKind::Down, 'D'}, 5001u));
        NOVA_CHECK(router.Step(2).Code() == ErrorCode::OutOfCapacity);
        NOVA_CHECK(router.Tick() == 1u); // Published frame untouched!
        NOVA_CHECK(router.Metrics().edgeOverflowResyncs == 1u && router.Stats().resyncs == 1u);
        const ActionFrame* recovered = NOVA_GET(router.Step(2));
        NOVA_CHECK(!FindAction(recovered, kJump).held && !FindAction(recovered, kMove).held);
        // Next complete press + release recovers cleanly.
        NOVA_CHECK(router.Collect({kb, EventKind::Down, 'D'}, 5010u) &&
                   router.Collect({kb, EventKind::Up, 'D'}, 5011u));
        const ActionFrame* f3 = NOVA_GET(router.Step(3));
        NOVA_CHECK(f3->Edges().Size() == 2u && f3->Edges()[0].kind == EdgeKind::Press &&
                   f3->Edges()[1].kind == EdgeKind::Release);
        hash = HashFrame(hash, *f3);
    }

    // 4C. Clock rollback + 64-bit hi/lo microsecond wrap across 2^32 boundary.
    {
        TraceSink sink(alloc, true);
        InputRouter router;
        NOVA_CHECK(router.Initialize(alloc, kScope, map, InputSource::Live, 32, sink.Hooks(true)));
        const uint64_t t0 = ComposeHostUs(0u, 0xFFFFFFF0u);
        const uint64_t t1 = ComposeHostUs(0u, 0xFFFFFFFFu);
        const uint64_t t2 = ComposeHostUs(1u, 0x00000010u);
        const uint64_t t3 = ComposeHostUs(1u, 0x00000100u);
        const uint64_t tBack = ComposeHostUs(1u, 0x00000050u); // Clock rollback!
        const uint64_t tResume = ComposeHostUs(1u, 0x00000070u);

        const DeviceId kb = NOVA_GET(router.Connect(DeviceKind::Keyboard, t0));
        NOVA_CHECK(router.Collect({kb, EventKind::Down, 32}, t1));
        NOVA_CHECK(router.Collect({kb, EventKind::Up, 32}, t2));
        NOVA_CHECK(router.Collect({kb, EventKind::Down, 32}, t3));
        NOVA_CHECK(router.Collect({kb, EventKind::Up, 32}, tBack));
        NOVA_CHECK(router.Collect({kb, EventKind::Down, 32}, tResume));
        NOVA_CHECK(router.Step(1));

        NOVA_CHECK(router.Stats().clockResets == 1u);
        NOVA_CHECK(sink.rawCount == 6u);
        NOVA_CHECK(sink.raw.Data()[0].timestampUs == 0u);
        NOVA_CHECK(sink.raw.Data()[1].timestampUs == 15u);
        NOVA_CHECK(sink.raw.Data()[2].timestampUs == 32u);  // Crossed 2^32 monotonically!
        NOVA_CHECK(sink.raw.Data()[3].timestampUs == 272u); // Continued increasing!
        NOVA_CHECK(sink.raw.Data()[4].timestampUs == 272u); // Rollback did not decrease relative time!
        NOVA_CHECK(sink.raw.Data()[5].timestampUs == 304u); // +32 after rollback!
        hash = HashWord(hash, sink.raw.Data()[5].timestampUs);
    }
    return hash;
}

#if defined(__GNUC__) || defined(__clang__)
__attribute__((noinline))
#endif
uint64_t TestC14_CE5_MultiRateReplayAndInjection(AllocatorContext alloc) {
    uint64_t hash = UINT64_C(0xC1400005);
    ActionMap map = BuildRichMapping(alloc);

    struct RateResult {
        uint64_t frameDigests[12]{};
        uint64_t worldStates[12]{};
        uint32_t uiCounts[12]{};
        uint32_t uiCmdIds[12]{};
    };

    auto runRate = [&](uint32_t hz, RateResult& out, Array<RawEvent>* captureRaw, Array<UiCommandRecord>* captureUi,
                       bool perturbTick7) {
        struct Rec {
            C14UiHarness ui{};
            Array<RawEvent>* rawOut = nullptr;
            static void OnRec(void* ctx, const RawEvent& ev) {
                auto& r = *static_cast<Rec*>(ctx);
                if (r.rawOut != nullptr) {
                    NOVA_CHECK(r.rawOut->TryPushBack(ev));
                }
            }
        } rec{};
        rec.rawOut = captureRaw;

        InputRouter router;
        RouteHooks hooks{&rec, C14UiHarness::Hit, C14UiHarness::OnPointer, captureRaw ? Rec::OnRec : nullptr,
                         C14UiHarness::EmitUi};
        NOVA_CHECK(router.Initialize(alloc, kScope, map, InputSource::Live, 128, hooks));
        NOVA_CHECK(router.SetSurface(MakeScreen(1)));

        const DeviceId kb = NOVA_GET(router.Connect(DeviceKind::Keyboard, 1));
        const DeviceId mouse = NOVA_GET(router.Connect(DeviceKind::Mouse, 2));
        const DeviceId touch = NOVA_GET(router.Connect(DeviceKind::Touch, 3));
        const DeviceId pad = NOVA_GET(router.Connect(DeviceKind::Gamepad, 4));

        uint64_t worldPos = 1000u;
        uint64_t us = 100u;
        for (uint64_t tick = 1; tick <= 12; ++tick) {
            if (hz == 120u) {
                // 120 Hz host runs an extra zero-step Pump before each 60 Hz fixed tick.
                NOVA_CHECK(router.Pump());
            }
            // Interleaved keyboard, mouse UI click, dual-touch, chord (W+D), and gamepad disconnect on tick 8.
            if (tick == 1) {
                NOVA_CHECK(router.Collect({kb, EventKind::Down, 'D'}, us += 10));
                NOVA_CHECK(router.Collect({touch, EventKind::Down, 1u, {500.0f, 300.0f}, 11u}, us += 10));
                NOVA_CHECK(router.Collect({touch, EventKind::Down, 1u, {520.0f, 310.0f}, 22u}, us += 10));
            } else if (tick == 2) {
                NOVA_CHECK(router.Collect({kb, EventKind::Down, 'W'}, us += 10));
                NOVA_CHECK(router.Collect({pad, EventKind::Axis, 9u, {0.75f, 0.0f}}, us += 10));
            } else if (tick == 4) {
                NOVA_CHECK(router.Collect({mouse, EventKind::Down, 1u, {160.0f, 60.0f}}, us += 10));
                NOVA_CHECK(router.Collect({mouse, EventKind::Up, 1u, {160.0f, 60.0f}}, us += 10));
                NOVA_CHECK(router.Collect({touch, EventKind::Up, 1u, {500.0f, 300.0f}, 11u}, us += 10));
            } else if (tick == 7) {
                NOVA_CHECK(router.Collect({kb, EventKind::Down, 32u}, us += 10));
                if (perturbTick7) {
                    NOVA_CHECK(router.Collect({kb, EventKind::Down, 'Q'}, us += 10));
                }
            } else if (tick == 8) {
                NOVA_CHECK(router.Collect({pad, EventKind::Disconnect}, us += 10));
                NOVA_CHECK(router.Collect({touch, EventKind::Cancel, 1u, {520.0f, 310.0f}, 22u}, us += 10));
            } else if (tick == 10) {
                NOVA_CHECK(router.Collect({kb, EventKind::Up, 'W'}, us += 10));
                NOVA_CHECK(router.Collect({kb, EventKind::Up, 'D'}, us += 10));
                NOVA_CHECK(router.Collect({kb, EventKind::Up, 32u}, us += 10));
            }
            const ActionFrame* f = NOVA_GET(router.Step(tick));
            AssertFrameInvariants(*f, map);
            const auto uiCmds = router.PublishedUiCommands();
            worldPos = Mix64(worldPos ^ static_cast<uint64_t>(static_cast<uint32_t>(FindAction(f, kMove).x)));
            worldPos = Mix64(worldPos ^ static_cast<uint64_t>(static_cast<uint32_t>(FindAction(f, kMove).y)));
            worldPos = Mix64(worldPos ^ static_cast<uint64_t>(static_cast<uint32_t>(FindAction(f, kThrottle).x)));
            worldPos = Mix64(worldPos ^ static_cast<uint64_t>(uiCmds.Size()));
            if (!uiCmds.IsEmpty()) {
                worldPos = Mix64(worldPos ^ uiCmds[0].commandId);
                if (captureUi != nullptr) {
                    NOVA_CHECK(captureUi->TryPushBack(uiCmds[0]));
                }
            }
            out.frameDigests[tick - 1] = HashFrame(UINT64_C(0x99), *f);
            out.worldStates[tick - 1] = worldPos;
            out.uiCounts[tick - 1] = static_cast<uint32_t>(uiCmds.Size());
            out.uiCmdIds[tick - 1] = uiCmds.IsEmpty() ? 0u : uiCmds[0].commandId;
        }
    };

    Array<RawEvent> rawLog(alloc);
    Array<UiCommandRecord> uiLog(alloc);
    NOVA_CHECK(rawLog.Reserve(128) && uiLog.Reserve(16));
    RateResult r30{}, r60{}, r120{}, rPerturbed{};
    runRate(30u, r30, nullptr, nullptr, false);
    runRate(60u, r60, &rawLog, &uiLog, false);
    runRate(120u, r120, nullptr, nullptr, false);
    runRate(60u, rPerturbed, nullptr, nullptr, true);

    // 30, 60, and 120 Hz MUST produce 0 divergence across all 12 fixed ticks!
    auto findFirstDivergence = [](const RateResult& a, const RateResult& b) -> uint64_t {
        for (uint64_t t = 0; t < 12; ++t) {
            if (a.frameDigests[t] != b.frameDigests[t] || a.worldStates[t] != b.worldStates[t] ||
                a.uiCounts[t] != b.uiCounts[t] || a.uiCmdIds[t] != b.uiCmdIds[t]) {
                return t + 1u;
            }
        }
        return 0u;
    };
    NOVA_CHECK(findFirstDivergence(r30, r60) == 0u);
    NOVA_CHECK(findFirstDivergence(r60, r120) == 0u);
    // Perturbation on tick 7 MUST report exact first divergence == 7!
    NOVA_CHECK(findFirstDivergence(r60, rPerturbed) == 7u);
    hash = HashWord(hash, r60.worldStates[11]);

    // Verify RawReplay & LogicalReplayWithUi match 60 Hz AND reject duplicate seq, cross-world, dual injection!
    {
        C14UiHarness rawUi{};
        InputRouter rawR;
        InputRouter logR;
        NOVA_CHECK(rawR.Initialize(alloc, kScope, map, InputSource::RawReplay, 128, rawUi.Hooks()));
        NOVA_CHECK(logR.Initialize(alloc, kScope, map, InputSource::LogicalReplay, 128));
        NOVA_CHECK(rawR.SetSurface(MakeScreen(1)));

        // Cross-world RawEvent rejected.
        RawEvent wrongWorld = rawLog.Data()[0];
        ++wrongWorld.stamp.scope.world;
        NOVA_CHECK(rawR.ReplayRaw(wrongWorld).Code() == ErrorCode::VersionMismatch);

        size_t idx = 0u;
        for (uint64_t tick = 1; tick <= 12; ++tick) {
            while (idx < rawLog.Size() && rawLog.Data()[idx].stamp.targetTick == tick) {
                NOVA_CHECK(rawR.ReplayRaw(rawLog.Data()[idx]));
                // Duplicate sequence rejected!
                NOVA_CHECK(rawR.ReplayRaw(rawLog.Data()[idx]).Code() == ErrorCode::InvalidArgument);
                ++idx;
            }
            const ActionFrame* rf = NOVA_GET(rawR.Step(tick));
            const auto rUi = rawR.PublishedUiCommands();
            NOVA_CHECK(HashFrame(UINT64_C(0x99), *rf) == r60.frameDigests[tick - 1]);
            NOVA_CHECK(rUi.Size() == r60.uiCounts[tick - 1]);

            // LogicalReplayWithUi: reject cross-world UI command, accept valid, reject dual injection in same tick!
            if (!rUi.IsEmpty()) {
                UiCommandRecord badUi = rUi[0];
                ++badUi.world;
                NOVA_CHECK(logR.ReplayLogicalWithUi(*rf, {&badUi, 1}).Code() == ErrorCode::VersionMismatch);
            }
            NOVA_CHECK(logR.ReplayLogicalWithUi(*rf, rUi));
            NOVA_CHECK(logR.ReplayLogicalWithUi(*rf, rUi).Code() == ErrorCode::InvalidState); // Dual injection!
            const ActionFrame* lf = NOVA_GET(logR.Step(tick));
            AssertFramesEqual(*rf, *lf);
            NOVA_CHECK(logR.PublishedUiCommands().Size() == rUi.Size());
        }
    }

    // Explicit InjectBatch all-or-nothing rejection (wrong world, expired tick, dual injection, out-of-capacity).
    {
        InputRouter inj;
        NOVA_CHECK(inj.Initialize(alloc, kScope, map, InputSource::Live, 3));
        const DeviceId kb = NOVA_GET(inj.Connect(DeviceKind::Keyboard, 1));
        const HostEvent pair[2] = {{kb, EventKind::Down, 32u}, {kb, EventKind::Up, 32u}};
        const uint64_t ts[2] = {2u, 3u};
        const HostEvent quad[4] = {{kb, EventKind::Down, 32u}, {kb, EventKind::Up, 32u}, {kb, EventKind::Down, 32u},
                                   {kb, EventKind::Up, 32u}};
        const uint64_t ts4[4] = {4u, 5u, 6u, 7u};

        InputScope badWorld = kScope;
        ++badWorld.world;
        NOVA_CHECK(inj.InjectBatch(badWorld, 1u, {pair, 2}, {ts, 2}).Code() == ErrorCode::VersionMismatch);
        NOVA_CHECK(inj.InjectBatch(kScope, 2u, {pair, 2}, {ts, 2}).Code() == ErrorCode::VersionMismatch);
        NOVA_CHECK(inj.InjectBatch(kScope, 1u, {quad, 4}, {ts4, 4}).Code() == ErrorCode::OutOfCapacity);
        NOVA_CHECK(inj.Stats().dropped == 0u); // Rejected before touching queue!
        NOVA_CHECK(inj.InjectBatch(kScope, 1u, {pair, 2}, {ts, 2}));
        NOVA_CHECK(inj.InjectBatch(kScope, 1u, {pair, 2}, {ts, 2}).Code() == ErrorCode::AlreadyExists);
        NOVA_CHECK(inj.Step(1));
        // Expired tick 1 rejected (never re-targeted to tick 2!).
        NOVA_CHECK(inj.InjectBatch(kScope, 1u, {pair, 2}, {ts, 2}).Code() == ErrorCode::VersionMismatch);
    }
    return hash;
}

#if defined(__GNUC__) || defined(__clang__)
__attribute__((noinline))
#endif
uint64_t TestC14_CostAndSteadyStateZeroAlloc(HeapAllocator& heap) {
    const AllocatorContext alloc = heap.Context();
    uint64_t hash = UINT64_C(0xC1400006);

    // 200 bindings across 50 actions, 256 raw events/frame steady-state 0 heap allocations!
    Array<ActionDef> defs(alloc);
    Array<InputBinding> binds(alloc);
    NOVA_CHECK(defs.Reserve(50) && binds.Reserve(200));
    for (uint32_t i = 0; i < 50u; ++i) {
        NOVA_CHECK(defs.TryPushBack({i + 1u, ActionValueType::Button, AggregateMode::MaxMagnitude, 2u}));
    }
    for (uint32_t i = 0; i < 200u; ++i) {
        NOVA_CHECK(binds.TryPushBack({i + 1u, (i % 50u) + 1u, DeviceKind::Keyboard, 1000u + i}));
    }
    ActionMap heavyMap;
    NOVA_CHECK(heavyMap.Load(alloc, defs.AsSpan(), binds.AsSpan()));

    InputRouter router;
    NOVA_CHECK(router.Initialize(alloc, kScope, heavyMap, InputSource::Live, 4096));
    NOVA_CHECK(router.SetSurface(MakeScreen(1)));
    const DeviceId kb = NOVA_GET(router.Connect(DeviceKind::Keyboard, 1));
    NOVA_CHECK(router.Step(1)); // Warmup tick.

    const uint64_t allocsBefore = heap.TotalAllocationCount();
    const uint64_t deallocsBefore = heap.TotalDeallocationCount();
    uint64_t us = 100u;
    for (uint64_t tick = 2; tick <= 11; ++tick) {
        for (uint32_t e = 0; e < 256u; ++e) {
            const uint32_t code = 1000u + (e % 200u);
            const EventKind ek = ((tick + e) & 1u) ? EventKind::Down : EventKind::Up;
            NOVA_CHECK(router.Collect({kb, ek, code}, us++));
        }
        const ActionFrame* f = NOVA_GET(router.Step(tick));
        hash = HashWord(hash, static_cast<uint64_t>(f->Edges().Size()));
    }
    NOVA_CHECK(heap.TotalAllocationCount() == allocsBefore);
    NOVA_CHECK(heap.TotalDeallocationCount() == deallocsBefore);

    const RouterMemoryReport mem = router.MemoryReport();
    const RouterMetrics met = router.Metrics();
    NOVA_CHECK(mem.deviceLimit == 16u && mem.padLimit == 4u && mem.captureLimit == 32u && mem.contextLimit == 16u &&
               mem.actionLimit == 64u && mem.bindingLimit == 256u && mem.edgeLimit == 4096u &&
               mem.queueCapacity == 4096u);
    NOVA_CHECK(mem.queueBufferBytes == 4096ULL * sizeof(RawEvent));
    NOVA_CHECK(mem.totalRouterBytes > mem.queueBufferBytes);
    NOVA_CHECK(met.queueHighWater >= 256u && met.bindingsVisited > 0u);
    printf("C14_COST raw_event=%llu queue_bytes=%llu router_state=%llu frame_bytes=%llu total_bytes=%llu "
           "high_water=%u bindings_visited=%llu steady_allocs=0\n",
           static_cast<unsigned long long>(mem.rawEventBytes), static_cast<unsigned long long>(mem.queueBufferBytes),
           static_cast<unsigned long long>(mem.routerStateBytes), static_cast<unsigned long long>(mem.actionFrameBytes),
           static_cast<unsigned long long>(mem.totalRouterBytes), met.queueHighWater,
           static_cast<unsigned long long>(met.bindingsVisited));
    return hash;
}

uint64_t TestC14IndustrialContract(HeapAllocator& heap) {
    const AllocatorContext alloc = heap.Context();
    uint64_t hash = UINT64_C(0x7070707070707007);
    hash = HashWord(hash, TestC14_CE1_CustomBindingsAndEmpty(alloc));
    hash = HashWord(hash, TestC14_CE2_CaptureCancelAndRecovery(alloc));
    hash = HashWord(hash, TestC14_CE3_Rec05PauseRollbackRetry(alloc));
    hash = HashWord(hash, TestC14_CE4_OverflowClockAndWrap(alloc));
    hash = HashWord(hash, TestC14_CE5_MultiRateReplayAndInjection(alloc));
    hash = HashWord(hash, TestC14_CostAndSteadyStateZeroAlloc(heap));
    ++g_groups;
    printf("HARDEN-C14-07 ok hash=%016llx\n", static_cast<unsigned long long>(hash));
    return hash;
}

// ============================================================================
// Group 8: HARDEN-WP05-08
// Full W3C keycodes & modifier bits, EventKind::Wheel, hover pointer,
// concurrent mouse buttons, real multi-touch snapshot & pointercancel recovery,
// allocator-managed ActionFrame::m_edges (<4 KiB), cross-context binding reuse,
// declarative JSON ActionMap loader (with OOM & malformed rejection), SetActionMap.
// ============================================================================
#if defined(__GNUC__) || defined(__clang__)
__attribute__((noinline))
#endif
uint64_t TestWp05FullKeyboardMouseMultitouch(HeapAllocator& heap) {
    const AllocatorContext alloc = heap.Context();
    uint64_t hash = UINT64_C(0x8080808080808008);

    // 8A. Stack safety: ActionFrame::m_edges is allocator-managed (~2.4 KiB instead of ~100 KiB).
    static_assert(sizeof(ActionFrame) < 4096u, "ActionFrame exceeds 4 KiB stack budget");

    // 8B. Declarative JSON ActionMap with cross-context keybinding reuse, W3C codes, modifiers, and OOM/malformed checks.
    const char* kFullProjectJson = R"json({
        "version": 1,
        "actions": [
            {"id": 10, "type": "Axis2D", "aggregate": "SumClamp", "contextGroup": 1},
            {"id": 11, "type": "Button", "bufferTicks": 3, "contextGroup": 1},
            {"id": 12, "type": "Button", "contextGroup": 1},
            {"id": 13, "type": "Button", "contextGroup": 1},
            {"id": 14, "type": "Pointer", "contextGroup": 1},
            {"id": 20, "type": "Button", "contextGroup": 2},
            {"id": 21, "type": "Pointer", "contextGroup": 2}
        ],
        "bindings": [
            {"id": 1, "actionId": 10, "device": "Keyboard", "primary": "KeyD", "negative": "KeyA", "up": "KeyW", "down": "KeyS"},
            {"id": 2, "actionId": 11, "device": "Keyboard", "primary": "Space"},
            {"id": 3, "actionId": 12, "device": "Keyboard", "primary": "KeyP"},
            {"id": 4, "actionId": 13, "device": "Mouse", "primary": "MouseRight"},
            {"id": 5, "actionId": 14, "device": "Mouse", "primary": "MouseLeft"},
            {"id": 6, "actionId": 14, "device": "Touch", "primary": "TouchPrimary"},
            {"id": 7, "actionId": 20, "device": "Keyboard", "primary": "Space"},
            {"id": 8, "actionId": 21, "device": "Mouse", "primary": "MouseLeft"},
            {"id": 9, "actionId": 12, "device": "Keyboard", "primary": "KeyS", "modifiers": ["Ctrl", "Shift"]}
        ]
    })json";

    ActionMap projectMap;
    NOVA_CHECK(projectMap.LoadFromJson(alloc, kFullProjectJson));
    NOVA_CHECK(projectMap.Actions().Size() == 7u && projectMap.Bindings().Size() == 9u);

    // Malformed & OOM JSON loads must fail cleanly and leave projectMap untouched.
    const uint64_t savedRev = projectMap.Revision();
    NOVA_CHECK(projectMap.LoadFromJson(alloc, "").Code() == ErrorCode::InvalidArgument);
    NOVA_CHECK(projectMap.LoadFromJson(alloc, "{").Code() == ErrorCode::InvalidArgument);
    NOVA_CHECK(projectMap.LoadFromJson(alloc, R"({"version":9,"actions":[],"bindings":[]})").Code() ==
               ErrorCode::VersionMismatch);
    NOVA_CHECK(projectMap.LoadFromJson(alloc, R"({"actions":[],"bindings":[]})").Code() ==
               ErrorCode::InvalidArgument);
    NOVA_CHECK(projectMap.LoadFromJson(alloc, R"({"version":1,"actions":[{"id":1,"id":2}],"bindings":[]})").Code() ==
               ErrorCode::DuplicateKey);
    NOVA_CHECK(projectMap.LoadFromJson(alloc, R"({"version":1,"actions":[{"id":1}],"bindings":[{"id":1,"actionId":1,"device":"Keyboard","primary":"BadKey"}]})").Code() ==
               ErrorCode::InvalidArgument);
    NOVA_CHECK(projectMap.LoadFromJson(alloc, R"({"version":1,"actions":[{"id":1}],"bindings":[]})").Code() ==
               ErrorCode::InvalidArgument);
    NOVA_CHECK(projectMap.LoadFromJson(alloc, R"json({"version":1,"actions":[],"bindings":[]} trailing)json").Code() ==
               ErrorCode::InvalidArgument);
    NOVA_CHECK(projectMap.LoadFromJson(alloc, R"({"version":1,"actions":[{"id":1}],"bindings":[{"id":1,"actionId":1,"device":"Keyboard","primary":"KeyA","modifiers":["Shift","Shift","Shift","Shift","Shift","Shift","Shift","Shift","Shift","Shift","Shift","Shift","Shift","Shift","Shift","Shift","Shift"]}]})").Code() ==
               ErrorCode::InvalidArgument);
    for (uint64_t failAt = 0; failAt < 4; ++failAt) {
        const uint64_t activeBefore = heap.ActiveCount();
        {
            FailingAllocator failAlloc(heap, failAt);
            ActionMap tmp;
            NOVA_CHECK(tmp.LoadFromJson(failAlloc.Context(), kFullProjectJson).Code() == ErrorCode::OutOfMemory);
        }
        NOVA_CHECK(heap.ActiveCount() == activeBefore);
    }
    NOVA_CHECK(projectMap.Revision() == savedRev && projectMap.Bindings().Size() == 9u);

    // 8C. Wheel (UI + Game + replay parity), hover pointer, concurrent mouse buttons, real multi-touch + pointercancel,
    // cross-context group blocking, modifiers, and strict zero hot-path allocations.
    struct WheelTrace {
        C14UiHarness ui{};
        uint32_t wheelEvents = 0u;
        uint32_t uiWheelEvents = 0u;
        Vec2 lastWheelDelta{};
        uint8_t lastWheelMods = 0u;
        Array<RawEvent>* rawLog = nullptr;
        static void OnPtr(void* ctx, const PointerEvent& ev) {
            auto& w = *static_cast<WheelTrace*>(ctx);
            C14UiHarness::OnPointer(&w.ui, ev);
            if (ev.kind == EventKind::Wheel) {
                ++w.wheelEvents;
                if (ev.target != 0u) {
                    ++w.uiWheelEvents;
                }
                w.lastWheelDelta = ev.wheelDelta;
                w.lastWheelMods = ev.modifiers;
            }
        }
        static void OnRec(void* ctx, const RawEvent& raw) {
            auto& w = *static_cast<WheelTrace*>(ctx);
            if (w.rawLog != nullptr) {
                NOVA_CHECK(w.rawLog->TryPushBack(raw));
            }
        }
        RouteHooks Hooks(bool rec) {
            return {this, C14UiHarness::Hit, OnPtr, rec ? OnRec : nullptr, C14UiHarness::EmitUi};
        }
    };

    Array<RawEvent> rawLog(alloc);
    NOVA_CHECK(rawLog.Reserve(128));
    WheelTrace liveTrace{};
    liveTrace.rawLog = &rawLog;

    InputRouter live;
    InputRouter rawReplay;
    InputRouter logicalReplay;
    NOVA_CHECK(live.Initialize(alloc, kScope, projectMap, InputSource::Live, 128, liveTrace.Hooks(true)));
    NOVA_CHECK(rawReplay.Initialize(alloc, kScope, projectMap, InputSource::RawReplay, 128, liveTrace.Hooks(false)));
    NOVA_CHECK(logicalReplay.Initialize(alloc, kScope, projectMap, InputSource::LogicalReplay, 128));
    auto screen = MakeScreen(1);
    NOVA_CHECK(live.SetSurface(screen) && rawReplay.SetSurface(screen));

    const DeviceId kb = NOVA_GET(live.Connect(DeviceKind::Keyboard, 1));
    const DeviceId mouse = NOVA_GET(live.Connect(DeviceKind::Mouse, 2));
    const DeviceId touch = NOVA_GET(live.Connect(DeviceKind::Touch, 3));

    const uint64_t allocsBefore = heap.TotalAllocationCount();
    const uint64_t deallocsBefore = heap.TotalDeallocationCount();

    uint64_t us = 10u;
    size_t rawCursor = 0u;
    auto syncAndCompare = [&](uint64_t tick) {
        const ActionFrame* lf = NOVA_GET(live.Step(tick));
        while (rawCursor < rawLog.Size()) {
            NOVA_CHECK(rawReplay.ReplayRaw(rawLog.Data()[rawCursor++]));
        }
        const ActionFrame* rf = NOVA_GET(rawReplay.Step(tick));
        NOVA_CHECK(logicalReplay.ReplayLogical(*lf));
        const ActionFrame* jf = NOVA_GET(logicalReplay.Step(tick));
        AssertFramesEqual(*lf, *rf);
        AssertFramesEqual(*lf, *jf);
        NOVA_CHECK(lf->Modifiers() == rf->Modifiers() && lf->Modifiers() == jf->Modifiers());
        NOVA_CHECK(lf->WheelXQuantized() == rf->WheelXQuantized() && lf->WheelYQuantized() == rf->WheelYQuantized());
        NOVA_CHECK(lf->WheelXQuantized() == jf->WheelXQuantized() && lf->WheelYQuantized() == jf->WheelYQuantized());
        NOVA_CHECK(lf->HasHover() == rf->HasHover() && lf->HoverXQuantized() == rf->HoverXQuantized() &&
                   lf->HoverYQuantized() == rf->HoverYQuantized() && lf->HoverTarget() == rf->HoverTarget());
        NOVA_CHECK(lf->HasHover() == jf->HasHover() && lf->HoverXQuantized() == jf->HoverXQuantized() &&
                   lf->HoverYQuantized() == jf->HoverYQuantized() && lf->HoverTarget() == jf->HoverTarget());
        NOVA_CHECK(lf->Touches().Size() == rf->Touches().Size() && lf->Touches().Size() == jf->Touches().Size());
        for (size_t i = 0; i < lf->Touches().Size(); ++i) {
            NOVA_CHECK(lf->Touches()[i] == rf->Touches()[i] && lf->Touches()[i] == jf->Touches()[i]);
        }
        hash = HashFrame(hash, *lf);
        hash = HashWord(hash, static_cast<uint64_t>(lf->Modifiers()));
        hash = HashWord(hash, static_cast<uint64_t>(static_cast<uint32_t>(lf->WheelYQuantized())));
        hash = HashWord(hash, static_cast<uint64_t>(lf->Touches().Size()));
        return lf;
    };

    // Tick 1: Hover over UI button -> Wheel routes to UI (NOT accumulated in game wheel delta).
    NOVA_CHECK(live.Collect({mouse, EventKind::MouseMove, 0u, {160.0f, 60.0f}}, us += 5));
    NOVA_CHECK(live.Collect({mouse, EventKind::Wheel, ControlCode(PhysicalKey::MouseWheel), {0.0f, 120.0f}, 0u, false,
                             kModShift},
                            us += 5));
    const ActionFrame* t1 = syncAndCompare(1u);
    NOVA_CHECK(t1->HasHover() && t1->HoverTarget() == liveTrace.ui.primaryButtonId);
    NOVA_CHECK(t1->WheelDelta().ApproxEquals({0.0f, 0.0f}));
    NOVA_CHECK(liveTrace.uiWheelEvents >= 1u && liveTrace.lastWheelMods == kModShift);

    // Tick 2: Hover over game surface + Wheel + Concurrent MouseLeft & MouseRight + Ctrl+Shift+S!
    NOVA_CHECK(live.Collect({mouse, EventKind::MouseMove, 0u, {500.0f, 300.0f}}, us += 5));
    NOVA_CHECK(live.Collect({mouse, EventKind::Wheel, ControlCode(PhysicalKey::MouseWheel), {2.5f, -240.0f}}, us += 5));
    NOVA_CHECK(live.Collect({mouse, EventKind::Down, ControlCode(PhysicalKey::MouseLeft), {500.0f, 300.0f}, 1u}, us += 5));
    NOVA_CHECK(live.Collect({mouse, EventKind::Down, ControlCode(PhysicalKey::MouseRight), {500.0f, 300.0f}, 1u}, us += 5));
    NOVA_CHECK(live.Collect({kb, EventKind::Down, ControlCode(PhysicalKey::ControlLeft)}, us += 5));
    NOVA_CHECK(live.Collect({kb, EventKind::Down, ControlCode(PhysicalKey::ShiftRight)}, us += 5));
    NOVA_CHECK(live.Collect({kb, EventKind::Down, ControlCode(PhysicalKey::KeyS)}, us += 5));
    const ActionFrame* t2 = syncAndCompare(2u);
    NOVA_CHECK(t2->HasHover() && t2->HoverTarget() == 0u && t2->WheelDelta().ApproxEquals({2.5f, -240.0f}));
    NOVA_CHECK(FindAction(t2, 14).held && FindAction(t2, 13).held && FindAction(t2, 12).held);
    NOVA_CHECK((t2->Modifiers() & (kModCtrl | kModShift)) == (kModCtrl | kModShift));

    // Tick 3: Drag while both mouse buttons held, release MouseLeft ONLY -> MouseRight stays held!
    // Also wheel impulse resets to {0, 0}; release Ctrl+Shift before S, then release S -> no stuck state!
    NOVA_CHECK(live.Collect({mouse, EventKind::MouseMove, 0u, {540.0f, 320.0f}, 1u}, us += 5));
    NOVA_CHECK(live.Collect({mouse, EventKind::Up, ControlCode(PhysicalKey::MouseLeft), {540.0f, 320.0f}, 1u}, us += 5));
    NOVA_CHECK(live.Collect({kb, EventKind::Up, ControlCode(PhysicalKey::ControlLeft)}, us += 5));
    NOVA_CHECK(live.Collect({kb, EventKind::Up, ControlCode(PhysicalKey::ShiftRight)}, us += 5));
    NOVA_CHECK(live.Collect({kb, EventKind::Up, ControlCode(PhysicalKey::KeyS)}, us += 5));
    const ActionFrame* t3 = syncAndCompare(3u);
    NOVA_CHECK(t3->WheelDelta().ApproxEquals({0.0f, 0.0f}));
    NOVA_CHECK(!FindAction(t3, 14).held && FindAction(t3, 13).held && !FindAction(t3, 12).held &&
               t3->Modifiers() == kModNone);

    // Tick 4: Release MouseRight + press 3 simultaneous touch fingers -> sorted TouchPoint snapshot!
    NOVA_CHECK(live.Collect({mouse, EventKind::Up, ControlCode(PhysicalKey::MouseRight), {540.0f, 320.0f}, 1u}, us += 5));
    NOVA_CHECK(live.Collect({touch, EventKind::Down, ControlCode(PhysicalKey::TouchPrimary), {400.0f, 200.0f}, 30u}, us += 5));
    NOVA_CHECK(live.Collect({touch, EventKind::Down, ControlCode(PhysicalKey::TouchPrimary), {160.0f, 60.0f}, 10u}, us += 5));
    NOVA_CHECK(live.Collect({touch, EventKind::Down, ControlCode(PhysicalKey::TouchPrimary), {600.0f, 300.0f}, 20u}, us += 5));
    const ActionFrame* t4 = syncAndCompare(4u);
    NOVA_CHECK(!FindAction(t4, 13).held && FindAction(t4, 14).held);
    NOVA_CHECK(t4->Touches().Size() == 3u && t4->Touches()[0].pointer == 10u && t4->Touches()[1].pointer == 20u &&
               t4->Touches()[2].pointer == 30u);
    NOVA_CHECK(t4->Touches()[0].target == liveTrace.ui.primaryButtonId && t4->Touches()[1].target == 0u &&
               t4->Touches()[2].target == 0u);

    // Tick 5: pointercancel (code=0 and mismatched code) cancels all 3 touch fingers cleanly -> 0 stuck captures!
    NOVA_CHECK(live.Collect({touch, EventKind::Cancel, 0u, {0.0f, 0.0f}, 10u}, us += 5));
    NOVA_CHECK(live.Collect({touch, EventKind::Cancel, 999u, {0.0f, 0.0f}, 20u}, us += 5));
    NOVA_CHECK(live.Collect({touch, EventKind::Cancel, 0u, {0.0f, 0.0f}, 30u}, us += 5));
    const ActionFrame* t5 = syncAndCompare(5u);
    NOVA_CHECK(t5->Touches().IsEmpty() && live.ActiveTouchCount() == 0u && live.CaptureCount() == 0u &&
               !FindAction(t5, 14).held);

    // Verify ZERO heap allocations occurred across the entire hot path!
    NOVA_CHECK(heap.TotalAllocationCount() == allocsBefore);
    NOVA_CHECK(heap.TotalDeallocationCount() == deallocsBefore);

    // ActionFrame::CopyFrom OOM safety test.
    {
        const uint64_t activeBefore = heap.ActiveCount();
        {
            FailingAllocator failAlloc(heap, 0);
            ActionFrame copy;
            if (!t2->Edges().IsEmpty()) {
                NOVA_CHECK(copy.CopyFrom(failAlloc.Context(), *t2).Code() == ErrorCode::OutOfMemory);
            }
        }
        NOVA_CHECK(heap.ActiveCount() == activeBefore);
    }

    ++g_groups;
    printf("HARDEN-WP05-08 ok hash=%016llx\n", static_cast<unsigned long long>(hash));
    return hash;
}

} // namespace

int main() {
    HeapAllocator heap;
    const AllocatorContext alloc = heap.Context();
    uint64_t overall = UINT64_C(0x4E4F5641494E5054); // "NOVAINPT"

    {
        const uint64_t h1 = TestChordAndPriority(alloc);
        const uint64_t h2 = TestDeadzoneAndCalibration(alloc);
        const uint64_t h3 = TestFocusLossRelease(alloc);
        const uint64_t h4 = TestContextStackAndLatch(alloc);
        const uint64_t h5 = TestMalformedCapacitiesAndOom(heap);
        const uint64_t h6 = TestPropertyChaosAndTripleReplay(alloc);
        const uint64_t h7 = TestC14IndustrialContract(heap);
        const uint64_t h8 = TestWp05FullKeyboardMouseMultitouch(heap);
        overall = HashWord(overall, h1);
        overall = HashWord(overall, h2);
        overall = HashWord(overall, h3);
        overall = HashWord(overall, h4);
        overall = HashWord(overall, h5);
        overall = HashWord(overall, h6);
        overall = HashWord(overall, h7);
        overall = HashWord(overall, h8);
    }

    NOVA_CHECK(heap.ActiveBytes() == 0);
    NOVA_CHECK(heap.ActiveCount() == 0);
    NOVA_CHECK(heap.InvalidDeallocationCount() == 0);
    NOVA_CHECK(heap.CrossContextDeallocationCount() == 0);

    printf("HARDEN_INPUT_SUMMARY groups=%u checks=%llu leaks=0 active_bytes=%llu active_count=%llu overall_hash=%016llx\n",
           g_groups, static_cast<unsigned long long>(g_checks),
           static_cast<unsigned long long>(heap.ActiveBytes()),
           static_cast<unsigned long long>(heap.ActiveCount()),
           static_cast<unsigned long long>(overall));
    return g_groups == 8 ? 0 : 1;
}

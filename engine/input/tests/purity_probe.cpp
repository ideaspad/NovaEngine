#include "input.hpp"

#include <float.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

// Compile-time zero-STL & zero-platform-header leak guard for public input headers.
#if defined(_VECTOR_) || defined(_GLIBCXX_VECTOR) || defined(_LIBCPP_VECTOR) || defined(_STRING_) || \
    defined(_GLIBCXX_STRING) || defined(_LIBCPP_STRING) || defined(_MAP_) || defined(_GLIBCXX_MAP) || \
    defined(_LIBCPP_MAP) || defined(_UNORDERED_MAP_) || defined(_GLIBCXX_UNORDERED_MAP) || \
    defined(_LIBCPP_UNORDERED_MAP) || defined(_ALGORITHM_) || defined(_GLIBCXX_ALGORITHM) || \
    defined(_LIBCPP_ALGORITHM) || defined(_FUNCTIONAL_) || defined(_GLIBCXX_FUNCTIONAL) || \
    defined(_LIBCPP_FUNCTIONAL) || defined(_IOSTREAM_) || defined(_GLIBCXX_IOSTREAM) || defined(_LIBCPP_IOSTREAM)
#error "ADR-0012 violation: competing STL header leaked through engine/input/input.hpp"
#endif

#if defined(_WINDOWS_) || defined(WIN32_LEAN_AND_MEAN) || defined(VK_VERSION_1_0) || defined(__egl_h_) || \
    defined(__gl3_h_) || defined(RMLUI_CORE_CORE_H)
#error "Platform or vendor header leaked through engine/input/input.hpp"
#endif

namespace {

using namespace nova::input;

template <typename T>
concept CopyConstructible = requires(const T& v) { T(v); };

template <typename T>
concept CopyAssignable = requires(T& a, const T& b) { a = b; };

template <typename T>
concept MoveConstructible = requires(T&& v) { T(static_cast<T&&>(v)); };

// Compile-time ABI layout freeze for fixed-width input wire records (portable across x64 & WASM32).
static_assert(sizeof(DeviceId) == 8u && alignof(DeviceId) == 4u && offsetof(DeviceId, index) == 0u &&
                  offsetof(DeviceId, generation) == 4u,
              "DeviceId layout freeze");
static_assert(sizeof(InputScope) == 24u && alignof(InputScope) == 8u && offsetof(InputScope, session) == 0u &&
                  offsetof(InputScope, world) == 8u && offsetof(InputScope, player) == 16u,
              "InputScope layout freeze");
static_assert(sizeof(RouteStamp) == 56u && alignof(RouteStamp) == 8u && offsetof(RouteStamp, scope) == 0u &&
                  offsetof(RouteStamp, targetTick) == 24u && offsetof(RouteStamp, surfaceRevision) == 32u &&
                  offsetof(RouteStamp, contextRevision) == 40u && offsetof(RouteStamp, mappingRevision) == 48u,
              "RouteStamp layout freeze");
static_assert(sizeof(HostEvent) == 40u && alignof(HostEvent) == 8u && offsetof(HostEvent, device) == 0u &&
                  offsetof(HostEvent, kind) == 8u && offsetof(HostEvent, code) == 12u &&
                  offsetof(HostEvent, value) == 16u && offsetof(HostEvent, pointer) == 24u &&
                  offsetof(HostEvent, repeat) == 32u && offsetof(HostEvent, modifiers) == 33u,
              "HostEvent layout freeze");
static_assert(sizeof(RawEvent) == 120u && alignof(RawEvent) == 8u && offsetof(RawEvent, event) == 0u &&
                  offsetof(RawEvent, stamp) == 40u && offsetof(RawEvent, source) == 96u &&
                  offsetof(RawEvent, padSlot) == 100u && offsetof(RawEvent, sequence) == 104u &&
                  offsetof(RawEvent, timestampUs) == 112u,
              "RawEvent layout freeze");
static_assert(sizeof(QueueStats) == 48u && alignof(QueueStats) == 8u, "QueueStats layout freeze");
static_assert(sizeof(Edge) == 24u && alignof(Edge) == 8u && offsetof(Edge, action) == 0u &&
                  offsetof(Edge, sequence) == 8u && offsetof(Edge, kind) == 16u,
              "Edge layout freeze");
static_assert(sizeof(UiCommandRecord) == 56u && alignof(UiCommandRecord) == 8u &&
                  offsetof(UiCommandRecord, world) == 0u && offsetof(UiCommandRecord, commandId) == 32u &&
                  offsetof(UiCommandRecord, arg0) == 40u && offsetof(UiCommandRecord, arg1) == 48u,
              "UiCommandRecord layout freeze");
static_assert(sizeof(ActionSnapshot) == 32u && alignof(ActionSnapshot) == 8u &&
                  offsetof(ActionSnapshot, action) == 0u && offsetof(ActionSnapshot, x) == 8u &&
                  offsetof(ActionSnapshot, y) == 12u && offsetof(ActionSnapshot, heldTicks) == 16u,
              "ActionSnapshot layout freeze");
static_assert(sizeof(TouchPoint) == 24u && alignof(TouchPoint) == 8u && offsetof(TouchPoint, pointer) == 0u &&
                  offsetof(TouchPoint, target) == 8u && offsetof(TouchPoint, x) == 16u &&
                  offsetof(TouchPoint, y) == 20u,
              "TouchPoint layout freeze");
static_assert(sizeof(ActionDef) == 24u && alignof(ActionDef) == 8u, "ActionDef layout freeze");
static_assert(sizeof(Calibration) == 28u && alignof(Calibration) == 4u, "Calibration layout freeze");
static_assert(sizeof(BindingOverride) == 16u && alignof(BindingOverride) == 8u, "BindingOverride layout freeze");
static_assert(sizeof(ComboMatch) == 40u && alignof(ComboMatch) == 8u, "ComboMatch layout freeze");

// RAII ownership invariants (non-copyable owners).
static_assert(!CopyConstructible<ActionFrame> && !CopyAssignable<ActionFrame> && MoveConstructible<ActionFrame>,
              "ActionFrame must be move-only");
static_assert(!CopyConstructible<ContextToken> && !CopyAssignable<ContextToken> && MoveConstructible<ContextToken>,
              "ContextToken must be move-only");
static_assert(!CopyConstructible<InputRouter> && !CopyAssignable<InputRouter>,
              "InputRouter must be non-copyable");

constexpr bool VerifyHostUsRoundtrip(uint64_t value) noexcept {
    uint32_t hi = 0u;
    uint32_t lo = 0u;
    SplitHostUs(value, hi, lo);
    return ComposeHostUs(hi, lo) == value;
}

static_assert(VerifyHostUsRoundtrip(0u) && VerifyHostUsRoundtrip(1u) &&
                  VerifyHostUsRoundtrip(UINT64_C(0x00000000FFFFFFFF)) &&
                  VerifyHostUsRoundtrip(UINT64_C(0xFFFFFFFF00000000)) &&
                  VerifyHostUsRoundtrip(UINT64_C(0x123456789ABCDEF0)) && VerifyHostUsRoundtrip(UINT64_MAX),
              "ComposeHostUs/SplitHostUs must round-trip all 64-bit timestamps");

static_assert(IsKnownPhysicalKey(PhysicalKey::Space) && IsKnownPhysicalKey(PhysicalKey::F24) &&
                  IsKnownPhysicalKey(PhysicalKey::MouseWheel) && IsKnownPhysicalKey(PhysicalKey::TouchPrimary) &&
                  !IsKnownPhysicalKey(PhysicalKey::None) && !IsKnownPhysicalKey(108u),
              "PhysicalKey constexpr classifier must match canonical table");

static_assert(IsValidHostEventSample(HostEvent{{0u, 1u}, EventKind::Down, ControlCode(PhysicalKey::KeyA), {}, 0u,
                                               true, kModShift},
                                     DeviceKind::Keyboard) &&
                  !IsValidHostEventSample(HostEvent{{0u, 1u}, EventKind::Down, ControlCode(PhysicalKey::MouseLeft), {},
                                                    0u, true, kModNone},
                                          DeviceKind::Mouse) &&
                  !IsValidHostEventSample(HostEvent{{0u, 1u}, EventKind::Axis, 1u, {1.25f, 0.0f}, 0u, false, kModNone},
                                          DeviceKind::Gamepad) &&
                  !IsValidHostEventSample(HostEvent{{0u, 1u}, EventKind::Down, 1u, {}, 0u, false, 0x80u},
                                          DeviceKind::Keyboard),
              "HostEvent constexpr validator must enforce repeat, axis range, and modifier contracts");

} // namespace

int main() {
    using namespace nova::input;
    nova::HeapAllocator heap;
    {
        // 1. Canonical W3C key code table roundtrip & unknown rejection.
        if (PhysicalKeyFromW3cCode(nova::StringView("KeyA")) != PhysicalKey::KeyA ||
            PhysicalKeyFromW3cCode(nova::StringView("Space")) != PhysicalKey::Space ||
            PhysicalKeyFromW3cCode(nova::StringView("MouseLeft")) != PhysicalKey::MouseLeft ||
            PhysicalKeyFromW3cCode(nova::StringView("TouchPrimary")) != PhysicalKey::TouchPrimary ||
            PhysicalKeyFromW3cCode(nova::StringView("")) != PhysicalKey::None ||
            PhysicalKeyFromW3cCode(nova::StringView("UnknownKey999")) != PhysicalKey::None ||
            W3cCodeFromPhysicalKey(PhysicalKey::Escape) != nova::StringView("Escape") ||
            !W3cCodeFromPhysicalKey(PhysicalKey::None).IsEmpty() ||
            ControlCodeFromW3cCode(nova::StringView("Enter")) != 13u) {
            return 10;
        }

        // 2. RawQueue fail-closed capacity & event validation.
        {
            RawQueue queue;
            if (queue.Initialize(heap.Context(), 0u).IsOk() ||
                queue.Initialize(heap.Context(), kMaxRawQueueCapacity + 1u).IsOk()) {
                return 11;
            }
            if (!queue.Initialize(heap.Context(), 8u).IsOk()) {
                return 12;
            }
            auto kbd = queue.Connect(DeviceKind::Keyboard, 100u, RouteStamp{});
            if (!kbd || !IsValidDeviceId(kbd.Value())) {
                return 13;
            }
            HostEvent badMod{kbd.Value(), EventKind::Down, ControlCode(PhysicalKey::KeyA), {}, 0u, false, 0x80u};
            if (queue.ValidateHostEvent(badMod).IsOk() || queue.Push(badMod, 101u, RouteStamp{}).IsOk()) {
                return 14;
            }
            HostEvent badAxis{kbd.Value(), EventKind::Axis, 1u, {2.0f, 0.0f}, 0u, false, kModNone};
            if (queue.ValidateHostEvent(badAxis).IsOk()) {
                return 15;
            }
        }

        // 3. ActionMap + InputRouter end-to-end purity check.
        const ActionDef action{1};
        const InputBinding binding{1, 1, DeviceKind::Virtual, 1};
        ActionMap map;
        if (!map.Load(heap.Context(), {&action, 1}, {&binding, 1})) {
            return 1;
        }
        InputRouter router;
        if (!router.Initialize(heap.Context(), {1, 1, 0}, map)) {
            return 2;
        }
        auto device = router.Connect(DeviceKind::Virtual, 42);
        if (!device || !router.Collect({device.Value(), EventKind::Down, 1}, 44)) {
            return 3;
        }
        auto frame = router.Step(1);
        if (!frame || !frame.Value()->Find(1)->justPressed) {
            return 4;
        }

        // 4. Zero-allocation ActionInputBuffer & InputSequenceMatcher purity smoke check.
        const size_t bytesBefore = heap.ActiveBytes();
        ActionInputBuffer buffer;
        if (buffer.RecordFromFrame(*frame.Value(), 1000u) != 1u || !buffer.ConsumeBufferedAction(1u, 1050u) ||
            buffer.ConsumeBufferedAction(1u, 1060u)) {
            return 16;
        }
        InputSequenceMatcher matcher;
        ComboPattern invalidPat{};
        invalidPat.comboId = 7u;
        invalidPat.kind = ComboKind::Sequence;
        invalidPat.stepCount = 1u;
        invalidPat.steps[0] = 1u;
        if (matcher.RegisterPattern(invalidPat).IsOk()) {
            return 17;
        }
        ComboPattern pat{};
        pat.comboId = 7u;
        pat.kind = ComboKind::Sequence;
        pat.stepCount = 2u;
        pat.steps[0] = 1u;
        pat.steps[1] = 1u;
        if (!matcher.RegisterPattern(pat).IsOk()) {
            return 18;
        }
        ComboMatch matches[4]{};
        if (matcher.EvaluateFrame(*frame.Value(), 1000u, {matches, 4u}) != 0u ||
            matcher.RecordActionPress(1u, kModNone, 1100u, 2u, {matches, 4u}) != 1u || matches[0].comboId != 7u) {
            return 19;
        }
        if (heap.ActiveBytes() != bytesBefore) {
            return 20;
        }
    }
    if (heap.ActiveBytes() || heap.ActiveCount()) {
        return 5;
    }
    puts("NOVA_INPUT_PURITY ok");
    return 0;
}

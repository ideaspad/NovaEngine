#include "input_router.hpp"

#include <math.h>

namespace nova::input {
namespace {
constexpr uint32_t kCaptureCount = kMaxCaptures;
constexpr uint32_t kContextCount = kMaxContexts;
Error Bad(ErrorCode code, const char* message, uint32_t position = 0) {
    return {code, "InputRouter", message, position};
}
Error WrongSource() {
    return Bad(ErrorCode::InvalidState, "input source or session mismatch");
}
Error ReentrantError() {
    return Bad(ErrorCode::InvalidState, "reentrant callback forbidden");
}
struct CallbackGuard {
    bool& flag;
    explicit CallbackGuard(bool& target) noexcept : flag(target) {
        flag = true;
    }
    ~CallbackGuard() noexcept {
        flag = false;
    }
    CallbackGuard(const CallbackGuard&) = delete;
    CallbackGuard& operator=(const CallbackGuard&) = delete;
};
struct Control {
    Sample sample{};
    uint8_t physical = 0;
    uint8_t latch = 0;
    bool analogLatch = false;
    float wheelY = 0.0f;
};
struct Context {
    uint64_t id = 0;
    int32_t priority = 0;
    ContextBlockMode mode{};
    uint64_t mask = 0;
};
struct Capture {
    PointerEvent pointer{};
    uint32_t code = 0;
    DeviceKind kind{};
    bool clickEligible = false;
    bool active = false;
};
struct Buffer {
    uint64_t expires = 0;
    bool consumed = false;
    uint64_t pressTick = 0;
};
struct Rebind {
    RebindState state{};
    uint32_t index = 0;
    uint32_t escape = 0;
    uint64_t deadline = 0;
    DeviceId device{};
    uint32_t code = 0;
    bool Active() const {
        return state == RebindState::WaitingDown || state == RebindState::WaitingUp;
    }
};
int32_t Quantize(float x, bool pointer) {
    // Keep pointer coordinates in signed Q24.8. Limit oversized host
    // coordinates before conversion. Ordinary actions are signed Q15.
    if (!isfinite(x)) {
        return 0;
    }
    const float limit = pointer ? 8000000.0f : 1.0f;
    x = x > limit ? limit : (x < -limit ? -limit : x);
    const float scaled = x * (pointer ? 256.0f : 32767.0f);
    return int32_t(scaled + (scaled < 0 ? -0.5f : 0.5f));
}
uint8_t ControlBit(const InputBinding& b, uint32_t code) {
    if (!code) {
        return 0;
    }
    if (code == b.primaryCode) {
        return 1;
    }
    if (code == b.negativeCode) {
        return 2;
    }
    if (code == b.upCode) {
        return 4;
    }
    if (code == b.downCode) {
        return 8;
    }
    return 0;
}
Vec2 Composite(uint8_t mask) {
    return {float(bool(mask & 1)) - float(bool(mask & 2)), float(bool(mask & 8)) - float(bool(mask & 4))};
}
uint8_t PhysicalModKeyBit(uint32_t code) noexcept {
    switch (static_cast<PhysicalKey>(code)) {
        case PhysicalKey::ShiftLeft:
            return 1u << 0u;
        case PhysicalKey::ShiftRight:
            return 1u << 1u;
        case PhysicalKey::ControlLeft:
            return 1u << 2u;
        case PhysicalKey::ControlRight:
            return 1u << 3u;
        case PhysicalKey::AltLeft:
            return 1u << 4u;
        case PhysicalKey::AltRight:
            return 1u << 5u;
        case PhysicalKey::MetaLeft:
            return 1u << 6u;
        case PhysicalKey::MetaRight:
            return 1u << 7u;
        default:
            return 0u;
    }
}
uint8_t FoldPhysicalModKeys(uint8_t keyBits) noexcept {
    uint8_t mods = kModNone;
    if (keyBits & ((1u << 0u) | (1u << 1u))) {
        mods |= kModShift;
    }
    if (keyBits & ((1u << 2u) | (1u << 3u))) {
        mods |= kModCtrl;
    }
    if (keyBits & ((1u << 4u) | (1u << 5u))) {
        mods |= kModAlt;
    }
    if (keyBits & ((1u << 6u) | (1u << 7u))) {
        mods |= kModMeta;
    }
    return mods;
}
float ClampWheel(float x) noexcept {
    constexpr float kLimit = 8000000.0f;
    if (!isfinite(x)) {
        return 0.0f;
    }
    return x > kLimit ? kLimit : (x < -kLimit ? -kLimit : x);
}
constexpr uint64_t UsToNsSaturating(uint64_t us) noexcept {
    constexpr uint64_t kMax55 = (UINT64_C(1) << 55u) - 1u;
    constexpr uint64_t kMaxUs = kMax55 / 1000u;
    return us >= kMaxUs ? kMax55 : (us * 1000u);
}
} // namespace
Result<void> ActionFrame::ReserveEdges(AllocatorContext allocator, uint32_t capacity) {
    if (!allocator.IsValid() || capacity > kEdgeCapacity) {
        return Bad(ErrorCode::InvalidArgument, "edge buffer capacity");
    }
    Array<Edge> edges(allocator);
    if (capacity > 0u && !edges.Reserve(capacity)) {
        return Bad(ErrorCode::OutOfMemory, "edge buffer");
    }
    m_edges = std::move(edges);
    return {};
}
Result<void> ActionFrame::CopyFrom(AllocatorContext allocator, const ActionFrame& source) {
    if (!allocator.IsValid() || source.m_count > kMaxActions || source.m_touchCount > kMaxTouchPoints ||
        source.m_edges.Size() > kEdgeCapacity) {
        return Bad(ErrorCode::InvalidArgument, "action frame copy");
    }
    Array<Edge> edges(allocator);
    const size_t edgeCount = source.m_edges.Size();
    if (edgeCount > 0u) {
        if (!edges.Reserve(edgeCount)) {
            return Bad(ErrorCode::OutOfMemory, "action frame edges copy");
        }
        for (size_t i = 0; i < edgeCount; ++i) {
            if (!edges.TryPushBack(source.m_edges.Data()[i])) {
                return Bad(ErrorCode::OutOfMemory, "action frame edge push");
            }
        }
    }
    m_scope = source.m_scope;
    m_tick = source.m_tick;
    m_count = source.m_count;
    m_touchCount = source.m_touchCount;
    m_wheelX = source.m_wheelX;
    m_wheelY = source.m_wheelY;
    m_hoverX = source.m_hoverX;
    m_hoverY = source.m_hoverY;
    m_hoverTarget = source.m_hoverTarget;
    m_modifiers = source.m_modifiers;
    m_hasHover = source.m_hasHover;
    m_focusLost = source.m_focusLost;
    for (uint32_t i = 0; i < m_count; ++i) {
        m_actions[i] = source.m_actions[i];
    }
    for (uint32_t i = 0; i < m_touchCount; ++i) {
        m_touches[i] = source.m_touches[i];
    }
    m_edges = std::move(edges);
    return {};
}
void ActionFrame::Reset() noexcept {
    m_scope = {};
    m_tick = 0;
    m_count = 0;
    m_touchCount = 0;
    m_wheelX = 0;
    m_wheelY = 0;
    m_hoverX = 0;
    m_hoverY = 0;
    m_hoverTarget = 0;
    m_modifiers = kModNone;
    m_hasHover = false;
    m_focusLost = false;
    m_edges.Reset();
}
const ActionSnapshot* ActionFrame::Find(ActionId id) const {
    for (uint32_t i = 0; i < m_count; ++i) {
        if (m_actions[i].action == id) {
            return &m_actions[i];
        }
    }
    return nullptr;
}

struct RouterState {
    AllocatorContext allocator{};
    InputSource mode{};
    InputScope scope{};
    RouteHooks hooks{};
    camera::ScreenLayout layout{};
    RawQueue queue;
    ActionMap map;
    ActionFrame next{};
    ActionFrame candidate{};
    ActionFrame published{};
    StepPhase phase = StepPhase::Idle;
    bool inCallback = false;
    bool logicalReady = false;
    bool edgeOverflow = false;
    bool uiCommandOverflow = false;
    bool latchNextFocusReset = false;
    uint8_t physicalModKeys[kDeviceLimit]{};
    // Preserve physical ownership across world and context switches, including
    // raw, unbound keyboard controls. A focus reset has different semantics.
    static constexpr uint32_t kTrackedKeyCount = 512u;
    uint64_t physicalKeys[kDeviceLimit][kTrackedKeyCount / 64u]{};
    // True only for a fresh event. A repeated physical Down is not a new
    // chord just because its host modifier snapshot now differs.
    bool ObserveKey(const RawEvent& raw) noexcept {
        const auto& e = raw.event;
        if (raw.source != DeviceKind::Keyboard || e.repeat || e.code >= kTrackedKeyCount ||
            e.device.index >= kDeviceLimit) {
            return true;
        }
        auto& word = physicalKeys[e.device.index][e.code >> 6u];
        const uint64_t bit = UINT64_C(1) << (e.code & 63u);
        if (e.kind == EventKind::Down) {
            if (word & bit) return false;
            word |= bit;
        } else if (e.kind == EventKind::Up || e.kind == EventKind::Cancel) {
            word &= ~bit;
        }
        return true;
    }
    uint8_t hostLockModifiers = kModNone;
    Vec2 hoverDesign{};
    uint64_t hoverTarget = 0;
    DeviceId hoverDevice{};
    bool hasHover = false;
    bool hasTouchSlots = false;
    bool hasHoverBinding = false;
    bool hasWheelBinding = false;
    Vec2 pendingWheel{};
    uint64_t routerResyncs = 0;
    uint64_t routerDropped = 0;
    uint64_t contextRevision = 1;
    uint64_t tokenCounter = 0;
    uint64_t lastInjectedTick = 0;
    uint32_t actionIndex[kMaxBindings]{};
    Control controls[kMaxBindings][kDeviceLimit]{};
    Buffer buffers[kMaxActions]{};
    Buffer candidateBuffersSnapshot[kMaxActions]{};
    bool candidateConsumed[kMaxActions]{};
    bool consumedPublished[kMaxActions]{};
    UiCommandRecord nextUiCommands[kMaxUiCommands]{};
    uint32_t nextUiCount = 0;
    UiCommandRecord candidateUiCommands[kMaxUiCommands]{};
    uint32_t candidateUiCount = 0;
    uint32_t candidateUiCursor = 0;
    UiCommandRecord publishedUiCommands[kMaxUiCommands]{};
    uint32_t publishedUiCount = 0;
    uint32_t publishedUiCursor = 0;
    Context contexts[kContextCount]{};
    ContextGroupId modalGroup = kGlobalContextGroup;
    ContextGroupId nextModalGroup = kGlobalContextGroup;
    bool modalBarrier = false;
    bool nextModalBarrier = false;
    bool modalChangePending = false;
    Capture captures[kCaptureCount]{};
    Rebind rebind{};
    struct BindingProfile {
        char name[kMaxProfileNameLength]{};
        uint32_t nameLength = 0;
        Array<InputBinding> bindings;
        bool used = false;
    };
    BindingProfile profiles[kMaxBindingProfiles]{};
    int32_t activeProfileIndex = -1;
    RouterMetrics metrics{};
    uint32_t activeDevices = 0;
    uint32_t peakDeviceCount = 0;
    uint32_t peakCaptureCount = 0;
    uint32_t peakContextCount = 0;
    uint32_t peakEdgeCount = 0;
    uint32_t peakUiCommandCount = 0;
    uint64_t lastRawTimestampUs = 0;
    InputSequenceMatcher* boundMatcher = nullptr;

    RouteStamp Stamp() const {
        const uint64_t baseTick = (phase == StepPhase::Idle) ? published.m_tick : candidate.m_tick;
        const uint64_t nextTick = (baseTick == UINT64_MAX) ? UINT64_MAX : (baseTick + 1u);
        return {scope, nextTick, layout.metricsRevision, contextRevision, map.Revision()};
    }
    uint8_t ComputeModifiers(uint8_t host = kModNone) const noexcept {
        uint8_t keyBits = 0u;
        for (uint32_t i = 0; i < kDeviceLimit; ++i) {
            keyBits |= physicalModKeys[i];
        }
        if (host & (kModShift | kModCtrl | kModAlt | kModMeta)) {
            // Across a world change physicalKeys retains held keys, while
            // physicalModKeys contains only fresh modifier downs. The host
            // snapshot cannot restore an old modifier. A fresh opposite-side
            // modifier still contributes via keyBits below.
            constexpr uint32_t first = ControlCode(PhysicalKey::ShiftLeft);
            static_assert(ControlCode(PhysicalKey::MetaRight) == first + 7u && first % 64u <= 56u);
            uint8_t known = 0u;
            for (uint32_t i = 0; i < kDeviceLimit; ++i) {
                known |= static_cast<uint8_t>(physicalKeys[i][first / 64u] >> (first % 64u));
            }
            host &= static_cast<uint8_t>(~FoldPhysicalModKeys(known));
        }
        return static_cast<uint8_t>(FoldPhysicalModKeys(keyBits) | hostLockModifiers | host);
    }
    void ClearHoverState() noexcept {
        hasHover = false;
        hoverDesign = {};
        hoverTarget = 0;
        hoverDevice = {};
    }
    bool HasActiveCaptureOn(DeviceId device, uint64_t pointer) const noexcept {
        for (const auto& p : captures) {
            if (p.active && p.pointer.device == device && p.pointer.pointer == pointer) {
                return true;
            }
        }
        return false;
    }
    void PopulateTouchSnapshot(ActionFrame& frame) const noexcept {
        uint32_t count = 0;
        for (const auto& c : captures) {
            if (!c.active || c.kind != DeviceKind::Touch) {
                continue;
            }
            if (count >= ActionFrame::kMaxTouchPoints) {
                break;
            }
            TouchPoint tp{c.pointer.pointer, c.pointer.target, Quantize(c.pointer.logical.x, true),
                          Quantize(c.pointer.logical.y, true)};
            uint32_t pos = count;
            while (pos > 0u && frame.m_touches[pos - 1u].pointer > tp.pointer) {
                frame.m_touches[pos] = frame.m_touches[pos - 1u];
                --pos;
            }
            frame.m_touches[pos] = tp;
            ++count;
        }
        frame.m_touchCount = count;
    }
    Result<void> PrepareProfile(BindingProfile& slot, StringView name, Span<const InputBinding> bindings) {
        if (name.IsEmpty() || name.Size() >= kMaxProfileNameLength || name.ContainsEmbeddedNul()) {
            return Bad(ErrorCode::InvalidArgument, "profile name");
        }
        if (map.Actions().IsEmpty()) {
            return Bad(ErrorCode::InvalidState, "cannot register profile on empty action map");
        }
        ActionMap validator;
        auto valid = validator.Load(allocator, map.Actions(), bindings);
        if (!valid) {
            return valid;
        }
        slot.nameLength = static_cast<uint32_t>(name.Size());
        for (uint32_t i = 0; i < slot.nameLength; ++i) {
            slot.name[i] = name.Data()[i];
        }
        slot.name[slot.nameLength] = '\0';
        slot.bindings = std::move(validator.m_bindings);
        slot.used = true;
        return {};
    }
    void ClearProfiles() noexcept {
        for (auto& p : profiles) {
            p.bindings.Reset();
            p.nameLength = 0;
            p.name[0] = '\0';
            p.used = false;
        }
        activeProfileIndex = -1;
    }
    int32_t FindProfile(StringView name) const noexcept {
        if (name.IsEmpty() || name.Size() >= kMaxProfileNameLength) {
            return -1;
        }
        for (uint32_t i = 0; i < kMaxBindingProfiles; ++i) {
            if (profiles[i].used && profiles[i].nameLength == name.Size()) {
                bool eq = true;
                for (uint32_t k = 0; k < profiles[i].nameLength; ++k) {
                    if (profiles[i].name[k] != name.Data()[k]) {
                        eq = false;
                        break;
                    }
                }
                if (eq) {
                    return static_cast<int32_t>(i);
                }
            }
        }
        return -1;
    }
    bool IsPhysicalKeyDown(uint32_t deviceIndex, uint32_t code) const noexcept {
        if (deviceIndex >= kDeviceLimit || code == 0u || code >= kTrackedKeyCount) {
            return false;
        }
        return ((physicalKeys[deviceIndex][code >> 6u] >> (code & 63u)) & UINT64_C(1)) != 0u;
    }
    void LatchPhysicalBinding(uint32_t bindingIdx) noexcept {
        const auto& b = map.Bindings()[bindingIdx];
        if (b.device != DeviceKind::Keyboard || b.primaryCode == 0u) {
            return;
        }
        for (uint32_t d = 0; d < kDeviceLimit; ++d) {
            uint8_t heldBits = 0u;
            if (IsPhysicalKeyDown(d, b.primaryCode)) {
                heldBits |= 1u;
            }
            if (IsPhysicalKeyDown(d, b.negativeCode)) {
                heldBits |= 2u;
            }
            if (IsPhysicalKeyDown(d, b.upCode)) {
                heldBits |= 4u;
            }
            if (IsPhysicalKeyDown(d, b.downCode)) {
                heldBits |= 8u;
            }
            if (heldBits != 0u) {
                controls[bindingIdx][d].physical = heldBits;
                controls[bindingIdx][d].latch = heldBits;
            }
        }
    }
    static bool SameBindingControl(const InputBinding& a, const InputBinding& b) noexcept {
        return a.actionId == b.actionId && a.device == b.device && a.primaryCode == b.primaryCode &&
               a.negativeCode == b.negativeCode && a.upCode == b.upCode && a.downCode == b.downCode &&
               a.padSlot == b.padSlot && a.requiredModifiers == b.requiredModifiers;
    }
    void ReconcileBindingsAndUpdate(Span<const InputBinding> oldBindings, Span<const InputBinding> newBindings,
                                    bool commitFromStaged, uint64_t seq) {
        constexpr uint16_t kUnmatched = UINT16_MAX;
        const uint32_t oldCount = static_cast<uint32_t>(oldBindings.Size());
        const uint32_t newCount = static_cast<uint32_t>(newBindings.Size());
        uint16_t newFromOld[kMaxBindings];
        uint16_t oldToNew[kMaxBindings];
        bool oldKept[kMaxBindings]{};
        bool actionTouched[kMaxActions]{};
        for (uint32_t i = 0; i < kMaxBindings; ++i) {
            newFromOld[i] = kUnmatched;
            oldToNew[i] = kUnmatched;
        }
        for (uint32_t ni = 0; ni < newCount; ++ni) {
            if (newBindings[ni].primaryCode == 0u) {
                continue;
            }
            for (uint32_t oi = 0; oi < oldCount; ++oi) {
                if (oldKept[oi] || oldBindings[oi].primaryCode == 0u) {
                    continue;
                }
                if (SameBindingControl(oldBindings[oi], newBindings[ni])) {
                    newFromOld[ni] = static_cast<uint16_t>(oi);
                    oldToNew[oi] = static_cast<uint16_t>(ni);
                    oldKept[oi] = true;
                    break;
                }
            }
        }
        for (uint32_t oi = 0; oi < oldCount; ++oi) {
            if (!oldKept[oi]) {
                const uint32_t aIdx = map.ActionIndex(oldBindings[oi].actionId);
                if (aIdx != UINT32_MAX && aIdx < kMaxActions) {
                    actionTouched[aIdx] = true;
                }
                for (uint32_t d = 0; d < kDeviceLimit; ++d) {
                    controls[oi][d] = {};
                }
            }
        }
        bool placed[kMaxBindings]{};
        for (uint32_t i = 0; i < newCount; ++i) {
            if (newFromOld[i] == i) {
                placed[i] = true;
                oldToNew[i] = kUnmatched;
            }
        }
        bool progressed = true;
        while (progressed) {
            progressed = false;
            for (uint32_t dst = 0; dst < newCount; ++dst) {
                if (placed[dst] || newFromOld[dst] == kUnmatched) {
                    continue;
                }
                if (oldToNew[dst] == kUnmatched) {
                    const uint32_t src = newFromOld[dst];
                    for (uint32_t d = 0; d < kDeviceLimit; ++d) {
                        controls[dst][d] = controls[src][d];
                    }
                    oldToNew[src] = kUnmatched;
                    placed[dst] = true;
                    progressed = true;
                }
            }
        }
        for (uint32_t start = 0; start < newCount; ++start) {
            if (placed[start] || newFromOld[start] == kUnmatched) {
                continue;
            }
            Control saved[kDeviceLimit];
            for (uint32_t d = 0; d < kDeviceLimit; ++d) {
                saved[d] = controls[start][d];
            }
            uint32_t cur = start;
            for (;;) {
                const uint32_t src = newFromOld[cur];
                placed[cur] = true;
                oldToNew[src] = kUnmatched;
                if (src == start) {
                    for (uint32_t d = 0; d < kDeviceLimit; ++d) {
                        controls[cur][d] = saved[d];
                    }
                    break;
                }
                for (uint32_t d = 0; d < kDeviceLimit; ++d) {
                    controls[cur][d] = controls[src][d];
                }
                cur = src;
            }
        }
        if (commitFromStaged) {
            (void)map.CommitRebind();
        } else {
            map.m_bindings.Clear();
            for (uint32_t i = 0; i < newCount; ++i) {
                (void)map.m_bindings.TryPushBack(newBindings[i]);
            }
            ++map.m_revision;
        }
        const auto updated = map.Bindings();
        for (uint32_t i = 0; i < updated.Size(); ++i) {
            actionIndex[i] = map.ActionIndex(updated[i].actionId);
            if (newFromOld[i] != kUnmatched) {
                for (uint32_t d = 0; d < kDeviceLimit; ++d) {
                    if (controls[i][d].sample.binding != 0u) {
                        controls[i][d].sample.binding = updated[i].stableBindingId;
                    }
                }
            } else {
                for (uint32_t d = 0; d < kDeviceLimit; ++d) {
                    controls[i][d] = {};
                }
                LatchPhysicalBinding(i);
                if (actionIndex[i] < kMaxActions) {
                    actionTouched[actionIndex[i]] = true;
                }
            }
        }
        for (uint32_t i = static_cast<uint32_t>(updated.Size()); i < kMaxBindings; ++i) {
            actionIndex[i] = 0u;
            for (uint32_t d = 0; d < kDeviceLimit; ++d) {
                controls[i][d] = {};
            }
        }
        IndexPointerChannels();
        ++contextRevision;
        for (uint32_t aIdx = 0; aIdx < next.m_count; ++aIdx) {
            if (actionTouched[aIdx]) {
                Update(aIdx, seq, true);
            }
        }
    }
    void ApplyActionMap(ActionMap nextMap) {
        ClearProfiles();
        for (uint32_t i = 0; i < kMaxBindings; ++i) {
            actionIndex[i] = 0;
            for (uint32_t d = 0; d < kDeviceLimit; ++d) {
                controls[i][d] = {};
            }
        }
        for (uint32_t i = 0; i < kMaxActions; ++i) {
            buffers[i] = {};
            candidateBuffersSnapshot[i] = {};
            candidateConsumed[i] = false;
            consumedPublished[i] = false;
        }
        rebind = {};
        map = std::move(nextMap);
        const uint64_t keepTick = published.m_tick;
        Setup();
        published.m_tick = keepTick;
        next.m_edges.Clear();
    }
    void IndexPointerChannels() noexcept {
        hasTouchSlots = hasHoverBinding = hasWheelBinding = false;
        for (const auto& b : map.Bindings()) {
            hasTouchSlots |= IsTouchSlot(b);
            hasHoverBinding |= IsMouseHover(b);
            hasWheelBinding |= IsMouseWheelY(b);
        }
    }
    void Setup() {
        IndexPointerChannels();
        next.m_scope = candidate.m_scope = published.m_scope = scope;
        next.m_count = candidate.m_count = published.m_count = uint32_t(map.Actions().Size());
        for (uint32_t i = 0; i < next.m_count; ++i) {
            next.m_actions[i] = {};
            next.m_actions[i].action = map.Actions()[i].actionId;
            next.m_actions[i].pointer = map.Actions()[i].type == ActionValueType::Pointer;
            candidate.m_actions[i] = next.m_actions[i];
            published.m_actions[i] = next.m_actions[i];
        }
        for (uint32_t i = 0; i < map.Bindings().Size(); ++i) {
            actionIndex[i] = map.ActionIndex(map.Bindings()[i].actionId);
        }
    }
    void UpdateCapturePeak() noexcept {
        uint32_t count = 0;
        for (const auto& c : captures) {
            if (c.active) {
                ++count;
            }
        }
        if (count > peakCaptureCount) {
            peakCaptureCount = count;
        }
    }
    void UpdateContextPeak() noexcept {
        uint32_t count = 0;
        for (const auto& c : contexts) {
            if (c.id) {
                ++count;
            }
        }
        if (count > peakContextCount) {
            peakContextCount = count;
        }
    }
    uint64_t CallHitTest(Vec2 designPos) {
        if (!hooks.hitTest) {
            return 0;
        }
        ++metrics.hitTestCalls;
        CallbackGuard guard(inCallback);
        return hooks.hitTest(hooks.context, designPos);
    }
    void CallRecord(const RawEvent& raw) {
        if (!hooks.record) {
            return;
        }
        ++metrics.recordCallbacks;
        CallbackGuard guard(inCallback);
        hooks.record(hooks.context, raw);
    }
    void Notify(const PointerEvent& e) {
        if (hooks.pointer) {
            ++metrics.pointerCallbacks;
            CallbackGuard guard(inCallback);
            hooks.pointer(hooks.context, e);
        }
        if (hooks.emitUiCommand) {
            UiCommandRecord cmd{};
            bool emitted = false;
            {
                ++metrics.uiCommandCallbacks;
                CallbackGuard guard(inCallback);
                emitted = hooks.emitUiCommand(hooks.context, e, cmd);
            }
            if (emitted) {
                cmd.world = scope.world;
                cmd.targetTick = e.tick ? e.tick : Stamp().targetTick;
                cmd.sourceSequence = e.sequence;
                if (!cmd.target) {
                    cmd.target = e.target;
                }
                if (nextUiCount == kMaxUiCommands) {
                    uiCommandOverflow = true;
                } else {
                    nextUiCommands[nextUiCount++] = cmd;
                    if (nextUiCount > peakUiCommandCount) {
                        peakUiCommandCount = nextUiCount;
                    }
                }
            }
        }
    }
    bool Blocked(uint32_t index) const {
        const Context* top = nullptr;
        for (const auto& c : contexts) {
            if (!c.id || !(c.mask & (uint64_t(1) << index))) {
                continue;
            }
            if (!top || c.priority > top->priority || (c.priority == top->priority && c.id > top->id)) {
                top = &c;
            }
        }
        if (modalBarrier) {
            if (modalGroup == kGlobalContextGroup || map.Actions()[index].contextGroup != modalGroup) {
                return true;
            }
            // The modal group takes precedence over its normal reservation
            // (800) but remains below a manual pause (1000).
            if (!top || top->priority < 901) return false;
        }
        return top && top->mode != ContextBlockMode::PassThrough;
    }
    void Update(uint32_t index, uint64_t sequence, bool cancel = false, uint64_t timestampNs = UINT64_MAX) {
        const auto& def = map.Actions()[index];
        Sample result{};
        for (uint32_t i = 0; i < map.Bindings().Size(); ++i) {
            ++metrics.bindingsVisited;
            if (actionIndex[i] != index) {
                continue;
            }
            for (const auto& c : controls[i]) {
                Aggregate(result, c.sample, def.aggregate);
            }
        }
        if (def.aggregate == AggregateMode::SumClamp) {
            result.value = LimitMagnitude(result.value);
            if (result.value.LengthSquared() == 0) {
                result.held = false;
            }
        }
        auto& a = next.m_actions[index];
        a.x = Quantize(result.value.x, a.pointer);
        a.y = Quantize(result.value.y, a.pointer);
        if (a.held == result.held) {
            return;
        }
        if (next.m_edges.Size() >= ActionFrame::kEdgeCapacity || next.m_edges.Size() >= next.m_edges.Capacity()) {
            edgeOverflow = true;
            return;
        }
        a.held = result.held;
        const auto kind = a.held ? EdgeKind::Press : (cancel ? EdgeKind::Cancel : EdgeKind::Release);
        Edge edge{def.actionId, sequence, kind};
        edge.SetTimestampNs(timestampNs == UINT64_MAX ? UsToNsSaturating(lastRawTimestampUs) : timestampNs);
        (void)next.m_edges.TryPushBack(edge);
        const uint32_t edgeCount = static_cast<uint32_t>(next.m_edges.Size());
        if (edgeCount > peakEdgeCount) {
            peakEdgeCount = edgeCount;
        }
        if (a.held) {
            a.justPressed = true;
            if (def.bufferTicks) {
                const uint64_t last = published.m_tick;
                const uint64_t pressTick = (last == UINT64_MAX) ? UINT64_MAX : (last + 1u);
                buffers[index] = {last > UINT64_MAX - def.bufferTicks ? UINT64_MAX : last + def.bufferTicks, false,
                                  pressTick};
            }
        } else {
            a.justReleased = true;
            a.heldTicks = 0;
            if (cancel) {
                buffers[index] = {};
            }
        }
    }
    bool PointerBlocked(DeviceKind kind, uint32_t code) const {
        bool matchedAny = false;
        for (uint32_t i = 0; i < map.Bindings().Size(); ++i) {
            const auto& binding = map.Bindings()[i];
            if (binding.device == kind &&
                (ControlBit(binding, code) || IsTouchSlot(binding) || IsMouseHover(binding))) {
                matchedAny = true;
                if (!Blocked(actionIndex[i])) {
                    return false;
                }
            }
        }
        return matchedAny;
    }
    void ReleaseGamePointerControl(DeviceId device, DeviceKind kind, uint32_t code, uint64_t seq,
                                   EventKind reason = EventKind::Cancel) {
        const Capture* remaining = nullptr;
        for (const auto& p : captures) {
            if (p.active && p.pointer.device == device && !p.pointer.target && p.code == code &&
                (!remaining || p.pointer.sequence > remaining->pointer.sequence)) {
                remaining = &p;
            }
        }
        RawEvent raw{};
        raw.source = kind;
        raw.sequence = seq;
        raw.event.device = device;
        raw.event.code = code;
        if (remaining) {
            raw.event.value = remaining->pointer.logical;
            raw.event.kind = EventKind::TouchMove;
            ControlEvent(raw, true);
        } else {
            // A normal release keeps the press buffer alive until consumption or expiry.
            raw.event.kind = reason;
            ControlEvent(raw, false);
        }
    }
    void CancelPointers(uint64_t seq, uint32_t device = kNoSlot, bool blockedOnly = false, bool cancelUi = false) {
        for (auto& c : captures) {
            if (!c.active || (device != kNoSlot && c.pointer.device.index != device)) {
                continue;
            }
            if (blockedOnly && (c.pointer.target ? !cancelUi : !PointerBlocked(c.kind, c.code))) {
                continue;
            }
            c.pointer.kind = EventKind::Cancel;
            c.pointer.sequence = seq;
            c.pointer.tick = Stamp().targetTick;
            c.pointer.clickEligible = false;
            c.clickEligible = false;
            c.active = false;
            queue.ClearPressedPointer(c.pointer.device, c.pointer.pointer);
            Notify(c.pointer);
        }
    }
    void ClearAction(uint32_t index, uint64_t seq, bool latch, bool clearPhysical = false) {
        // Discard edges that have not reached First. Only a previously
        // published hold has a corresponding consumer to cancel.
        size_t keep = 0;
        auto& action = next.m_actions[index];
        auto* edgeData = next.m_edges.Data();
        const size_t edgeCount = next.m_edges.Size();
        for (size_t i = 0; i < edgeCount; ++i) {
            if (edgeData[i].action != action.action) {
                edgeData[keep++] = edgeData[i];
            }
        }
        while (next.m_edges.Size() > keep) {
            next.m_edges.PopBack();
        }
        for (uint32_t i = 0; i < map.Bindings().Size(); ++i) {
            if (actionIndex[i] == index) {
                for (auto& c : controls[i]) {
                    const auto kind = map.Bindings()[i].device;
                    if (clearPhysical) {
                        // On blur / host suspend, OS keyup will not arrive if the user
                        // releases keys while unfocused. Always clear digital physical/latch
                        // bits so returning from Alt-Tab never swallows the first keypress;
                        // preserve analogLatch only for polled analog axes when requested.
                        const bool keepAnalogLatch =
                            latch && kind != DeviceKind::Touch && kind != DeviceKind::Mouse &&
                            (c.analogLatch || c.sample.value.LengthSquared() > 0);
                        c = {};
                        c.analogLatch = keepAnalogLatch;
                    } else if (latch && kind != DeviceKind::Touch && kind != DeviceKind::Mouse) {
                        c.latch = c.physical;
                        c.analogLatch = c.analogLatch || c.sample.value.LengthSquared() > 0;
                        c.sample = {};
                    } else {
                        c = {};
                    }
                }
            }
        }
        buffers[index] = {};
        action = published.m_actions[index];
        action.justPressed = false;
        action.justReleased = false;
        action.buffered = false;
        Update(index, seq, true);
    }
    void Reset(uint64_t seq, bool latch = false, bool clearPhysical = true) {
        CancelPointers(seq);
        queue.ClearAllPressedPointers();
        ClearHoverState();
        pendingWheel = {};
        for (uint32_t i = 0; i < kDeviceLimit; ++i) {
            physicalModKeys[i] = 0u;
            if (clearPhysical) {
                for (auto& word : physicalKeys[i]) word = 0u;
            }
        }
        hostLockModifiers = kModNone;
        next.m_edges.Clear();
        nextUiCount = 0;
        for (uint32_t i = 0; i < next.m_count; ++i) {
            ClearAction(i, seq, latch, clearPhysical);
        }
        if (clearPhysical) {
            next.m_focusLost = true;
            for (uint32_t i = 0; i < kMaxActions; ++i) {
                consumedPublished[i] = true;
            }
        }
        if (boundMatcher != nullptr) {
            boundMatcher->OnFocusLost();
        }
        if (rebind.Active()) {
            rebind.state = RebindState::Canceled;
        }
    }
    void Disconnect(uint32_t device, uint64_t seq) {
        if (device >= kDeviceLimit) {
            return;
        }
        CancelPointers(seq, device);
        ProjectTouches(seq, true);
        physicalModKeys[device] = 0u;
        for (auto& word : physicalKeys[device]) word = 0u;
        if (hasHover && hoverDevice.index == device) {
            ClearHoverState();
        }
        ProjectMouse(seq, true);
        if (rebind.Active() && rebind.device.index == device) {
            rebind.state = RebindState::Canceled;
        }
        bool changed[kMaxActions]{};
        for (uint32_t i = 0; i < map.Bindings().Size(); ++i) {
            const auto& b = map.Bindings()[i];
            if (IsTouchSlot(b) || IsMouseHover(b)) {
                continue;
            }
            auto& c = controls[i][device];
            if (c.sample.binding || c.physical) {
                changed[actionIndex[i]] = true;
            }
            c = {};
        }
        for (uint32_t i = 0; i < next.m_count; ++i) {
            if (changed[i]) {
                buffers[i] = {};
                Update(i, seq, true);
            }
        }
    }
    void EnterWorld(uint64_t world) noexcept {
        if (scope.world == world) {
            return;
        }
        DiscardCandidate();
        // Cancel only previously captured pointers. Do not hit-test or publish
        // queued clicks. Pending key releases and pad neutral samples still
        // matter for latches, even when no action has reached the game yet.
        Reset(queue.Sequence(), true, false);
        RawEvent raw{};
        while (queue.Pop(raw)) {
            const auto kind = raw.event.kind;
            if (kind == EventKind::Connect || kind == EventKind::Disconnect ||
                kind == EventKind::FocusLost || kind == EventKind::Resync) {
                (void)Route(raw);
            } else if (raw.source != DeviceKind::Mouse && raw.source != DeviceKind::Touch && !raw.event.repeat) {
                ObserveKey(raw);
                ControlEvent(raw, false, kModAll, true);
            }
        }
        scope.world = world;
        // Reuse the reserved edge stores and advance neither the clock nor
        // the device generations. No stale edge, gesture or command is valid.
        const auto tick = published.m_tick;
        next.m_edges.Clear();
        next.m_tick = tick;
        next.m_touchCount = 0;
        next.m_wheelX = next.m_wheelY = next.m_hoverX = next.m_hoverY = 0;
        next.m_hoverTarget = 0;
        next.m_modifiers = kModNone;
        next.m_hasHover = false;
        next.m_focusLost = false;
        Setup();
        CopyFrame(published, next);
        CopyFrame(candidate, next);
        if (boundMatcher != nullptr) {
            boundMatcher->OnFocusLost();
        }
        nextUiCount = candidateUiCount = publishedUiCount = 0;
        candidateUiCursor = publishedUiCursor = 0;
        logicalReady = edgeOverflow = uiCommandOverflow = latchNextFocusReset = false;
        lastInjectedTick = 0;
        for (uint32_t i = 0; i < kMaxActions; ++i) {
            buffers[i] = candidateBuffersSnapshot[i] = {};
            candidateConsumed[i] = consumedPublished[i] = false;
        }
    }
    void ClearPointerControls(uint64_t seq) {
        bool changed[kMaxActions]{};
        for (uint32_t i = 0; i < map.Bindings().Size(); ++i) {
            auto kind = map.Bindings()[i].device;
            if (kind != DeviceKind::Mouse && kind != DeviceKind::Touch) {
                continue;
            }
            for (auto& control : controls[i]) {
                if (control.sample.binding || control.physical) {
                    changed[actionIndex[i]] = true;
                }
                control = {};
            }
        }
        for (uint32_t i = 0; i < next.m_count; ++i) {
            if (changed[i]) {
                if (next.m_actions[i].pointer) {
                    ClearAction(i, seq, false);
                } else {
                    buffers[i] = {};
                    Update(i, seq, true);
                }
            }
        }
    }
    void SurfaceChanged() {
        const uint64_t seq = queue.Sequence();
        CancelPointers(seq);
        ClearHoverState();
        ClearPointerControls(seq);
    }
    void ApplyModalBarrier() {
        if (!modalChangePending || phase != StepPhase::Idle) return;
        modalChangePending = false;
        // Drop held shortcuts and pre-barrier wheel input, even when changing
        // between two modal windows that use the same action group.
        modalBarrier = true;
        modalGroup = kGlobalContextGroup;
        pendingWheel = {};
        ContextChanged(true);
        modalBarrier = nextModalBarrier;
        modalGroup = nextModalGroup;
        if (boundMatcher != nullptr && modalBarrier) {
            boundMatcher->ResetState();
        }
    }
    void LatchHeldModifiers() noexcept {
        // Keep physicalKeys until Up, but do not let a modifier held by the
        // previous input context participate in a new gameplay chord.
        for (auto& bits : physicalModKeys) bits = 0u;
    }
    void ContextChanged(bool modal = false) {
        if (modal) LatchHeldModifiers();
        ++contextRevision;
        CancelPointers(queue.Sequence(), kNoSlot, true, modal);
        ProjectTouches(queue.Sequence(), true);
        ProjectMouse(queue.Sequence(), true);
        for (uint32_t i = 0; i < next.m_count; ++i) {
            if (Blocked(i)) {
                ClearAction(i, queue.Sequence(), true, false);
            }
        }
    }
    void ControlEvent(const RawEvent& raw, bool pointerHeld = false, uint8_t effectiveMods = kModNone,
                      bool latchOnly = false) {
        const auto& e = raw.event;
        for (uint32_t i = 0; i < map.Bindings().Size(); ++i) {
            ++metrics.bindingsVisited;
            const auto& b = map.Bindings()[i];
            // These channels are sampled from the routed event, never its raw numeric code.
            if (IsTouchSlot(b) || IsMouseHover(b) || IsMouseWheelY(b)) {
                continue;
            }
            const uint8_t bit = ControlBit(b, e.code);
            if (!bit || b.device != raw.source || (b.padSlot != kNoSlot && b.padSlot != raw.padSlot)) {
                continue;
            }
            const uint32_t index = actionIndex[i];
            const auto type = map.Actions()[index].type;
            auto& c = controls[i][e.device.index];
            const bool blocked = latchOnly || Blocked(index);
            Sample result{};
            if (type == ActionValueType::Pointer) {
                if (e.kind == EventKind::Axis) {
                    continue;
                }
                if (pointerHeld && !blocked) {
                    result = {e.value, true, raw.sequence, b.stableBindingId};
                }
            } else if (e.kind == EventKind::Axis) {
                if (b.negativeCode) {
                    continue;
                }
                result = Process(b, type, e.value, c.sample.held, raw.sequence);
                if (blocked || c.analogLatch) {
                    // Release is measured in the same deadzone as the binding.
                    c.analogLatch = type == ActionValueType::Button ? AbsFloat(e.value.x) > b.calibration.inner
                                                                    : result.value.x != 0 || result.value.y != 0;
                    result = {};
                }
            } else {
                if (e.kind != EventKind::Down && e.kind != EventKind::Up && e.kind != EventKind::Cancel) {
                    continue;
                }
                if (e.kind == EventKind::Down) {
                    if (b.requiredModifiers != kModNone &&
                        (effectiveMods & b.requiredModifiers) != b.requiredModifiers) {
                        continue;
                    }
                    if (c.physical & bit) {
                        continue;
                    }
                    c.physical |= bit;
                    if (blocked) {
                        c.latch |= bit;
                    }
                } else {
                    c.physical &= ~bit;
                    c.latch &= ~bit;
                }
                if (!blocked) {
                    result = Process(b, type, Composite(c.physical & ~c.latch), c.sample.held, raw.sequence);
                }
            }
            if (c.sample.held == result.held && c.sample.value.x == result.value.x &&
                c.sample.value.y == result.value.y) {
                continue;
            }
            c.sample = result;
            Update(index, raw.sequence, e.kind == EventKind::Cancel, UsToNsSaturating(raw.timestampUs));
        }
    }
    void ProjectPointer(uint32_t i, Vec2 pos, bool held, uint64_t seq, bool cancel) {
        const uint32_t index = actionIndex[i];
        if (Blocked(index)) {
            return;
        }
        // One logical sample per binding across all devices. Resolve the active source
        // from captures before updating the action, so slot reassignment is atomic.
        auto& sample = controls[i][0].sample;
        if (sample.held != held || sample.value.x != pos.x || sample.value.y != pos.y) {
            sample = {pos, held, seq, map.Bindings()[i].stableBindingId};
            Update(index, seq, cancel);
        }
    }
    void ProjectTouches(uint64_t seq, bool cancel) {
        if (!hasTouchSlots) {
            return;
        }
        static_assert(kTouchSlotCount == ActionFrame::kMaxTouchPoints);
        const Capture* slots[kTouchSlotCount]{};
        for (const auto& c : captures) {
            if (!c.active || c.kind != DeviceKind::Touch || c.pointer.target) {
                continue;
            }
            const Capture* insert = &c;
            for (auto& slot : slots) {
                if (!slot) {
                    slot = insert;
                    break;
                }
                if (insert->pointer.pointer < slot->pointer.pointer) {
                    const auto* previous = slot;
                    slot = insert;
                    insert = previous;
                }
            }
        }
        for (uint32_t i = 0; i < map.Bindings().Size(); ++i) {
            const auto& b = map.Bindings()[i];
            if (IsTouchSlot(b)) {
                const auto* c = slots[b.primaryCode - kTouchSlotBase];
                ProjectPointer(i, c ? c->pointer.logical : Vec2{}, c != nullptr, seq, cancel);
            }
        }
    }
    void ProjectMouse(uint64_t seq, bool cancel) {
        if (!hasHoverBinding) {
            return;
        }
        const Capture* active = nullptr;
        for (const auto& c : captures) {
            if (c.active && c.kind == DeviceKind::Mouse && !c.pointer.target &&
                (!active || active->pointer.sequence < c.pointer.sequence)) {
                active = &c;
            }
        }
        const Vec2 pos = active ? active->pointer.logical : (hasHover && !hoverTarget ? hoverDesign : Vec2{});
        for (uint32_t i = 0; i < map.Bindings().Size(); ++i) {
            if (IsMouseHover(map.Bindings()[i])) {
                ProjectPointer(i, pos, active != nullptr, seq, cancel);
            }
        }
    }
    void ClearWheelSamples(uint64_t seq) {
        if (!hasWheelBinding) {
            return;
        }
        for (uint32_t i = 0; i < map.Bindings().Size(); ++i) {
            if (!IsMouseWheelY(map.Bindings()[i])) {
                continue;
            }
            bool changed = false;
            for (auto& c : controls[i]) {
                changed |= c.sample.binding != 0;
                c = {};
            }
            if (changed) {
                Update(actionIndex[i], seq);
            }
        }
    }
    void Wheel(const RawEvent& raw, uint8_t effectiveMods) {
        const auto& e = raw.event;
        uint64_t target = 0;
        for (const auto& p : captures) {
            if (p.active && p.pointer.device == e.device && p.pointer.target != 0u) {
                target = p.pointer.target;
                break;
            }
        }
        if (target == 0u && hasHover && layout.active && !layout.minimized && layout.scaleFactor > 0.0f) {
            target = CallHitTest(hoverDesign);
        }
        PointerEvent pe{e.device,
                        e.pointer,
                        target,
                        hasHover ? hoverDesign : Vec2{},
                        EventKind::Wheel,
                        raw.sequence,
                        raw.stamp.targetTick,
                        e.code,
                        false,
                        e.value,
                        effectiveMods};
        Notify(pe);
        if (target == 0u) {
            pendingWheel.x = ClampWheel(pendingWheel.x + e.value.x);
            pendingWheel.y = ClampWheel(pendingWheel.y + e.value.y);
            if (hasWheelBinding && e.value.y != 0.0f) {
                for (uint32_t i = 0; i < map.Bindings().Size(); ++i) {
                    const auto& b = map.Bindings()[i];
                    if (IsMouseWheelY(b) && !Blocked(actionIndex[i])) {
                        auto& c = controls[i][e.device.index];
                        c.wheelY = ClampWheel(c.wheelY + e.value.y);
                        c.sample = Process(b, ActionValueType::Axis1D, {c.wheelY, 0.0f}, c.sample.held, raw.sequence);
                        Update(actionIndex[i], raw.sequence, false, UsToNsSaturating(raw.timestampUs));
                    }
                }
            }
        }
    }
    Result<void> Pointer(RawEvent raw, uint8_t effectiveMods) {
        auto& e = raw.event;
        if (raw.source == DeviceKind::Touch) {
            Capture* active = nullptr;
            Capture* freeSlot = nullptr;
            for (auto& p : captures) {
                if (!p.active) {
                    if (!freeSlot) {
                        freeSlot = &p;
                    }
                    continue;
                }
                if (p.pointer.device == e.device && p.pointer.pointer == e.pointer) {
                    active = &p;
                }
            }
            if (e.kind == EventKind::Cancel) {
                if (!active) {
                    return {};
                }
                active->clickEligible = false;
                auto& point = active->pointer;
                if (layout.active && !layout.minimized && layout.scaleFactor > 0.0f) {
                    auto pos = layout.HostToDesign(e.value);
                    if (!pos.IsInside()) {
                        pos.designPos = (e.value - layout.viewportOffset) / layout.scaleFactor;
                    }
                    if (isfinite(pos.designPos.x) && isfinite(pos.designPos.y)) {
                        point.logical = pos.designPos;
                    }
                }
                point.kind = EventKind::Cancel;
                point.sequence = raw.sequence;
                point.tick = raw.stamp.targetTick;
                point.code = active->code;
                point.clickEligible = false;
                point.modifiers = effectiveMods;
                Notify(point);
                active->active = false;
                queue.ClearPressedPointer(active->pointer.device, active->pointer.pointer);
                if (!point.target) {
                    ReleaseGamePointerControl(e.device, raw.source, active->code, raw.sequence);
                }
                return {};
            }
            auto pos = layout.HostToDesign(e.value);
            if (!active && !pos.IsInside()) {
                return {};
            }
            if (!layout.active || layout.minimized || layout.scaleFactor <= 0.0f) {
                return {};
            }
            if (!pos.IsInside()) {
                pos.designPos = (e.value - layout.viewportOffset) / layout.scaleFactor;
            }
            if (!isfinite(pos.designPos.x) || !isfinite(pos.designPos.y)) {
                return Bad(ErrorCode::InvalidArgument, "pointer bounds");
            }
            if (e.kind == EventKind::Down) {
                if (active) {
                    return {};
                }
                if (!freeSlot) {
                    return Bad(ErrorCode::OutOfCapacity, "pointer capacity");
                }
                uint64_t target = CallHitTest(pos.designPos);
                if (!target && PointerBlocked(raw.source, e.code)) {
                    return {};
                }
                bool clickEligible = target != 0;
                if (target != 0) {
                    for (auto& other : captures) {
                        if (other.active && other.pointer.target == target) {
                            other.clickEligible = false;
                            other.pointer.clickEligible = false;
                            clickEligible = false;
                        }
                    }
                }
                *freeSlot = {{e.device,
                              e.pointer,
                              target,
                              pos.designPos,
                              e.kind,
                              raw.sequence,
                              raw.stamp.targetTick,
                              e.code,
                              clickEligible,
                              {},
                              effectiveMods},
                             e.code,
                             raw.source,
                             clickEligible,
                             true};
                active = freeSlot;
                UpdateCapturePeak();
            }
            if (!active) {
                return {};
            }
            if (active->pointer.target != 0 && active->clickEligible &&
                (e.kind == EventKind::TouchMove || e.kind == EventKind::Up)) {
                if (!pos.IsInside()) {
                    active->clickEligible = false;
                } else if (hooks.hitTest) {
                    if (CallHitTest(pos.designPos) != active->pointer.target) {
                        active->clickEligible = false;
                    }
                }
            }
            auto& point = active->pointer;
            point.logical = pos.designPos;
            point.kind = e.kind;
            point.sequence = raw.sequence;
            point.tick = raw.stamp.targetTick;
            point.code = active->code;
            point.clickEligible = active->clickEligible;
            point.modifiers = effectiveMods;
            Notify(point);
            const bool release = (e.kind == EventKind::Up);
            if (release) {
                active->active = false;
                queue.ClearPressedPointer(active->pointer.device, active->pointer.pointer);
            }
            if (point.target) {
                return {};
            }
            e.code = active->code;
            e.value = pos.designPos;
            if (release) {
                ReleaseGamePointerControl(e.device, raw.source, e.code, raw.sequence, e.kind);
                return {};
            }
            ControlEvent(raw, true, effectiveMods);
            return {};
        }

        // DeviceKind::Mouse: supports hover tracking, primary UI capture isolation, and
        // concurrent mouse buttons (e.g. MouseLeft + MouseRight) on the game surface.
        Capture* uiCapture = nullptr;
        Capture* exactCapture = nullptr;
        Capture* firstGameCapture = nullptr;
        Capture* freeSlot = nullptr;
        for (auto& p : captures) {
            if (!p.active) {
                if (!freeSlot) {
                    freeSlot = &p;
                }
                continue;
            }
            if (p.pointer.device == e.device && p.pointer.pointer == e.pointer) {
                if (p.pointer.target != 0u) {
                    uiCapture = &p;
                } else if (!firstGameCapture) {
                    firstGameCapture = &p;
                }
                if (p.code == e.code) {
                    exactCapture = &p;
                }
            }
        }
        const bool hasAnyCapture = (uiCapture != nullptr || firstGameCapture != nullptr);

        if (e.kind == EventKind::Cancel) {
            if (!hasAnyCapture) {
                return {};
            }
            if (e.code == 0u) {
                for (auto& c : captures) {
                    if (!c.active || c.pointer.device != e.device || c.pointer.pointer != e.pointer) {
                        continue;
                    }
                    const uint64_t target = c.pointer.target;
                    const uint32_t code = c.code;
                    c.clickEligible = false;
                    c.pointer.kind = EventKind::Cancel;
                    c.pointer.sequence = raw.sequence;
                    c.pointer.tick = raw.stamp.targetTick;
                    c.pointer.clickEligible = false;
                    c.pointer.modifiers = effectiveMods;
                    c.active = false;
                    Notify(c.pointer);
                    if (target == 0u) {
                        ReleaseGamePointerControl(e.device, raw.source, code, raw.sequence);
                    }
                }
                queue.ClearPressedPointer(e.device, e.pointer);
                return {};
            }
            Capture* targetCap = (uiCapture != nullptr) ? (uiCapture->code == e.code ? uiCapture : nullptr) : exactCapture;
            if (!targetCap) {
                return {};
            }
            const uint64_t target = targetCap->pointer.target;
            const uint32_t code = targetCap->code;
            targetCap->clickEligible = false;
            targetCap->pointer.kind = EventKind::Cancel;
            targetCap->pointer.sequence = raw.sequence;
            targetCap->pointer.tick = raw.stamp.targetTick;
            targetCap->pointer.clickEligible = false;
            targetCap->pointer.modifiers = effectiveMods;
            targetCap->active = false;
            Notify(targetCap->pointer);
            if (!HasActiveCaptureOn(e.device, e.pointer)) {
                queue.ClearPressedPointer(e.device, e.pointer);
            }
            if (target == 0u) {
                ReleaseGamePointerControl(e.device, raw.source, code, raw.sequence);
            }
            return {};
        }

        auto pos = layout.HostToDesign(e.value);
        if (!hasAnyCapture && !pos.IsInside()) {
            if (e.kind == EventKind::MouseMove) {
                ClearHoverState();
            }
            return {};
        }
        if (!layout.active || layout.minimized || layout.scaleFactor <= 0.0f) {
            return {};
        }
        if (!pos.IsInside()) {
            pos.designPos = (e.value - layout.viewportOffset) / layout.scaleFactor;
        }
        if (!isfinite(pos.designPos.x) || !isfinite(pos.designPos.y)) {
            return Bad(ErrorCode::InvalidArgument, "pointer bounds");
        }

        if (e.kind == EventKind::Down) {
            // Secondary button press while UI widget owns primary capture is ignored.
            if (uiCapture != nullptr || exactCapture != nullptr) {
                return {};
            }
            if (!freeSlot) {
                return Bad(ErrorCode::OutOfCapacity, "pointer capacity");
            }
            const uint64_t target = (firstGameCapture != nullptr) ? 0u : CallHitTest(pos.designPos);
            if (!target && PointerBlocked(raw.source, e.code)) {
                return {};
            }
            bool clickEligible = target != 0;
            if (target != 0) {
                for (auto& other : captures) {
                    if (other.active && other.pointer.target == target) {
                        other.clickEligible = false;
                        other.pointer.clickEligible = false;
                        clickEligible = false;
                    }
                }
            }
            *freeSlot = {{e.device,
                          e.pointer,
                          target,
                          pos.designPos,
                          e.kind,
                          raw.sequence,
                          raw.stamp.targetTick,
                          e.code,
                          clickEligible,
                          {},
                          effectiveMods},
                         e.code,
                         raw.source,
                         clickEligible,
                         true};
            UpdateCapturePeak();
            hasHover = true;
            hoverDesign = pos.designPos;
            hoverTarget = target;
            hoverDevice = e.device;
            Notify(freeSlot->pointer);
            if (target == 0u) {
                e.code = freeSlot->code;
                e.value = pos.designPos;
                ControlEvent(raw, true, effectiveMods);
            }
            return {};
        }

        if (e.kind == EventKind::MouseMove) {
            if (!hasAnyCapture) {
                const uint64_t target = CallHitTest(pos.designPos);
                hasHover = true;
                hoverDesign = pos.designPos;
                hoverTarget = target;
                hoverDevice = e.device;
                Notify({e.device,
                        e.pointer,
                        target,
                        pos.designPos,
                        e.kind,
                        raw.sequence,
                        raw.stamp.targetTick,
                        e.code,
                        false,
                        {},
                        effectiveMods});
                return {};
            }
            if (uiCapture != nullptr) {
                if (uiCapture->clickEligible) {
                    if (!pos.IsInside()) {
                        uiCapture->clickEligible = false;
                    } else if (hooks.hitTest && CallHitTest(pos.designPos) != uiCapture->pointer.target) {
                        uiCapture->clickEligible = false;
                    }
                }
                auto& point = uiCapture->pointer;
                point.logical = pos.designPos;
                point.kind = e.kind;
                point.sequence = raw.sequence;
                point.tick = raw.stamp.targetTick;
                point.code = uiCapture->code;
                point.clickEligible = uiCapture->clickEligible;
                point.modifiers = effectiveMods;
                hasHover = true;
                hoverDesign = pos.designPos;
                hoverTarget = point.target;
                hoverDevice = e.device;
                Notify(point);
                return {};
            }
            // One or more concurrent game-surface mouse button captures active.
            hasHover = true;
            hoverDesign = pos.designPos;
            hoverTarget = 0u;
            hoverDevice = e.device;
            for (auto& c : captures) {
                if (!c.active || c.pointer.device != e.device || c.pointer.pointer != e.pointer ||
                    c.pointer.target != 0u) {
                    continue;
                }
                c.pointer.logical = pos.designPos;
                c.pointer.kind = e.kind;
                c.pointer.sequence = raw.sequence;
                c.pointer.tick = raw.stamp.targetTick;
                c.pointer.code = c.code;
                c.pointer.clickEligible = false;
                c.pointer.modifiers = effectiveMods;
            }
            Notify(firstGameCapture->pointer);
            for (auto& c : captures) {
                if (!c.active || c.pointer.device != e.device || c.pointer.pointer != e.pointer ||
                    c.pointer.target != 0u) {
                    continue;
                }
                RawEvent moveRaw = raw;
                moveRaw.event.code = c.code;
                moveRaw.event.value = pos.designPos;
                ControlEvent(moveRaw, true, effectiveMods);
            }
            return {};
        }

        if (e.kind == EventKind::Up) {
            if (uiCapture != nullptr) {
                if (e.code != uiCapture->code) {
                    return {};
                }
                if (uiCapture->clickEligible) {
                    if (!pos.IsInside()) {
                        uiCapture->clickEligible = false;
                    } else if (hooks.hitTest && CallHitTest(pos.designPos) != uiCapture->pointer.target) {
                        uiCapture->clickEligible = false;
                    }
                }
                auto& point = uiCapture->pointer;
                point.logical = pos.designPos;
                point.kind = e.kind;
                point.sequence = raw.sequence;
                point.tick = raw.stamp.targetTick;
                point.code = uiCapture->code;
                point.clickEligible = uiCapture->clickEligible;
                point.modifiers = effectiveMods;
                hasHover = true;
                hoverDesign = pos.designPos;
                hoverTarget = point.target;
                hoverDevice = e.device;
                Notify(point);
                uiCapture->active = false;
                queue.ClearPressedPointer(e.device, e.pointer);
                return {};
            }
            if (!exactCapture) {
                return {};
            }
            auto& point = exactCapture->pointer;
            point.logical = pos.designPos;
            point.kind = e.kind;
            point.sequence = raw.sequence;
            point.tick = raw.stamp.targetTick;
            point.code = exactCapture->code;
            point.clickEligible = false;
            point.modifiers = effectiveMods;
            hasHover = true;
            hoverDesign = pos.designPos;
            hoverTarget = 0u;
            hoverDevice = e.device;
            Notify(point);
            const uint32_t releasedCode = exactCapture->code;
            exactCapture->active = false;
            if (!HasActiveCaptureOn(e.device, e.pointer)) {
                queue.ClearPressedPointer(e.device, e.pointer);
            }
            e.code = releasedCode;
            e.value = pos.designPos;
            ReleaseGamePointerControl(e.device, raw.source, releasedCode, raw.sequence, e.kind);
            return {};
        }
        return {};
    }
    Result<void> Route(const RawEvent& raw);
    Result<void> Pump();
    void CopyFrame(ActionFrame& to, const ActionFrame& from) {
        to.m_tick = from.m_tick;
        to.m_scope = from.m_scope;
        to.m_count = from.m_count;
        to.m_touchCount = from.m_touchCount;
        to.m_wheelX = from.m_wheelX;
        to.m_wheelY = from.m_wheelY;
        to.m_hoverX = from.m_hoverX;
        to.m_hoverY = from.m_hoverY;
        to.m_hoverTarget = from.m_hoverTarget;
        to.m_modifiers = from.m_modifiers;
        to.m_hasHover = from.m_hasHover;
        to.m_focusLost = from.m_focusLost;
        for (uint32_t i = 0; i < from.m_count; ++i) {
            to.m_actions[i] = from.m_actions[i];
        }
        for (uint32_t i = 0; i < from.m_touchCount; ++i) {
            to.m_touches[i] = from.m_touches[i];
        }
        to.m_edges.Clear();
        const auto edges = from.Edges();
        for (size_t i = 0; i < edges.Size(); ++i) {
            (void)to.m_edges.TryPushBack(edges[i]);
        }
    }
    Result<const ActionFrame*> BeginStep(uint64_t tick) {
        if (phase == StepPhase::CandidateOpen) {
            return Bad(ErrorCode::InvalidState, "candidate step already open");
        }
        if (!tick || tick != published.m_tick + 1) {
            return Bad(ErrorCode::InvalidArgument, "nonconsecutive tick");
        }
        if (phase == StepPhase::RollbackPendingRetry) {
            if (candidate.m_tick != tick) {
                return Bad(ErrorCode::InvalidState, "candidate retry tick mismatch");
            }
            for (uint32_t i = 0; i < kMaxActions; ++i) {
                buffers[i] = candidateBuffersSnapshot[i];
                candidateConsumed[i] = false;
            }
            candidateUiCursor = 0;
            phase = StepPhase::CandidateOpen;
            if (boundMatcher != nullptr) {
                (void)boundMatcher->BeginStepTransaction(tick);
            }
            return &candidate;
        }
        if (mode == InputSource::LogicalReplay) {
            if (!logicalReady) {
                return Bad(ErrorCode::InvalidState, "missing logical frame");
            }
            for (uint32_t i = 0; i < kMaxActions; ++i) {
                candidateBuffersSnapshot[i] = buffers[i];
                candidateConsumed[i] = false;
            }
            CopyFrame(candidate, next);
            candidate.m_tick = tick;
            candidateUiCount = nextUiCount;
            for (uint32_t i = 0; i < candidateUiCount; ++i) {
                candidateUiCommands[i] = nextUiCommands[i];
            }
            candidateUiCursor = 0;
            phase = StepPhase::CandidateOpen;
            if (boundMatcher != nullptr) {
                (void)boundMatcher->BeginStepTransaction(tick);
            }
            return &candidate;
        }
        auto r = Pump();
        if (!r) {
            return r.GetError();
        }
        for (uint32_t i = 0; i < kMaxActions; ++i) {
            candidateBuffersSnapshot[i] = buffers[i];
            candidateConsumed[i] = false;
        }
        CopyFrame(candidate, next);
        candidate.m_tick = tick;
        candidate.m_modifiers = ComputeModifiers();
        candidate.m_wheelX = Quantize(pendingWheel.x, true);
        candidate.m_wheelY = Quantize(pendingWheel.y, true);
        candidate.m_hasHover = hasHover;
        candidate.m_hoverX = hasHover ? Quantize(hoverDesign.x, true) : 0;
        candidate.m_hoverY = hasHover ? Quantize(hoverDesign.y, true) : 0;
        candidate.m_hoverTarget = hasHover ? hoverTarget : 0u;
        PopulateTouchSnapshot(candidate);
        for (uint32_t i = 0; i < candidate.m_count; ++i) {
            auto& a = candidate.m_actions[i];
            if (a.held && a.heldTicks != UINT32_MAX) {
                ++a.heldTicks;
            }
            a.buffered = buffers[i].expires >= tick && !buffers[i].consumed;
        }
        candidateUiCount = nextUiCount;
        for (uint32_t i = 0; i < candidateUiCount; ++i) {
            candidateUiCommands[i] = nextUiCommands[i];
        }
        candidateUiCursor = 0;
        const uint32_t candEdges = static_cast<uint32_t>(candidate.m_edges.Size());
        if (candEdges > peakEdgeCount) {
            peakEdgeCount = candEdges;
        }
        if (candidateUiCount > peakUiCommandCount) {
            peakUiCommandCount = candidateUiCount;
        }
        phase = StepPhase::CandidateOpen;
        if (boundMatcher != nullptr) {
            (void)boundMatcher->BeginStepTransaction(tick);
        }
        return &candidate;
    }
    Result<const ActionFrame*> CommitStep(uint64_t tick) {
        if (phase != StepPhase::CandidateOpen || candidate.m_tick != tick) {
            return Bad(ErrorCode::InvalidState, "no matching open candidate");
        }
        if (mode == InputSource::LogicalReplay) {
            logicalReady = false;
        } else if (rebind.Active() && tick >= rebind.deadline) {
            rebind.state = RebindState::Canceled;
        }
        CopyFrame(published, candidate);
        publishedUiCount = candidateUiCount;
        publishedUiCursor = candidateUiCursor;
        for (uint32_t i = 0; i < publishedUiCount; ++i) {
            publishedUiCommands[i] = candidateUiCommands[i];
        }
        next.m_edges.Clear();
        next.m_focusLost = false;
        nextUiCount = 0;
        pendingWheel = {};
        for (uint32_t i = 0; i < next.m_count; ++i) {
            next.m_actions[i].justPressed = false;
            next.m_actions[i].justReleased = false;
            next.m_actions[i].heldTicks = candidate.m_actions[i].heldTicks;
            consumedPublished[i] = candidateConsumed[i];
            if (mode == InputSource::LogicalReplay) {
                buffers[i] = {published.m_actions[i].buffered && !candidateConsumed[i] ? tick : 0,
                              candidateConsumed[i], tick};
            } else if (candidateConsumed[i] && buffers[i].pressTick <= tick) {
                buffers[i].consumed = true;
            }
        }
        candidateUiCount = 0;
        candidateUiCursor = 0;
        phase = StepPhase::Idle;
        if (boundMatcher != nullptr) {
            (void)boundMatcher->CommitStepTransaction(tick);
        }
        // Keep the candidate immutable across retries. Stage wheel release for the
        // following tick only after publication, preserving any held keyboard axis.
        if (mode != InputSource::LogicalReplay) {
            ClearWheelSamples(queue.Sequence());
        }
        ApplyModalBarrier();
        return &published;
    }
    Result<void> RollbackStep(uint64_t tick) {
        if (phase != StepPhase::CandidateOpen || candidate.m_tick != tick) {
            return Bad(ErrorCode::InvalidState, "no matching open candidate");
        }
        for (uint32_t i = 0; i < kMaxActions; ++i) {
            buffers[i] = candidateBuffersSnapshot[i];
            candidateConsumed[i] = false;
        }
        candidateUiCursor = 0;
        phase = StepPhase::RollbackPendingRetry;
        if (boundMatcher != nullptr) {
            (void)boundMatcher->RollbackStepTransaction(tick);
        }
        return {};
    }
    void DiscardCandidate() {
        if (phase == StepPhase::Idle) {
            return;
        }
        for (uint32_t i = 0; i < kMaxActions; ++i) {
            buffers[i] = candidateBuffersSnapshot[i];
            candidateConsumed[i] = false;
        }
        candidateUiCount = 0;
        candidateUiCursor = 0;
        nextUiCount = 0;
        pendingWheel = {};
        next.m_edges.Clear();
        next.m_focusLost = false;
        for (uint32_t i = 0; i < next.m_count; ++i) {
            next.m_actions[i] = published.m_actions[i];
            next.m_actions[i].justPressed = false;
            next.m_actions[i].justReleased = false;
            next.m_actions[i].buffered = false;
        }
        logicalReady = false;
        phase = StepPhase::Idle;
        if (boundMatcher != nullptr) {
            boundMatcher->DiscardStepTransaction();
        }
        if (mode != InputSource::LogicalReplay) {
            ClearWheelSamples(queue.Sequence());
        }
        ApplyModalBarrier();
    }
    Result<const ActionFrame*> Step(uint64_t tick) {
        auto begun = BeginStep(tick);
        if (!begun) {
            return begun.GetError();
        }
        return CommitStep(tick);
    }
    Result<void> Logical(const ActionFrame& frame, Span<const UiCommandRecord> uiCommands) {
        if (phase != StepPhase::Idle || mode != InputSource::LogicalReplay || logicalReady || frame.m_scope != scope ||
            frame.m_tick != Stamp().targetTick || !frame.m_tick || frame.m_count != next.m_count ||
            frame.m_touchCount > ActionFrame::kMaxTouchPoints ||
            frame.m_edges.Size() > ActionFrame::kEdgeCapacity) {
            return WrongSource();
        }
        if (uiCommands.Size() > kMaxUiCommands || (uiCommands.Size() && !uiCommands.Data())) {
            return Bad(ErrorCode::OutOfCapacity, "ui command capacity");
        }
        for (uint32_t i = 0; i < frame.m_count; ++i) {
            if (frame.m_actions[i].action != next.m_actions[i].action ||
                frame.m_actions[i].pointer != next.m_actions[i].pointer) {
                return Bad(ErrorCode::VersionMismatch, "frame schema", i + 1);
            }
        }
        for (size_t i = 0; i < uiCommands.Size(); ++i) {
            if ((uiCommands[i].world && uiCommands[i].world != scope.world) ||
                (uiCommands[i].targetTick && uiCommands[i].targetTick != frame.m_tick)) {
                return Bad(ErrorCode::VersionMismatch, "ui command scope or tick", uint32_t(i + 1));
            }
        }
        CopyFrame(next, frame);
        nextUiCount = uint32_t(uiCommands.Size());
        for (uint32_t i = 0; i < nextUiCount; ++i) {
            nextUiCommands[i] = uiCommands[i];
        }
        logicalReady = true;
        return {};
    }
};

Result<void> RouterState::Route(const RawEvent& raw) {
    const auto& e = raw.event;
    lastRawTimestampUs = raw.timestampUs;
    CallRecord(raw);
    if (!ObserveKey(raw)) return {};
    switch (e.kind) {
        case EventKind::Connect:
            ++activeDevices;
            if (activeDevices > peakDeviceCount) {
                peakDeviceCount = activeDevices;
            }
            return {};
        case EventKind::Disconnect:
            if (activeDevices > 0) {
                --activeDevices;
            }
            Disconnect(e.device.index, raw.sequence);
            return {};
        case EventKind::FocusLost: {
            const bool latch = latchNextFocusReset;
            latchNextFocusReset = false;
            Reset(raw.sequence, latch, true);
            return {};
        }
        case EventKind::Resync:
            latchNextFocusReset = false;
            Reset(raw.sequence, false, true);
            return {};
        default:
            break;
    }
    if (e.repeat) {
        return {};
    }
    if (raw.source == DeviceKind::Keyboard && e.device.index < kDeviceLimit) {
        const uint8_t modBit = PhysicalModKeyBit(e.code);
        if (modBit != 0u) {
            if (e.kind == EventKind::Down) {
                physicalModKeys[e.device.index] |= modBit;
            } else if (e.kind == EventKind::Up || e.kind == EventKind::Cancel) {
                physicalModKeys[e.device.index] &= static_cast<uint8_t>(~modBit);
            }
        }
    }
    if (raw.source == DeviceKind::Keyboard) {
        // Zero is a valid keyboard snapshot after the final lock is switched off.
        hostLockModifiers = static_cast<uint8_t>(e.modifiers & (kModCapsLock | kModNumLock));
    }
    const uint8_t effectiveMods = ComputeModifiers(e.modifiers);
    if (rebind.Active()) {
        if (raw.source == DeviceKind::Keyboard && e.kind == EventKind::Down && e.code == rebind.escape) {
            rebind.state = RebindState::Canceled;
            return {};
        }
        const auto& b = map.Bindings()[rebind.index];
        if (raw.source == b.device && (b.padSlot == kNoSlot || b.padSlot == raw.padSlot)) {
            if (rebind.state == RebindState::WaitingDown && e.kind == EventKind::Down) {
                rebind.device = e.device;
                rebind.code = e.code;
                rebind.state = RebindState::WaitingUp;
            } else if (rebind.state == RebindState::WaitingUp && rebind.device == e.device && rebind.code == e.code) {
                if (e.kind == EventKind::Cancel) {
                    rebind.state = RebindState::Canceled;
                }
                if (e.kind == EventKind::Up) {
                    auto result = map.Override({b.stableBindingId, e.code});
                    rebind.state = result ? RebindState::Applied : RebindState::Conflict;
                    if (!result) {
                        return result;
                    }
                    IndexPointerChannels();
                    for (auto& c : controls[rebind.index]) {
                        c = {};
                    }
                }
            }
            return {};
        }
    }
    if (e.kind == EventKind::Wheel) {
        Wheel(raw, effectiveMods);
        return {};
    }
    if (raw.source == DeviceKind::Mouse || raw.source == DeviceKind::Touch) {
        auto routed = Pointer(raw, effectiveMods);
        if (routed) {
            const bool cancel = e.kind == EventKind::Cancel;
            if (raw.source == DeviceKind::Touch) {
                ProjectTouches(raw.sequence, cancel);
            } else {
                ProjectMouse(raw.sequence, cancel);
            }
        }
        return routed;
    }
    if (e.kind == EventKind::Cancel && !e.code) {
        Disconnect(e.device.index, raw.sequence);
        return {};
    }
    ControlEvent(raw, false, effectiveMods);
    return {};
}
Result<void> RouterState::Pump() {
    RawEvent raw{};
    Error first{};
    while (queue.Pop(raw)) {
        auto routed = Route(raw);
        if (!routed && first.IsOk()) {
            first = routed.GetError();
        }
        if (edgeOverflow || uiCommandOverflow || routed.Code() == ErrorCode::OutOfCapacity) {
            if (edgeOverflow) {
                ++metrics.edgeOverflowResyncs;
            } else if (uiCommandOverflow) {
                ++metrics.uiCommandOverflows;
            } else {
                ++metrics.captureOverflowResyncs;
            }
            ++routerResyncs;
            ++routerDropped;
            edgeOverflow = false;
            uiCommandOverflow = false;
            RawEvent discard{};
            while (queue.Pop(discard)) {
                ++routerDropped;
            }
            Reset(raw.sequence, false);
            if (first.IsOk()) {
                first = Bad(ErrorCode::OutOfCapacity, "capacity resynchronized");
            }
            break;
        }
    }
    return first;
}
InputRouter::InputRouter() = default;
InputRouter::~InputRouter() {
    Shutdown();
}
void InputRouter::Shutdown() {
    if (m_state && m_state->boundMatcher != nullptr) {
        m_state->boundMatcher->m_boundRouter = nullptr;
        m_state->boundMatcher = nullptr;
    }
    if (m_owner) {
        m_owner->router = nullptr;
        m_owner = {};
    }
    m_state = {};
}
void InputRouter::DetachSequenceMatcher(InputSequenceMatcher* matcher) noexcept {
    if (m_state && m_state->boundMatcher == matcher) {
        m_state->boundMatcher = nullptr;
    }
}
Result<void> InputRouter::BindSequenceMatcher(InputSequenceMatcher* matcher) {
    if (!m_state) {
        return WrongSource();
    }
    auto& s = *m_state;
    if (s.inCallback) {
        return ReentrantError();
    }
    if (s.phase != StepPhase::Idle) {
        return Bad(ErrorCode::InvalidState, "cannot bind sequence matcher during pending step");
    }
    if (s.boundMatcher == matcher) {
        return {};
    }
    if (matcher != nullptr && matcher->m_boundRouter != nullptr && matcher->m_boundRouter != this) {
        return Bad(ErrorCode::InvalidState, "sequence matcher already bound to another router");
    }
    if (s.boundMatcher != nullptr) {
        s.boundMatcher->m_boundRouter = nullptr;
        s.boundMatcher = nullptr;
    }
    if (matcher != nullptr) {
        s.boundMatcher = matcher;
        matcher->m_boundRouter = this;
    }
    return {};
}
InputSequenceMatcher* InputRouter::BoundSequenceMatcher() const noexcept {
    return m_state ? m_state->boundMatcher : nullptr;
}
Result<uint32_t> InputRouter::EvaluateCandidateCombos(InputSequenceMatcher& matcher, uint64_t timestampNs,
                                                      Span<ComboMatch> outMatches) {
    if (!m_state) {
        return WrongSource();
    }
    auto& s = *m_state;
    if (s.inCallback) {
        return ReentrantError();
    }
    if (s.phase != StepPhase::CandidateOpen) {
        return Bad(ErrorCode::InvalidState, "no open candidate frame");
    }
    const uint32_t hitCount = matcher.EvaluateFrame(s.candidate, timestampNs, outMatches);
    const Span<const ActionId> consumed = matcher.LastConsumedActions();
    for (size_t i = 0u; i < consumed.Size(); ++i) {
        (void)ConsumeBuffered(consumed[i]);
    }
    return hitCount;
}
Result<void> InputRouter::Initialize(AllocatorContext allocator, InputScope scope, const ActionMap& mapping,
                                     InputSource source, uint32_t capacity, RouteHooks hooks) {
    if (m_state || !allocator.IsValid() || !scope.session || !scope.world || source > InputSource::LogicalReplay) {
        return Bad(ErrorCode::InvalidArgument, "router scope");
    }
    auto state = MakeUnique<RouterState>(allocator);
    auto owner = MakeShared<TokenOwner>(allocator);
    if (!state || !owner) {
        return Bad(ErrorCode::OutOfMemory, "router");
    }
    state->allocator = allocator;
    Result<void> r = state->map.CopyFromValidated(allocator, mapping);
    if (!r) {
        return r;
    }
    r = state->queue.Initialize(allocator, capacity);
    if (!r) {
        return r;
    }
    r = state->next.ReserveEdges(allocator, ActionFrame::kEdgeCapacity);
    if (!r) {
        return r;
    }
    r = state->candidate.ReserveEdges(allocator, ActionFrame::kEdgeCapacity);
    if (!r) {
        return r;
    }
    r = state->published.ReserveEdges(allocator, ActionFrame::kEdgeCapacity);
    if (!r) {
        return r;
    }
    state->mode = source;
    state->scope = scope;
    state->hooks = hooks;
    state->Setup();
    owner->router = this;
    m_owner = std::move(owner);
    m_state = std::move(state);
    return {};
}
Result<void> InputRouter::SetRouteHooks(RouteHooks hooks) {
    if (!m_state) {
        return WrongSource();
    }
    if (m_state->inCallback) {
        return ReentrantError();
    }
    if (m_state->phase != StepPhase::Idle) {
        return Bad(ErrorCode::InvalidState, "cannot change hooks during pending step");
    }
    m_state->hooks = hooks;
    return {};
}
void InputRouter::EnterWorld(uint64_t world) noexcept {
    if (m_state && !m_state->inCallback && world) {
        m_state->EnterWorld(world);
    }
}
bool InputRouter::KeyDown(DeviceId keyboard, uint32_t code) const noexcept {
    return m_state && keyboard.index < kDeviceLimit && code < RouterState::kTrackedKeyCount &&
           m_state->queue.Connected(keyboard) &&
           ((m_state->physicalKeys[keyboard.index][code >> 6u] >> (code & 63u)) & UINT64_C(1)) != 0u;
}
Result<void> InputRouter::SetActionMap(const ActionMap& mapping) {
    if (!m_state || m_state->mode == InputSource::LogicalReplay) {
        return WrongSource();
    }
    auto& s = *m_state;
    if (s.inCallback) {
        return ReentrantError();
    }
    if (s.phase != StepPhase::Idle) {
        return Bad(ErrorCode::InvalidState, "cannot replace action map during pending step");
    }
    for (const auto& c : s.contexts) {
        if (c.id) {
            return Bad(ErrorCode::InvalidState, "cannot replace action map while contexts are active");
        }
    }
    ActionMap nextMap;
    Result<void> r = nextMap.CopyFromValidated(s.allocator, mapping);
    if (!r) {
        return r;
    }
    if (mapping.Revision() <= s.map.Revision() && s.map.Revision() == UINT64_MAX) {
        return Bad(ErrorCode::OutOfCapacity, "map revision");
    }
    const uint64_t nextRev = (mapping.Revision() > s.map.Revision()) ? mapping.Revision() : (s.map.Revision() + 1u);
    nextMap.m_revision = nextRev;
    r = s.Pump();
    if (!r) {
        return r;
    }
    s.Reset(s.queue.Sequence(), false, true);
    s.ApplyActionMap(std::move(nextMap));
    return {};
}
Result<void> InputRouter::SetSurface(const camera::ScreenAdapter& adapter) {
    if (!m_state || !adapter.HasCommittedMetrics()) {
        return Bad(ErrorCode::InvalidState, "missing metrics");
    }
    auto& s = *m_state;
    if (s.inCallback) {
        return ReentrantError();
    }
    if (s.phase == StepPhase::CandidateOpen) {
        return Bad(ErrorCode::InvalidState, "cannot change surface during open candidate");
    }
    if (adapter.MetricsRevision() <= s.layout.metricsRevision) {
        return Bad(ErrorCode::VersionMismatch, "surface revision");
    }
    if (s.phase == StepPhase::RollbackPendingRetry) {
        s.DiscardCandidate();
    }
    auto r = s.Pump();
    if (!r) {
        return r;
    }
    s.SurfaceChanged();
    s.layout = adapter.Layout();
    return {};
}
Result<DeviceId> InputRouter::Connect(DeviceKind kind, uint64_t hostUs) {
    if (!m_state || m_state->mode != InputSource::Live) {
        return WrongSource();
    }
    auto& s = *m_state;
    if (s.inCallback) {
        return ReentrantError();
    }
    if (s.phase != StepPhase::Idle) {
        return Bad(ErrorCode::InvalidState, "cannot connect device during pending step");
    }
    auto r = s.Pump();
    if (!r) {
        return r.GetError();
    }
    auto id = s.queue.Connect(kind, hostUs, s.Stamp());
    r = s.Pump();
    if (!r) {
        return r.GetError();
    }
    return id;
}
Result<uint32_t> InputRouter::PadSlot(DeviceId device) const {
    if (!m_state) {
        return WrongSource();
    }
    return m_state->queue.PadSlot(device);
}
Result<void> InputRouter::Collect(HostEvent event, uint64_t hostUs) {
    return CollectForTick(event, hostUs, 0);
}
Result<void> InputRouter::CollectForTick(HostEvent event, uint64_t hostUs, uint64_t expectedTick) {
    if (!m_state || m_state->mode != InputSource::Live) {
        return WrongSource();
    }
    auto& s = *m_state;
    if (s.inCallback) {
        return ReentrantError();
    }
    const bool candidatePending = s.phase != StepPhase::Idle;
    const RouteStamp stamp = s.Stamp();
    if (candidatePending || (expectedTick != 0 && expectedTick < stamp.targetTick)) {
        ++s.metrics.lateEvents;
    }
    if (!candidatePending && (event.kind == EventKind::Disconnect || event.kind == EventKind::FocusLost)) {
        auto r = s.Pump();
        if (!r) {
            return r;
        }
    }
    auto pushed = s.queue.Push(event, hostUs, stamp);
    if (pushed.Code() == ErrorCode::OutOfCapacity) {
        if (!candidatePending) {
            (void)s.Pump();
        }
        return pushed;
    }
    if (!pushed) {
        return pushed;
    }
    if (!candidatePending && (event.kind == EventKind::Disconnect || event.kind == EventKind::FocusLost || s.rebind.Active())) {
        return s.Pump();
    }
    return {};
}
Result<void> InputRouter::InjectBatch(InputScope expectedScope, uint64_t expectedTick, Span<const HostEvent> events,
                                      Span<const uint64_t> hostUs) {
    if (!m_state || m_state->mode != InputSource::Live) {
        return WrongSource();
    }
    auto& s = *m_state;
    if (s.inCallback) {
        return ReentrantError();
    }
    if (s.phase != StepPhase::Idle) {
        return Bad(ErrorCode::InvalidState, "cannot inject during pending step");
    }
    if (expectedScope != s.scope) {
        return Bad(ErrorCode::VersionMismatch, "injected scope mismatch");
    }
    const RouteStamp stamp = s.Stamp();
    if (!expectedTick || expectedTick != stamp.targetTick) {
        return Bad(ErrorCode::VersionMismatch, "injected tick expired or out of order");
    }
    if (s.lastInjectedTick == expectedTick) {
        return Bad(ErrorCode::AlreadyExists, "duplicate injection in same tick");
    }
    if (events.IsEmpty() || events.Size() != hostUs.Size()) {
        return Bad(ErrorCode::InvalidArgument, "injected batch length");
    }
    if (events.Size() > size_t(s.queue.Capacity() - s.queue.Count())) {
        return Bad(ErrorCode::OutOfCapacity, "injected batch exceeds queue capacity");
    }
    if (events.Size() > UINT64_MAX - s.queue.Sequence()) {
        return Bad(ErrorCode::OutOfCapacity, "injected batch exceeds sequence range");
    }
    // Preflight every event (including intra-batch Disconnect) before touching the queue (zero partial enqueue).
    bool batchDisconnected[kDeviceLimit]{};
    for (size_t i = 0; i < events.Size(); ++i) {
        const auto& ev = events[i];
        auto valid = s.queue.ValidateHostEvent(ev);
        if (!valid) {
            return Error{valid.Code(), "InputRouter", valid.GetError().message, uint32_t(i + 1)};
        }
        if (ev.kind != EventKind::FocusLost && ev.device.index < kDeviceLimit) {
            if (batchDisconnected[ev.device.index]) {
                return Error{ErrorCode::InvalidHandle, "InputRouter", "device disconnected earlier in batch",
                             uint32_t(i + 1)};
            }
            if (ev.kind == EventKind::Disconnect) {
                batchDisconnected[ev.device.index] = true;
            }
        }
    }
    s.lastInjectedTick = expectedTick;
    for (size_t i = 0; i < events.Size(); ++i) {
        auto pushed = s.queue.Push(events[i], hostUs[i], stamp);
        if (!pushed) {
            return pushed;
        }
    }
    return {};
}
Result<void> InputRouter::OnFocusLost(uint64_t hostUs) {
    return Collect({{}, EventKind::FocusLost}, hostUs);
}
Result<void> InputRouter::OnHostSuspend(uint64_t hostUs, bool latchHeldControls) {
    if (!m_state || m_state->mode != InputSource::Live) {
        return WrongSource();
    }
    auto& s = *m_state;
    if (s.inCallback) {
        return ReentrantError();
    }
    if (s.phase == StepPhase::CandidateOpen) {
        return Bad(ErrorCode::InvalidState, "cannot suspend during open candidate");
    }
    if (s.phase == StepPhase::RollbackPendingRetry) {
        s.DiscardCandidate();
    }
    auto r = s.Pump();
    if (!r) {
        return r;
    }
    s.latchNextFocusReset = latchHeldControls;
    auto pushed = s.queue.Push({{}, EventKind::FocusLost}, hostUs, s.Stamp());
    if (pushed.Code() == ErrorCode::OutOfCapacity) {
        s.latchNextFocusReset = false;
        (void)s.Pump();
        return pushed;
    }
    if (!pushed) {
        s.latchNextFocusReset = false;
        return pushed;
    }
    return s.Pump();
}
Result<void> InputRouter::CancelTarget(uint64_t target) {
    if (!m_state) {
        return WrongSource();
    }
    auto& s = *m_state;
    if (s.inCallback) {
        return ReentrantError();
    }
    if (s.phase == StepPhase::CandidateOpen) {
        return Bad(ErrorCode::InvalidState, "cannot cancel target during open candidate");
    }
    if (s.phase == StepPhase::RollbackPendingRetry) {
        s.DiscardCandidate();
    }
    auto r = s.Pump();
    if (!r) {
        return r;
    }
    const uint64_t seq = s.queue.Sequence();
    bool canceledGame = false;
    for (auto& c : s.captures) {
        if (!c.active || c.pointer.target != target) {
            continue;
        }
        c.pointer.kind = EventKind::Cancel;
        c.pointer.sequence = seq;
        c.pointer.tick = s.Stamp().targetTick;
        c.pointer.clickEligible = false;
        c.clickEligible = false;
        c.active = false;
        s.queue.ClearPressedPointer(c.pointer.device, c.pointer.pointer);
        s.Notify(c.pointer);
        if (target == 0) {
            canceledGame = true;
        }
    }
    if (canceledGame) {
        s.ClearPointerControls(seq);
    }
    return {};
}
Result<void> InputRouter::CancelCapture(DeviceId device, uint64_t pointer) {
    if (!m_state) {
        return WrongSource();
    }
    auto& s = *m_state;
    if (s.inCallback) {
        return ReentrantError();
    }
    if (s.phase == StepPhase::CandidateOpen) {
        return Bad(ErrorCode::InvalidState, "cannot cancel capture during open candidate");
    }
    if (s.phase == StepPhase::RollbackPendingRetry) {
        s.DiscardCandidate();
    }
    auto r = s.Pump();
    if (!r) {
        return r;
    }
    const uint64_t seq = s.queue.Sequence();
    for (auto& c : s.captures) {
        if (!c.active || c.pointer.device != device || c.pointer.pointer != pointer) {
            continue;
        }
        const uint64_t target = c.pointer.target;
        const uint32_t code = c.code;
        const DeviceKind kind = c.kind;
        c.pointer.kind = EventKind::Cancel;
        c.pointer.sequence = seq;
        c.pointer.tick = s.Stamp().targetTick;
        c.pointer.clickEligible = false;
        c.clickEligible = false;
        c.active = false;
        s.Notify(c.pointer);
        if (target == 0) {
            s.ReleaseGamePointerControl(device, kind, code, seq);
            if (kind == DeviceKind::Touch) {
                s.ProjectTouches(seq, true);
            } else {
                s.ProjectMouse(seq, true);
            }
        }
    }
    s.queue.ClearPressedPointer(device, pointer);
    return {};
}
Result<void> InputRouter::CancelPointerById(uint64_t pointer) {
    if (!m_state) {
        return WrongSource();
    }
    auto& s = *m_state;
    if (s.inCallback) {
        return ReentrantError();
    }
    if (s.phase == StepPhase::CandidateOpen) {
        return Bad(ErrorCode::InvalidState, "cannot cancel capture during open candidate");
    }
    if (s.phase == StepPhase::RollbackPendingRetry) {
        s.DiscardCandidate();
    }
    auto r = s.Pump();
    if (!r) {
        return r;
    }
    const uint64_t seq = s.queue.Sequence();
    for (auto& c : s.captures) {
        if (!c.active || c.pointer.pointer != pointer) {
            continue;
        }
        const DeviceId device = c.pointer.device;
        const uint64_t target = c.pointer.target;
        const uint32_t code = c.code;
        const DeviceKind kind = c.kind;
        c.pointer.kind = EventKind::Cancel;
        c.pointer.sequence = seq;
        c.pointer.tick = s.Stamp().targetTick;
        c.pointer.clickEligible = false;
        c.clickEligible = false;
        c.active = false;
        s.Notify(c.pointer);
        if (!s.HasActiveCaptureOn(device, pointer)) {
            s.queue.ClearPressedPointer(device, pointer);
        }
        if (target == 0) {
            s.ReleaseGamePointerControl(device, kind, code, seq);
            if (kind == DeviceKind::Touch) {
                s.ProjectTouches(seq, true);
            } else {
                s.ProjectMouse(seq, true);
            }
        }
    }
    return {};
}
Result<void> InputRouter::CancelAllCaptures(bool uiOnly) {
    if (!m_state) {
        return WrongSource();
    }
    auto& s = *m_state;
    if (s.inCallback) {
        return ReentrantError();
    }
    if (s.phase == StepPhase::CandidateOpen) {
        return Bad(ErrorCode::InvalidState, "cannot cancel captures during open candidate");
    }
    if (s.phase == StepPhase::RollbackPendingRetry) {
        s.DiscardCandidate();
    }
    auto r = s.Pump();
    if (!r) {
        return r;
    }
    ++s.contextRevision;
    const uint64_t seq = s.queue.Sequence();
    for (auto& c : s.captures) {
        if (!c.active || (uiOnly && c.pointer.target == 0)) {
            continue;
        }
        c.pointer.kind = EventKind::Cancel;
        c.pointer.sequence = seq;
        c.pointer.tick = s.Stamp().targetTick;
        c.pointer.clickEligible = false;
        c.clickEligible = false;
        c.active = false;
        s.queue.ClearPressedPointer(c.pointer.device, c.pointer.pointer);
        s.Notify(c.pointer);
    }
    if (!uiOnly) {
        s.ClearPointerControls(seq);
    }
    return {};
}
Result<void> InputRouter::StageUiCommand(const UiCommandRecord& command) {
    if (!m_state) {
        return WrongSource();
    }
    auto& s = *m_state;
    if (s.inCallback) {
        return ReentrantError();
    }
    if (s.phase != StepPhase::Idle) {
        return Bad(ErrorCode::InvalidState, "cannot stage ui command during pending step");
    }
    if (command.world && command.world != s.scope.world) {
        return Bad(ErrorCode::VersionMismatch, "ui command world mismatch");
    }
    const uint64_t expectedTick = s.Stamp().targetTick;
    if (command.targetTick && command.targetTick != expectedTick) {
        return Bad(ErrorCode::VersionMismatch, "ui command tick mismatch");
    }
    if (s.nextUiCount == kMaxUiCommands) {
        ++s.metrics.uiCommandOverflows;
        return Bad(ErrorCode::OutOfCapacity, "ui command buffer full");
    }
    UiCommandRecord stamped = command;
    stamped.world = s.scope.world;
    stamped.targetTick = expectedTick;
    s.nextUiCommands[s.nextUiCount++] = stamped;
    if (s.nextUiCount > s.peakUiCommandCount) {
        s.peakUiCommandCount = s.nextUiCount;
    }
    return {};
}
Result<void> InputRouter::ReplayRaw(const RawEvent& e) {
    if (!m_state || m_state->mode != InputSource::RawReplay) {
        return WrongSource();
    }
    auto& s = *m_state;
    if (s.inCallback) {
        return ReentrantError();
    }
    if (s.phase != StepPhase::Idle) {
        return Bad(ErrorCode::InvalidState, "cannot replay raw during pending step");
    }
    if (e.stamp != s.Stamp()) {
        return Bad(ErrorCode::VersionMismatch, "wrong world, tick, layout or context");
    }
    auto r = s.queue.Replay(e);
    if (!r) {
        return r;
    }
    return s.Pump();
}
Result<void> InputRouter::ReplayLogical(const ActionFrame& frame) {
    return ReplayLogicalWithUi(frame, {});
}
Result<void> InputRouter::ReplayLogicalWithUi(const ActionFrame& frame, Span<const UiCommandRecord> uiCommands) {
    if (!m_state) {
        return WrongSource();
    }
    if (m_state->inCallback) {
        return ReentrantError();
    }
    return m_state->Logical(frame, uiCommands);
}
Result<void> InputRouter::Pump() {
    if (!m_state) {
        return WrongSource();
    }
    if (m_state->inCallback) {
        return ReentrantError();
    }
    if (m_state->phase != StepPhase::Idle) {
        return Bad(ErrorCode::InvalidState, "cannot pump while step candidate is pending");
    }
    return m_state->Pump();
}
Result<const ActionFrame*> InputRouter::BeginStep(uint64_t tick) {
    if (!m_state) {
        return WrongSource();
    }
    if (m_state->inCallback) {
        return ReentrantError();
    }
    return m_state->BeginStep(tick);
}
Result<const ActionFrame*> InputRouter::CommitStep(uint64_t tick) {
    if (!m_state) {
        return WrongSource();
    }
    if (m_state->inCallback) {
        return ReentrantError();
    }
    return m_state->CommitStep(tick);
}
Result<void> InputRouter::RollbackStep(uint64_t tick) {
    if (!m_state) {
        return WrongSource();
    }
    if (m_state->inCallback) {
        return ReentrantError();
    }
    return m_state->RollbackStep(tick);
}
Result<void> InputRouter::DiscardCandidate() {
    if (!m_state) {
        return WrongSource();
    }
    if (m_state->inCallback) {
        return ReentrantError();
    }
    m_state->DiscardCandidate();
    return {};
}
Result<const ActionFrame*> InputRouter::Step(uint64_t tick) {
    if (!m_state) {
        return WrongSource();
    }
    if (m_state->inCallback) {
        return ReentrantError();
    }
    return m_state->Step(tick);
}
void InputRouter::SetModalBarrier(bool active, ContextGroupId group) noexcept {
    if (!m_state || m_state->mode == InputSource::LogicalReplay || m_state->inCallback) return;
    auto& s = *m_state;
    s.nextModalBarrier = active;
    s.nextModalGroup = active ? group : kGlobalContextGroup;
    s.modalChangePending = true;
    s.ApplyModalBarrier();
}
Result<ContextToken> InputRouter::PushContext(InputContext context) {
    if (!m_state || m_state->mode == InputSource::LogicalReplay) {
        return WrongSource();
    }
    auto& s = *m_state;
    if (s.inCallback) {
        return ReentrantError();
    }
    if (s.phase != StepPhase::Idle) {
        return Bad(ErrorCode::InvalidState, "cannot push context during pending step");
    }
    if ((context.actions.Size() && !context.actions.Data()) || context.mode > ContextBlockMode::BlockLower ||
        context.actions.Size() > kMaxActions ||
        (!context.actions.Size() && context.contextGroup == kGlobalContextGroup &&
         context.mode == ContextBlockMode::ConsumeMatched)) {
        return Bad(ErrorCode::InvalidArgument, "context filter");
    }
    uint64_t mask = 0;
    if (!context.actions.IsEmpty()) {
        for (uint32_t i = 0; i < context.actions.Size(); ++i) {
            uint32_t index = s.map.ActionIndex(context.actions[i]);
            if (index == UINT32_MAX) {
                return Bad(ErrorCode::NotFound, "context action", i + 1);
            }
            mask |= uint64_t(1) << index;
        }
    } else if (context.contextGroup != kGlobalContextGroup) {
        const auto actions = s.map.Actions();
        for (uint32_t i = 0; i < actions.Size(); ++i) {
            if (actions[i].contextGroup == context.contextGroup) {
                mask |= uint64_t(1) << i;
            }
        }
        if (!mask) {
            return Bad(ErrorCode::NotFound, "context group");
        }
    }
    if (!mask && context.mode == ContextBlockMode::BlockLower) {
        mask = UINT64_MAX;
    }
    if (s.tokenCounter == UINT64_MAX) {
        return Bad(ErrorCode::OutOfCapacity, "token exhausted");
    }
    for (auto& c : s.contexts) {
        if (!c.id) {
            auto r = s.Pump();
            if (!r) {
                return r.GetError();
            }
            c = {++s.tokenCounter, context.priority, context.mode, mask};
            s.UpdateContextPeak();
            s.ContextChanged(context.mode == ContextBlockMode::BlockLower && mask == UINT64_MAX);
            ContextToken token;
            token.m_id = c.id;
            token.m_owner = m_owner;
            return token;
        }
    }
    return Bad(ErrorCode::OutOfCapacity, "contexts");
}
void InputRouter::PopContext(ContextToken& token) {
    if (!m_state || token.m_owner.Get() != m_owner.Get() || !token.m_id) {
        return;
    }
    auto& s = *m_state;
    if (s.inCallback) {
        return;
    }
    if (s.phase == StepPhase::Idle) {
        (void)s.Pump();
    }
    for (auto& c : s.contexts) {
        if (c.id == token.m_id) {
            if (c.mode == ContextBlockMode::BlockLower && c.mask == UINT64_MAX) s.LatchHeldModifiers();
            c = {};
            s.ContextChanged();
            break;
        }
    }
    token.m_id = 0;
    token.m_owner = {};
}
ContextToken::ContextToken(ContextToken&& other) noexcept : m_owner(std::move(other.m_owner)), m_id(other.m_id) {
    other.m_id = 0;
}
ContextToken& ContextToken::operator=(ContextToken&& other) noexcept {
    if (this != &other) {
        auto nextOwner = std::move(other.m_owner);
        const uint64_t nextId = other.m_id;
        other.m_id = 0;
        Reset();
        m_owner = std::move(nextOwner);
        m_id = nextId;
    }
    return *this;
}
ContextToken::~ContextToken() {
    Reset();
}
void ContextToken::Reset() {
    if (Active()) {
        m_owner->router->PopContext(*this);
    }
    m_id = 0;
    m_owner = {};
}
bool InputRouter::ConsumeBuffered(ActionId action) {
    if (!m_state || m_state->inCallback) {
        return false;
    }
    auto& s = *m_state;
    if (s.phase == StepPhase::RollbackPendingRetry) {
        return false;
    }
    const auto index = s.map.ActionIndex(action);
    if (index == UINT32_MAX) {
        return false;
    }
    if (s.phase == StepPhase::CandidateOpen) {
        const auto* snap = s.candidate.Find(action);
        if (!snap || !snap->buffered || s.candidateConsumed[index]) {
            return false;
        }
        s.candidateConsumed[index] = true;
        return true;
    }
    const auto* snap = s.published.Find(action);
    if (!snap || !snap->buffered) {
        return false;
    }
    if (s.consumedPublished[index]) {
        return false;
    }
    s.consumedPublished[index] = true;
    // A zero-step Pump can already have staged a newer press.
    auto& buffer = s.buffers[index];
    if (buffer.pressTick <= s.published.Tick()) {
        buffer.consumed = true;
    }
    return true;
}
bool InputRouter::ConsumeNextUiCommand(UiCommandRecord& outCommand) {
    if (!m_state || m_state->inCallback) {
        return false;
    }
    auto& s = *m_state;
    if (s.phase == StepPhase::CandidateOpen) {
        if (s.candidateUiCursor >= s.candidateUiCount) {
            return false;
        }
        outCommand = s.candidateUiCommands[s.candidateUiCursor++];
        return true;
    }
    if (s.phase == StepPhase::Idle) {
        if (s.publishedUiCursor >= s.publishedUiCount) {
            return false;
        }
        outCommand = s.publishedUiCommands[s.publishedUiCursor++];
        return true;
    }
    return false;
}
Span<const UiCommandRecord> InputRouter::CandidateUiCommands() const {
    if (!m_state || m_state->phase == StepPhase::Idle) {
        return {};
    }
    return {m_state->candidateUiCommands, m_state->candidateUiCount};
}
Span<const UiCommandRecord> InputRouter::PublishedUiCommands() const {
    if (!m_state) {
        return {};
    }
    return {m_state->publishedUiCommands, m_state->publishedUiCount};
}
const ActionFrame* InputRouter::CandidateFrame() const {
    if (!m_state || m_state->phase == StepPhase::Idle) {
        return nullptr;
    }
    return &m_state->candidate;
}
const ActionFrame* InputRouter::PublishedFrame() const {
    if (!m_state) {
        return nullptr;
    }
    return &m_state->published;
}
StepPhase InputRouter::Phase() const {
    return m_state ? m_state->phase : StepPhase::Idle;
}
Result<void> InputRouter::BeginRebind(BindingId id, uint32_t escape, uint32_t timeout) {
    if (!m_state || m_state->mode == InputSource::LogicalReplay) {
        return WrongSource();
    }
    auto& s = *m_state;
    if (s.inCallback) {
        return ReentrantError();
    }
    if (s.phase != StepPhase::Idle) {
        return Bad(ErrorCode::InvalidState, "cannot begin rebind during pending step");
    }
    const auto index = s.map.BindingIndex(id);
    if (index == UINT32_MAX || !timeout || Tick() > UINT64_MAX - timeout) {
        return Bad(ErrorCode::InvalidArgument, "rebind");
    }
    if (s.rebind.Active() || s.map.IsRebindTransactionActive()) {
        return Bad(ErrorCode::InvalidState, "already rebinding");
    }
    auto r = s.Pump();
    if (!r) {
        return r;
    }
    s.Reset(s.queue.Sequence());
    s.rebind = {RebindState::WaitingDown, index, escape, Tick() + timeout};
    ++s.contextRevision;
    return {};
}
Result<void> InputRouter::BeginRebind() {
    if (!m_state || m_state->mode == InputSource::LogicalReplay) {
        return WrongSource();
    }
    auto& s = *m_state;
    if (s.inCallback) {
        return ReentrantError();
    }
    if (s.phase != StepPhase::Idle) {
        return Bad(ErrorCode::InvalidState, "cannot begin rebind during pending step");
    }
    if (s.rebind.Active()) {
        return Bad(ErrorCode::InvalidState, "interactive rebind active");
    }
    return s.map.BeginRebind();
}
Result<RebindConflictInfo> InputRouter::StageRebind(const RebindChange& change, RebindConflictPolicy policy) {
    if (!m_state || m_state->mode == InputSource::LogicalReplay) {
        return WrongSource();
    }
    auto& s = *m_state;
    if (s.inCallback) {
        return ReentrantError();
    }
    if (s.phase != StepPhase::Idle) {
        return Bad(ErrorCode::InvalidState, "cannot stage rebind during pending step");
    }
    return s.map.StageRebind(change, policy);
}
Result<void> InputRouter::CommitRebind() {
    if (!m_state || m_state->mode == InputSource::LogicalReplay) {
        return WrongSource();
    }
    auto& s = *m_state;
    if (s.inCallback) {
        return ReentrantError();
    }
    if (s.phase != StepPhase::Idle) {
        return Bad(ErrorCode::InvalidState, "cannot commit rebind during pending step");
    }
    if (!s.map.IsRebindTransactionActive()) {
        return Bad(ErrorCode::InvalidState, "rebind transaction not active");
    }
    if (s.map.Revision() == UINT64_MAX) {
        return Bad(ErrorCode::OutOfCapacity, "map revision");
    }
    auto r = s.Pump();
    if (!r) {
        return r;
    }
    s.ReconcileBindingsAndUpdate(s.map.Bindings(), s.map.StagedBindings(), true, s.queue.Sequence());
    return {};
}
void InputRouter::RollbackRebind() noexcept {
    if (!m_state || m_state->inCallback) {
        return;
    }
    m_state->map.RollbackRebind();
}
bool InputRouter::IsRebindTransactionActive() const noexcept {
    return m_state && m_state->map.IsRebindTransactionActive();
}
Result<void> InputRouter::RegisterProfile(StringView name, Span<const InputBinding> bindings) {
    if (!m_state || m_state->mode == InputSource::LogicalReplay) {
        return WrongSource();
    }
    auto& s = *m_state;
    if (s.inCallback) {
        return ReentrantError();
    }
    if (s.phase != StepPhase::Idle) {
        return Bad(ErrorCode::InvalidState, "cannot register profile during pending step");
    }
    if (s.FindProfile(name) >= 0) {
        return Bad(ErrorCode::DuplicateKey, "profile already exists");
    }
    int32_t freeSlot = -1;
    for (uint32_t i = 0; i < kMaxBindingProfiles; ++i) {
        if (!s.profiles[i].used) {
            freeSlot = static_cast<int32_t>(i);
            break;
        }
    }
    if (freeSlot < 0) {
        return Bad(ErrorCode::OutOfCapacity, "profile capacity");
    }
    RouterState::BindingProfile candidate;
    auto valid = s.PrepareProfile(candidate, name, bindings);
    if (!valid) {
        return valid;
    }
    if (!s.map.m_bindings.Reserve(candidate.bindings.Size())) {
        return Bad(ErrorCode::OutOfMemory, "profile binding reserve");
    }
    s.profiles[freeSlot] = std::move(candidate);
    return {};
}
Result<void> InputRouter::ReplaceProfiles(Span<const BindingProfileDef> profiles, StringView initial) {
    if (!m_state || m_state->mode == InputSource::LogicalReplay) {
        return WrongSource();
    }
    auto& s = *m_state;
    if (s.inCallback) {
        return ReentrantError();
    }
    if (s.phase != StepPhase::Idle || s.rebind.Active() || s.map.IsRebindTransactionActive()) {
        return Bad(ErrorCode::InvalidState, "cannot replace profiles during pending step or rebind");
    }
    if (profiles.IsEmpty() || profiles.Data() == nullptr) {
        return Bad(ErrorCode::InvalidArgument, "empty profiles");
    }
    if (profiles.Size() > kMaxBindingProfiles) {
        return Bad(ErrorCode::OutOfCapacity, "profile capacity");
    }

    RouterState::BindingProfile candidates[kMaxBindingProfiles]{};
    int32_t target = -1;
    size_t largest = 0;
    for (size_t i = 0; i < profiles.Size(); ++i) {
        const BindingProfileDef& profile = profiles[i];
        for (size_t j = 0; j < i; ++j) {
            if (profile.name == profiles[j].name) {
                return Bad(ErrorCode::DuplicateKey, "duplicate profile name");
            }
        }
        auto valid = s.PrepareProfile(candidates[i], profile.name, profile.bindings);
        if (!valid) {
            return valid;
        }
        if (profile.name == initial) {
            target = static_cast<int32_t>(i);
        }
        if (candidates[i].bindings.Size() > largest) {
            largest = candidates[i].bindings.Size();
        }
    }
    if (!initial.IsEmpty() && target < 0) {
        return Bad(ErrorCode::NotFound, "profile not found");
    }
    if (target >= 0 && s.map.Revision() == UINT64_MAX) {
        return Bad(ErrorCode::OutOfCapacity, "map revision");
    }
    // Stage every binding and copy any borrowed profile names before touching the live map.
    if (!s.map.m_bindings.Reserve(largest)) {
        return Bad(ErrorCode::OutOfMemory, "profile binding reserve");
    }
    if (target >= 0) {
        auto pumped = s.Pump();
        if (!pumped) {
            return pumped;
        }
        s.ReconcileBindingsAndUpdate(s.map.Bindings(), candidates[target].bindings.AsSpan(), false, s.queue.Sequence());
    }
    for (uint32_t i = 0; i < kMaxBindingProfiles; ++i) {
        s.profiles[i] = std::move(candidates[i]);
    }
    s.activeProfileIndex = target;
    return {};
}
Result<void> InputRouter::UnregisterProfile(StringView name) {
    if (!m_state || m_state->mode == InputSource::LogicalReplay) {
        return WrongSource();
    }
    auto& s = *m_state;
    if (s.inCallback) {
        return ReentrantError();
    }
    if (s.phase != StepPhase::Idle) {
        return Bad(ErrorCode::InvalidState, "cannot unregister profile during pending step");
    }
    const int32_t idx = s.FindProfile(name);
    if (idx < 0) {
        return Bad(ErrorCode::NotFound, "profile not found");
    }
    auto& slot = s.profiles[idx];
    slot.bindings.Reset();
    slot.nameLength = 0;
    slot.name[0] = '\0';
    slot.used = false;
    if (s.activeProfileIndex == idx) {
        s.activeProfileIndex = -1;
    }
    return {};
}
Result<void> InputRouter::SwitchProfile(StringView name) {
    if (!m_state || m_state->mode == InputSource::LogicalReplay) {
        return WrongSource();
    }
    auto& s = *m_state;
    if (s.inCallback) {
        return ReentrantError();
    }
    if (s.phase != StepPhase::Idle) {
        return Bad(ErrorCode::InvalidState, "cannot switch profile during pending step");
    }
    if (s.rebind.Active() || s.map.IsRebindTransactionActive()) {
        return Bad(ErrorCode::InvalidState, "cannot switch profile while rebinding");
    }
    const int32_t idx = s.FindProfile(name);
    if (idx < 0) {
        return Bad(ErrorCode::NotFound, "profile not found");
    }
    if (s.map.Revision() == UINT64_MAX) {
        return Bad(ErrorCode::OutOfCapacity, "map revision");
    }
    const auto newBindings = s.profiles[idx].bindings.AsSpan();
    if (newBindings.Size() > s.map.m_bindings.Capacity()) {
        if (!s.map.m_bindings.Reserve(newBindings.Size())) {
            return Bad(ErrorCode::OutOfMemory, "switch profile reserve");
        }
    }
    auto r = s.Pump();
    if (!r) {
        return r;
    }
    s.ReconcileBindingsAndUpdate(s.map.Bindings(), newBindings, false, s.queue.Sequence());
    s.activeProfileIndex = idx;
    return {};
}
StringView InputRouter::ActiveProfile() const noexcept {
    if (!m_state || m_state->activeProfileIndex < 0 ||
        m_state->activeProfileIndex >= static_cast<int32_t>(kMaxBindingProfiles)) {
        return {};
    }
    const auto& slot = m_state->profiles[m_state->activeProfileIndex];
    if (!slot.used) {
        return {};
    }
    return StringView(slot.name, slot.nameLength);
}
bool InputRouter::HasProfile(StringView name) const noexcept {
    return m_state && m_state->FindProfile(name) >= 0;
}
uint32_t InputRouter::ProfileCount() const noexcept {
    if (!m_state) {
        return 0u;
    }
    uint32_t count = 0u;
    for (const auto& p : m_state->profiles) {
        if (p.used) {
            ++count;
        }
    }
    return count;
}
Span<const InputBinding> InputRouter::Bindings() const noexcept {
    return m_state ? m_state->map.Bindings() : Span<const InputBinding>{};
}
RebindState InputRouter::Rebinding() const {
    return m_state ? m_state->rebind.state : RebindState::Idle;
}
uint32_t InputRouter::BindingCode(BindingId id) const {
    if (!m_state) {
        return 0;
    }
    uint32_t i = m_state->map.BindingIndex(id);
    return i == UINT32_MAX ? 0 : m_state->map.Bindings()[i].primaryCode;
}
uint32_t InputRouter::CaptureCount() const {
    uint32_t count = 0;
    if (m_state) {
        for (const auto& c : m_state->captures) {
            if (c.active) {
                ++count;
            }
        }
    }
    return count;
}
uint32_t InputRouter::ActiveTouchCount() const {
    uint32_t count = 0;
    if (m_state) {
        for (const auto& c : m_state->captures) {
            if (c.active && c.kind == DeviceKind::Touch) {
                ++count;
            }
        }
    }
    return count;
}
uint8_t InputRouter::Modifiers() const {
    return m_state ? m_state->ComputeModifiers() : kModNone;
}
QueueStats InputRouter::Stats() const {
    if (!m_state) {
        return {};
    }
    auto stats = m_state->queue.Stats();
    stats.dropped += m_state->routerDropped;
    stats.overflows += m_state->routerResyncs;
    stats.resyncs += m_state->routerResyncs;
    return stats;
}
RouterMetrics InputRouter::Metrics() const {
    if (!m_state) {
        return {};
    }
    RouterMetrics out = m_state->metrics;
    out.queueHighWater = m_state->queue.HighWater();
    return out;
}
RouterMemoryReport InputRouter::MemoryReport() const {
    RouterMemoryReport out{};
    if (!m_state) {
        return out;
    }
    const auto& s = *m_state;
    out.scope = s.scope;
    out.queueCapacity = s.queue.Capacity();
    out.rawEventBytes = sizeof(RawEvent);
    out.queueBufferBytes = static_cast<uint64_t>(out.queueCapacity) * sizeof(RawEvent);
    out.routerStateBytes = sizeof(RouterState);
    const uint64_t publishedEdgeBytes = static_cast<uint64_t>(s.published.EdgeCapacity()) * sizeof(Edge);
    const uint64_t totalEdgeBytes =
        (static_cast<uint64_t>(s.next.EdgeCapacity()) + static_cast<uint64_t>(s.candidate.EdgeCapacity()) +
         static_cast<uint64_t>(s.published.EdgeCapacity())) *
        sizeof(Edge);
    out.actionFrameBytes = sizeof(ActionFrame) + publishedEdgeBytes;
    out.actionMapBytes = static_cast<uint64_t>(s.map.Actions().Size()) * sizeof(ActionDef) +
                         static_cast<uint64_t>(s.map.Bindings().Size()) * sizeof(InputBinding);
    out.totalRouterBytes =
        out.routerStateBytes + sizeof(TokenOwner) + out.queueBufferBytes + out.actionMapBytes + totalEdgeBytes;
    out.peakDeviceCount = s.peakDeviceCount;
    out.peakCaptureCount = s.peakCaptureCount;
    out.peakContextCount = s.peakContextCount;
    out.peakEdgeCount = s.peakEdgeCount;
    out.peakUiCommandCount = s.peakUiCommandCount;
    out.queueHighWater = s.queue.HighWater();
    return out;
}
uint64_t InputRouter::Tick() const {
    return m_state ? m_state->published.Tick() : 0;
}

ActionInputBuffer::ActionInputBuffer(ActionInputBufferConfig config) noexcept : m_config(config) {}

void ActionInputBuffer::Clear() noexcept {
    for (auto& e : m_entries) {
        e = {};
    }
}

void ActionInputBuffer::ClearAction(ActionId actionId) noexcept {
    if (actionId == 0u) {
        return;
    }
    for (auto& e : m_entries) {
        if (e.valid && e.actionId == actionId) {
            e = {};
        }
    }
}

void ActionInputBuffer::SetDefaultWindowNs(uint64_t windowNs) noexcept {
    m_config.defaultWindowNs = windowNs;
}

void ActionInputBuffer::SetDefaultWindowTicks(uint32_t windowTicks) noexcept {
    m_config.defaultWindowTicks = windowTicks;
}

bool ActionInputBuffer::RecordPress(ActionId actionId, uint64_t timestampNs, uint64_t tick) noexcept {
    if (actionId == 0u) {
        return false;
    }
    uint32_t slot = kCapacity;
    for (uint32_t i = 0; i < kCapacity; ++i) {
        if (!m_entries[i].valid) {
            slot = i;
            break;
        }
    }
    if (slot == kCapacity) {
        slot = 0u;
        for (uint32_t i = 1; i < kCapacity; ++i) {
            if (m_entries[i].sequence < m_entries[slot].sequence) {
                slot = i;
            }
        }
        ++m_dropped;
    }
    m_entries[slot] = {actionId, timestampNs, tick, ++m_sequence, false, true};
    return true;
}

uint32_t ActionInputBuffer::RecordFromFrame(const ActionFrame& frame, uint64_t frameTimestampNs) noexcept {
    uint32_t recorded = 0u;
    const auto edges = frame.Edges();
    const uint64_t tick = frame.Tick();
    for (size_t i = 0; i < edges.Size(); ++i) {
        if (edges[i].kind == EdgeKind::Press && RecordPress(edges[i].action, frameTimestampNs, tick)) {
            ++recorded;
        }
    }
    return recorded;
}

void ActionInputBuffer::PruneExpiredNs(uint64_t nowNs, uint64_t maxAgeNs) noexcept {
    for (auto& e : m_entries) {
        if (e.valid && e.timestampNs <= nowNs && (nowNs - e.timestampNs) > maxAgeNs) {
            e = {};
        }
    }
}

void ActionInputBuffer::PruneExpiredTicks(uint64_t currentTick, uint32_t maxAgeTicks) noexcept {
    for (auto& e : m_entries) {
        if (e.valid && e.tick <= currentTick && (currentTick - e.tick) >= maxAgeTicks) {
            e = {};
        }
    }
}

bool ActionInputBuffer::HasBufferedAction(ActionId actionId, uint64_t nowNs, uint64_t windowNs) const noexcept {
    if (actionId == 0u || windowNs == 0u) {
        return false;
    }
    for (const auto& e : m_entries) {
        if (e.valid && !e.consumed && e.actionId == actionId && e.timestampNs <= nowNs &&
            (nowNs - e.timestampNs) <= windowNs) {
            return true;
        }
    }
    return false;
}

bool ActionInputBuffer::HasBufferedAction(ActionId actionId, uint64_t nowNs) const noexcept {
    return HasBufferedAction(actionId, nowNs, m_config.defaultWindowNs);
}

bool ActionInputBuffer::HasBufferedActionAtTick(ActionId actionId, uint64_t currentTick,
                                                uint32_t windowTicks) const noexcept {
    if (actionId == 0u || windowTicks == 0u) {
        return false;
    }
    for (const auto& e : m_entries) {
        if (e.valid && !e.consumed && e.actionId == actionId && e.tick <= currentTick &&
            (currentTick - e.tick) < windowTicks) {
            return true;
        }
    }
    return false;
}

bool ActionInputBuffer::HasBufferedActionAtTick(ActionId actionId, uint64_t currentTick) const noexcept {
    return HasBufferedActionAtTick(actionId, currentTick, m_config.defaultWindowTicks);
}

bool ActionInputBuffer::ConsumeBufferedAction(ActionId actionId, uint64_t nowNs, uint64_t windowNs,
                                              BufferedActionEntry* outEntry) noexcept {
    if (actionId == 0u || windowNs == 0u) {
        return false;
    }
    uint32_t best = kCapacity;
    for (uint32_t i = 0; i < kCapacity; ++i) {
        const auto& e = m_entries[i];
        if (e.valid && !e.consumed && e.actionId == actionId && e.timestampNs <= nowNs &&
            (nowNs - e.timestampNs) <= windowNs) {
            if (best == kCapacity || e.sequence > m_entries[best].sequence) {
                best = i;
            }
        }
    }
    if (best == kCapacity) {
        return false;
    }
    if (outEntry != nullptr) {
        *outEntry = m_entries[best];
        outEntry->consumed = true;
    }
    for (auto& e : m_entries) {
        if (e.valid && e.actionId == actionId && e.timestampNs <= nowNs) {
            e.consumed = true;
            e.valid = false;
        }
    }
    return true;
}

bool ActionInputBuffer::ConsumeBufferedAction(ActionId actionId, uint64_t nowNs,
                                              BufferedActionEntry* outEntry) noexcept {
    return ConsumeBufferedAction(actionId, nowNs, m_config.defaultWindowNs, outEntry);
}

bool ActionInputBuffer::ConsumeBufferedActionAtTick(ActionId actionId, uint64_t currentTick, uint32_t windowTicks,
                                                    BufferedActionEntry* outEntry) noexcept {
    if (actionId == 0u || windowTicks == 0u) {
        return false;
    }
    uint32_t best = kCapacity;
    for (uint32_t i = 0; i < kCapacity; ++i) {
        const auto& e = m_entries[i];
        if (e.valid && !e.consumed && e.actionId == actionId && e.tick <= currentTick &&
            (currentTick - e.tick) < windowTicks) {
            if (best == kCapacity || e.sequence > m_entries[best].sequence) {
                best = i;
            }
        }
    }
    if (best == kCapacity) {
        return false;
    }
    if (outEntry != nullptr) {
        *outEntry = m_entries[best];
        outEntry->consumed = true;
    }
    for (auto& e : m_entries) {
        if (e.valid && e.actionId == actionId && e.tick <= currentTick) {
            e.consumed = true;
            e.valid = false;
        }
    }
    return true;
}

bool ActionInputBuffer::ConsumeBufferedActionAtTick(ActionId actionId, uint64_t currentTick,
                                                    BufferedActionEntry* outEntry) noexcept {
    return ConsumeBufferedActionAtTick(actionId, currentTick, m_config.defaultWindowTicks, outEntry);
}

bool ActionInputBuffer::ConsumeWithCoyoteWindow(ActionId actionId, uint64_t nowNs, uint64_t bufferWindowNs,
                                                uint64_t lastEligibleNs, uint64_t coyoteWindowNs,
                                                BufferedActionEntry* outEntry) noexcept {
    if (lastEligibleNs > nowNs || (nowNs - lastEligibleNs) > coyoteWindowNs) {
        return false;
    }
    return ConsumeBufferedAction(actionId, nowNs, bufferWindowNs, outEntry);
}

uint32_t ActionInputBuffer::ActiveCount() const noexcept {
    uint32_t count = 0u;
    for (const auto& e : m_entries) {
        if (e.valid && !e.consumed) {
            ++count;
        }
    }
    return count;
}

namespace {
struct RankedComboMatch {
    ComboMatch match{};
    int32_t priority = 0;
};

void InsertRankedMatch(RankedComboMatch* list, uint32_t& count, uint32_t capacity, const ComboMatch& match,
                       int32_t priority) noexcept {
    if (count >= capacity) {
        return;
    }
    uint32_t pos = count;
    while (pos > 0u) {
        const auto& prev = list[pos - 1u];
        const bool higher = (priority > prev.priority) ||
                            (priority == prev.priority && match.comboId < prev.match.comboId);
        if (!higher) {
            break;
        }
        list[pos] = prev;
        --pos;
    }
    list[pos] = {match, priority};
    ++count;
}

bool PatternContainsAction(const ComboPattern& pattern, ActionId actionId) noexcept {
    for (uint32_t i = 0; i < pattern.stepCount; ++i) {
        if (pattern.steps[i] == actionId) {
            return true;
        }
    }
    return false;
}

bool ActionInList(ActionId actionId, const ActionId* list, uint32_t count) noexcept {
    for (uint32_t i = 0u; i < count; ++i) {
        if (list[i] == actionId) {
            return true;
        }
    }
    return false;
}

void AddUniqueAction(ActionId* list, uint32_t& count, uint32_t capacity, ActionId actionId) noexcept {
    if (actionId == 0u || ActionInList(actionId, list, count) || count >= capacity) {
        return;
    }
    list[count++] = actionId;
}

bool PatternOverlapsList(const ComboPattern& pattern, const ActionId* list, uint32_t count) noexcept {
    if (count == 0u) {
        return false;
    }
    for (uint32_t i = 0u; i < pattern.stepCount; ++i) {
        if (ActionInList(pattern.steps[i], list, count)) {
            return true;
        }
    }
    return false;
}
} // namespace

InputSequenceMatcher::~InputSequenceMatcher() noexcept {
    if (m_boundRouter != nullptr) {
        m_boundRouter->DetachSequenceMatcher(this);
        m_boundRouter = nullptr;
    }
}

void InputSequenceMatcher::CopyStateFrom(const InputSequenceMatcher& other) noexcept {
    for (uint32_t i = 0u; i < kMaxPatterns; ++i) {
        m_slots[i] = other.m_slots[i];
    }
    m_triggerSequence = other.m_triggerSequence;
    m_lastStepEndNs = other.m_lastStepEndNs;
    m_lastConsumedActionCount = other.m_lastConsumedActionCount;
    for (uint32_t i = 0u; i < m_lastConsumedActionCount; ++i) {
        m_lastConsumedActions[i] = other.m_lastConsumedActions[i];
    }
    m_lastConsumedEdgeCount = other.m_lastConsumedEdgeCount;
    for (uint32_t i = 0u; i < m_lastConsumedEdgeCount; ++i) {
        m_lastConsumedEdgeIndices[i] = other.m_lastConsumedEdgeIndices[i];
    }
    m_txSnapshot = other.m_txSnapshot;
    m_txTick = other.m_txTick;
    m_txActive = other.m_txActive;
    m_txPendingRetry = other.m_txPendingRetry;
}

InputSequenceMatcher::InputSequenceMatcher(const InputSequenceMatcher& other) noexcept {
    CopyStateFrom(other);
    m_boundRouter = nullptr;
}

InputSequenceMatcher& InputSequenceMatcher::operator=(const InputSequenceMatcher& other) noexcept {
    if (this != &other) {
        if (m_boundRouter != nullptr) {
            m_boundRouter->DetachSequenceMatcher(this);
            m_boundRouter = nullptr;
        }
        CopyStateFrom(other);
    }
    return *this;
}

InputSequenceMatcher::InputSequenceMatcher(InputSequenceMatcher&& other) noexcept {
    if (other.m_boundRouter != nullptr) {
        other.m_boundRouter->DetachSequenceMatcher(&other);
        other.m_boundRouter = nullptr;
    }
    CopyStateFrom(other);
    m_boundRouter = nullptr;
}

InputSequenceMatcher& InputSequenceMatcher::operator=(InputSequenceMatcher&& other) noexcept {
    if (this != &other) {
        if (m_boundRouter != nullptr) {
            m_boundRouter->DetachSequenceMatcher(this);
            m_boundRouter = nullptr;
        }
        if (other.m_boundRouter != nullptr) {
            other.m_boundRouter->DetachSequenceMatcher(&other);
            other.m_boundRouter = nullptr;
        }
        CopyStateFrom(other);
    }
    return *this;
}

uint32_t InputSequenceMatcher::BuildPriorityOrder(uint32_t (&outOrder)[kMaxPatterns]) const noexcept {
    uint32_t count = 0u;
    for (uint32_t i = 0u; i < kMaxPatterns; ++i) {
        if (!m_slots[i].active) {
            continue;
        }
        const auto& pi = m_slots[i].pattern;
        uint32_t pos = count;
        while (pos > 0u) {
            const auto& prev = m_slots[outOrder[pos - 1u]].pattern;
            const bool higher =
                (pi.priority > prev.priority) || (pi.priority == prev.priority && pi.comboId < prev.comboId);
            if (!higher) {
                break;
            }
            outOrder[pos] = outOrder[pos - 1u];
            --pos;
        }
        outOrder[pos] = i;
        ++count;
    }
    return count;
}

void InputSequenceMatcher::RecordConsumedAction(ActionId actionId) noexcept {
    uint32_t count = m_lastConsumedActionCount;
    AddUniqueAction(m_lastConsumedActions, count, kMaxComboMatchesPerStep * 2u, actionId);
    m_lastConsumedActionCount = static_cast<uint8_t>(count);
}

void InputSequenceMatcher::RecordConsumedEdge(uint32_t edgeIndex) noexcept {
    if (edgeIndex > UINT16_MAX) {
        return;
    }
    const uint16_t idx16 = static_cast<uint16_t>(edgeIndex);
    for (uint32_t i = 0u; i < m_lastConsumedEdgeCount; ++i) {
        if (m_lastConsumedEdgeIndices[i] == idx16) {
            return;
        }
    }
    if (m_lastConsumedEdgeCount < kMaxConsumedEdges) {
        m_lastConsumedEdgeIndices[m_lastConsumedEdgeCount++] = idx16;
    }
}

bool InputSequenceMatcher::WasActionConsumed(ActionId actionId) const noexcept {
    return actionId != 0u && ActionInList(actionId, m_lastConsumedActions, m_lastConsumedActionCount);
}

bool InputSequenceMatcher::WasEdgeConsumed(uint32_t edgeIndex) const noexcept {
    if (edgeIndex > UINT16_MAX) {
        return false;
    }
    const uint16_t idx16 = static_cast<uint16_t>(edgeIndex);
    for (uint32_t i = 0u; i < m_lastConsumedEdgeCount; ++i) {
        if (m_lastConsumedEdgeIndices[i] == idx16) {
            return true;
        }
    }
    return false;
}

void InputSequenceMatcher::Clear() noexcept {
    for (auto& slot : m_slots) {
        slot = {};
    }
    m_triggerSequence = 0u;
    m_lastStepEndNs = 0u;
    m_lastConsumedActionCount = 0u;
    m_lastConsumedEdgeCount = 0u;
    m_txSnapshot = {};
    m_txTick = 0u;
    m_txActive = false;
    m_txPendingRetry = false;
}

void InputSequenceMatcher::ResetState() noexcept {
    for (auto& slot : m_slots) {
        if (!slot.active) {
            continue;
        }
        slot.progress = 0u;
        for (uint32_t i = 0; i < kMaxComboSteps; ++i) {
            slot.timesNs[i] = 0u;
        }
        slot.chordActive = false;
        slot.prevModsSatisfied = false;
        slot.modSatisfiedNs = 0u;
    }
    m_lastStepEndNs = 0u;
    m_lastConsumedActionCount = 0u;
    m_lastConsumedEdgeCount = 0u;
}

void InputSequenceMatcher::OnFocusLost() noexcept {
    ResetState();
    m_txSnapshot = {};
    m_txTick = 0u;
    m_txActive = false;
    m_txPendingRetry = false;
}

InputSequenceMatcher::StateSnapshot InputSequenceMatcher::CaptureState() const noexcept {
    StateSnapshot snap{};
    for (uint32_t i = 0u; i < kMaxPatterns; ++i) {
        const auto& src = m_slots[i];
        auto& dst = snap.slots[i];
        dst.active = src.active;
        if (!src.active) {
            continue;
        }
        dst.comboId = src.pattern.comboId;
        dst.progress = src.progress;
        for (uint32_t k = 0u; k < kMaxComboSteps; ++k) {
            dst.timesNs[k] = src.timesNs[k];
        }
        dst.chordActive = src.chordActive;
        dst.prevModsSatisfied = src.prevModsSatisfied;
        dst.modSatisfiedNs = src.modSatisfiedNs;
    }
    snap.triggerSequence = m_triggerSequence;
    snap.lastStepEndNs = m_lastStepEndNs;
    snap.lastConsumedActionCount = m_lastConsumedActionCount;
    for (uint32_t i = 0u; i < m_lastConsumedActionCount; ++i) {
        snap.lastConsumedActions[i] = m_lastConsumedActions[i];
    }
    snap.lastConsumedEdgeCount = m_lastConsumedEdgeCount;
    for (uint32_t i = 0u; i < m_lastConsumedEdgeCount; ++i) {
        snap.lastConsumedEdgeIndices[i] = m_lastConsumedEdgeIndices[i];
    }
    snap.valid = true;
    return snap;
}

bool InputSequenceMatcher::RestoreState(const StateSnapshot& snapshot) noexcept {
    if (!snapshot.valid || snapshot.lastConsumedActionCount > kMaxComboMatchesPerStep * 2u ||
        snapshot.lastConsumedEdgeCount > kMaxConsumedEdges) {
        return false;
    }
    for (uint32_t i = 0u; i < kMaxPatterns; ++i) {
        if (m_slots[i].active != snapshot.slots[i].active) {
            return false;
        }
        if (m_slots[i].active && m_slots[i].pattern.comboId != snapshot.slots[i].comboId) {
            return false;
        }
    }
    for (uint32_t i = 0u; i < kMaxPatterns; ++i) {
        if (!m_slots[i].active) {
            continue;
        }
        const auto& src = snapshot.slots[i];
        auto& dst = m_slots[i];
        dst.progress = src.progress;
        for (uint32_t k = 0u; k < kMaxComboSteps; ++k) {
            dst.timesNs[k] = src.timesNs[k];
        }
        dst.chordActive = src.chordActive;
        dst.prevModsSatisfied = src.prevModsSatisfied;
        dst.modSatisfiedNs = src.modSatisfiedNs;
    }
    m_triggerSequence = snapshot.triggerSequence;
    m_lastStepEndNs = snapshot.lastStepEndNs;
    m_lastConsumedActionCount = snapshot.lastConsumedActionCount;
    for (uint32_t i = 0u; i < m_lastConsumedActionCount; ++i) {
        m_lastConsumedActions[i] = snapshot.lastConsumedActions[i];
    }
    m_lastConsumedEdgeCount = snapshot.lastConsumedEdgeCount;
    for (uint32_t i = 0u; i < m_lastConsumedEdgeCount; ++i) {
        m_lastConsumedEdgeIndices[i] = snapshot.lastConsumedEdgeIndices[i];
    }
    return true;
}

Result<void> InputSequenceMatcher::BeginStepTransaction(uint64_t simTick) noexcept {
    if (simTick == 0u) {
        return Bad(ErrorCode::InvalidArgument, "sequence matcher transaction tick");
    }
    if (m_txActive) {
        return Bad(ErrorCode::InvalidState, "sequence matcher transaction already open");
    }
    if (m_txPendingRetry) {
        if (m_txTick != simTick) {
            return Bad(ErrorCode::InvalidState, "sequence matcher retry tick mismatch");
        }
        (void)RestoreState(m_txSnapshot);
        m_txActive = true;
        m_txPendingRetry = false;
        return {};
    }
    m_txSnapshot = CaptureState();
    m_txTick = simTick;
    m_txActive = true;
    m_txPendingRetry = false;
    return {};
}

Result<void> InputSequenceMatcher::CommitStepTransaction(uint64_t simTick) noexcept {
    if (!m_txActive || m_txTick != simTick) {
        return Bad(ErrorCode::InvalidState, "no matching open sequence matcher transaction");
    }
    m_txActive = false;
    m_txPendingRetry = false;
    m_txTick = 0u;
    m_txSnapshot = {};
    return {};
}

Result<void> InputSequenceMatcher::RollbackStepTransaction(uint64_t simTick) noexcept {
    if (!m_txActive || m_txTick != simTick) {
        return Bad(ErrorCode::InvalidState, "no matching open sequence matcher transaction");
    }
    (void)RestoreState(m_txSnapshot);
    m_txActive = false;
    m_txPendingRetry = true;
    return {};
}

void InputSequenceMatcher::DiscardStepTransaction() noexcept {
    if (!m_txActive && !m_txPendingRetry) {
        return;
    }
    (void)RestoreState(m_txSnapshot);
    m_txActive = false;
    m_txPendingRetry = false;
    m_txTick = 0u;
    m_txSnapshot = {};
}

Result<void> InputSequenceMatcher::RegisterPattern(const ComboPattern& pattern) noexcept {
    if (pattern.comboId == 0u || pattern.kind > ComboKind::Sequence || pattern.stepCount == 0u ||
        pattern.stepCount > kMaxComboSteps || (pattern.requiredModifiers & ~kModAll) != 0u) {
        return Bad(ErrorCode::InvalidArgument, "combo pattern definition");
    }
    for (uint32_t i = 0; i < pattern.stepCount; ++i) {
        if (pattern.steps[i] == 0u) {
            return Bad(ErrorCode::InvalidArgument, "combo step action ID", i + 1u);
        }
    }
    if (pattern.kind == ComboKind::Chord) {
        if (pattern.stepCount < 2u && pattern.requiredModifiers == kModNone) {
            return Bad(ErrorCode::InvalidArgument, "chord requires 2+ actions or modifier");
        }
        for (uint32_t i = 0; i < pattern.stepCount; ++i) {
            for (uint32_t j = 0; j < i; ++j) {
                if (pattern.steps[i] == pattern.steps[j]) {
                    return Bad(ErrorCode::InvalidArgument, "duplicate chord action", i + 1u);
                }
            }
        }
    } else if (pattern.stepCount < 2u) {
        return Bad(ErrorCode::InvalidArgument, "sequence requires 2+ steps");
    }
    uint32_t freeIdx = kMaxPatterns;
    for (uint32_t i = 0; i < kMaxPatterns; ++i) {
        if (m_slots[i].active) {
            if (m_slots[i].pattern.comboId == pattern.comboId) {
                return Bad(ErrorCode::DuplicateKey, "combo ID already registered");
            }
        } else if (freeIdx == kMaxPatterns) {
            freeIdx = i;
        }
    }
    if (freeIdx == kMaxPatterns) {
        return Bad(ErrorCode::OutOfCapacity, "combo pattern capacity");
    }
    m_slots[freeIdx] = {};
    m_slots[freeIdx].pattern = pattern;
    m_slots[freeIdx].active = true;
    return {};
}

bool InputSequenceMatcher::UnregisterPattern(ComboId comboId) noexcept {
    if (comboId == 0u) {
        return false;
    }
    for (auto& slot : m_slots) {
        if (slot.active && slot.pattern.comboId == comboId) {
            slot = {};
            return true;
        }
    }
    return false;
}

bool InputSequenceMatcher::HasPattern(ComboId comboId) const noexcept {
    if (comboId == 0u) {
        return false;
    }
    for (const auto& slot : m_slots) {
        if (slot.active && slot.pattern.comboId == comboId) {
            return true;
        }
    }
    return false;
}

uint32_t InputSequenceMatcher::PatternCount() const noexcept {
    uint32_t count = 0u;
    for (const auto& slot : m_slots) {
        if (slot.active) {
            ++count;
        }
    }
    return count;
}

uint32_t InputSequenceMatcher::RecordActionPress(ActionId actionId, uint8_t activeModifiers, uint64_t timestampNs,
                                                 uint64_t tick, Span<ComboMatch> outMatches) noexcept {
    m_lastConsumedActionCount = 0u;
    m_lastConsumedEdgeCount = 0u;
    if (actionId == 0u) {
        return 0u;
    }
    RankedComboMatch ranked[kMaxMatches]{};
    uint32_t matchCount = 0u;
    uint32_t order[kMaxPatterns]{};
    const uint32_t activeCount = BuildPriorityOrder(order);
    bool actionConsumed = false;

    for (uint32_t oi = 0u; oi < activeCount; ++oi) {
        auto& slot = m_slots[order[oi]];
        if (!slot.active || slot.pattern.kind != ComboKind::Sequence) {
            continue;
        }
        const auto& p = slot.pattern;
        if (slot.progress > 0u) {
            const uint64_t startNs = slot.timesNs[0];
            const uint64_t lastNs = slot.timesNs[slot.progress - 1u];
            if (timestampNs < lastNs || (p.maxStepGapNs > 0u && (timestampNs - lastNs) > p.maxStepGapNs) ||
                (p.maxTotalWindowNs > 0u && (timestampNs - startNs) > p.maxTotalWindowNs)) {
                slot.progress = 0u;
            }
        }
        if (actionConsumed) {
            if (slot.progress > 0u && PatternContainsAction(p, actionId)) {
                slot.progress = 0u;
            }
            continue;
        }
        const bool modsOk = (activeModifiers & p.requiredModifiers) == p.requiredModifiers;
        if (modsOk && actionId == p.steps[slot.progress]) {
            slot.timesNs[slot.progress] = timestampNs;
            ++slot.progress;
            if (slot.progress == p.stepCount) {
                const ComboMatch match{p.comboId, ComboKind::Sequence, timestampNs, tick, ++m_triggerSequence};
                InsertRankedMatch(ranked, matchCount, kMaxMatches, match, p.priority);
                if (p.consumeOnTrigger) {
                    slot.progress = 0u;
                    actionConsumed = true;
                    for (uint32_t k = 0u; k < p.stepCount; ++k) {
                        RecordConsumedAction(p.steps[k]);
                    }
                } else {
                    // Find longest proper suffix of completed pattern that is also a prefix.
                    uint32_t nextProgress = 0u;
                    for (uint32_t cand = p.stepCount - 1u; cand > 0u; --cand) {
                        const uint32_t offset = p.stepCount - cand;
                        bool prefixMatch = true;
                        for (uint32_t k = 0; k < cand; ++k) {
                            if (p.steps[offset + k] != p.steps[k]) {
                                prefixMatch = false;
                                break;
                            }
                        }
                        if (prefixMatch) {
                            for (uint32_t k = 0; k < cand; ++k) {
                                slot.timesNs[k] = slot.timesNs[offset + k];
                            }
                            nextProgress = cand;
                            break;
                        }
                    }
                    slot.progress = nextProgress;
                }
            }
            continue;
        }

        if (!p.strictOrder && !PatternContainsAction(p, actionId)) {
            continue;
        }

        // Prefix-suffix overlap fallback (e.g. Up, Up, Up, Attack matches Up, Up, Attack).
        uint32_t nextProgress = 0u;
        if (modsOk) {
            ActionId seq[kMaxComboSteps + 1u]{};
            uint64_t times[kMaxComboSteps + 1u]{};
            const uint32_t len = slot.progress + 1u;
            for (uint32_t i = 0; i < slot.progress; ++i) {
                seq[i] = p.steps[i];
                times[i] = slot.timesNs[i];
            }
            seq[slot.progress] = actionId;
            times[slot.progress] = timestampNs;
            const uint32_t maxCand = (slot.progress < p.stepCount - 1u) ? slot.progress : (p.stepCount - 1u);
            for (uint32_t cand = maxCand; cand > 0u; --cand) {
                const uint32_t offset = len - cand;
                bool ok = true;
                for (uint32_t k = 0; k < cand; ++k) {
                    if (seq[offset + k] != p.steps[k]) {
                        ok = false;
                        break;
                    }
                }
                if (ok && cand >= 2u && p.maxTotalWindowNs > 0u &&
                    (times[len - 1u] - times[offset]) > p.maxTotalWindowNs) {
                    ok = false;
                }
                if (ok) {
                    for (uint32_t k = 0; k < cand; ++k) {
                        slot.timesNs[k] = times[offset + k];
                    }
                    nextProgress = cand;
                    break;
                }
            }
        }
        slot.progress = nextProgress;
    }

    if (timestampNs > m_lastStepEndNs) {
        m_lastStepEndNs = timestampNs;
    }

    const uint32_t outCount =
        (outMatches.Data() == nullptr) ? 0u : (matchCount < outMatches.Size() ? matchCount : uint32_t(outMatches.Size()));
    for (uint32_t i = 0; i < outCount; ++i) {
        outMatches[i] = ranked[i].match;
    }
    return outCount;
}

uint32_t InputSequenceMatcher::Evaluate(Span<const ComboActionInput> inputs, uint8_t activeModifiers,
                                        uint64_t timestampNs, uint64_t tick, Span<ComboMatch> outMatches) noexcept {
    m_lastConsumedActionCount = 0u;
    m_lastConsumedEdgeCount = 0u;
    RankedComboMatch ranked[kMaxMatches]{};
    uint32_t matchCount = 0u;
    uint32_t order[kMaxPatterns]{};
    const uint32_t activeCount = BuildPriorityOrder(order);
    ActionId consumedInStep[kMaxActions]{};
    uint32_t consumedInStepCount = 0u;

    for (uint32_t oi = 0u; oi < activeCount; ++oi) {
        auto& slot = m_slots[order[oi]];
        if (!slot.active) {
            continue;
        }
        const auto& p = slot.pattern;
        if (p.kind == ComboKind::Chord) {
            const bool modsOk = (activeModifiers & p.requiredModifiers) == p.requiredModifiers;
            if (modsOk && !slot.prevModsSatisfied) {
                slot.modSatisfiedNs = timestampNs;
            }
            slot.prevModsSatisfied = modsOk;

            bool allActiveNow = true;
            bool allHeldEnd = true;
            for (uint32_t k = 0; k < p.stepCount; ++k) {
                bool found = false;
                bool held = false;
                bool pressed = false;
                for (size_t i = 0; i < inputs.Size(); ++i) {
                    if (inputs[i].actionId == p.steps[k]) {
                        found = true;
                        held = inputs[i].held;
                        pressed = inputs[i].justPressed;
                        break;
                    }
                }
                if (found && pressed) {
                    slot.timesNs[k] = timestampNs;
                }
                if (!found || (!held && !pressed)) {
                    allActiveNow = false;
                }
                if (!found || !held) {
                    allHeldEnd = false;
                }
            }

            const bool satisfied = modsOk && allActiveNow;
            if (satisfied && !slot.chordActive) {
                if (!PatternOverlapsList(p, consumedInStep, consumedInStepCount)) {
                    bool withinGap = true;
                    if (p.maxStepGapNs > 0u) {
                        uint64_t minNs = slot.timesNs[0];
                        uint64_t maxNs = slot.timesNs[0];
                        for (uint32_t k = 1; k < p.stepCount; ++k) {
                            if (slot.timesNs[k] < minNs) {
                                minNs = slot.timesNs[k];
                            }
                            if (slot.timesNs[k] > maxNs) {
                                maxNs = slot.timesNs[k];
                            }
                        }
                        if (p.requiredModifiers != kModNone) {
                            if (slot.modSatisfiedNs < minNs) {
                                minNs = slot.modSatisfiedNs;
                            }
                            if (slot.modSatisfiedNs > maxNs) {
                                maxNs = slot.modSatisfiedNs;
                            }
                        }
                        withinGap = (maxNs >= minNs) && ((maxNs - minNs) <= p.maxStepGapNs);
                    }
                    if (withinGap) {
                        const ComboMatch match{p.comboId, ComboKind::Chord, timestampNs, tick, ++m_triggerSequence};
                        InsertRankedMatch(ranked, matchCount, kMaxMatches, match, p.priority);
                        if (p.consumeOnTrigger) {
                            for (uint32_t k = 0u; k < p.stepCount; ++k) {
                                AddUniqueAction(consumedInStep, consumedInStepCount, kMaxActions, p.steps[k]);
                                RecordConsumedAction(p.steps[k]);
                            }
                        }
                    }
                }
                slot.chordActive = modsOk && allHeldEnd;
            } else if (!modsOk || !allHeldEnd) {
                slot.chordActive = false;
            }
            continue;
        }

        // Sequence pattern evaluated in priority order across justPressed actions.
        for (size_t i = 0; i < inputs.Size(); ++i) {
            if (!inputs[i].justPressed || inputs[i].actionId == 0u) {
                continue;
            }
            const ActionId actionId = inputs[i].actionId;
            if (slot.progress > 0u) {
                const uint64_t startNs = slot.timesNs[0];
                const uint64_t lastNs = slot.timesNs[slot.progress - 1u];
                if (timestampNs < lastNs || (p.maxStepGapNs > 0u && (timestampNs - lastNs) > p.maxStepGapNs) ||
                    (p.maxTotalWindowNs > 0u && (timestampNs - startNs) > p.maxTotalWindowNs)) {
                    slot.progress = 0u;
                }
            }
            if (ActionInList(actionId, consumedInStep, consumedInStepCount)) {
                if (slot.progress > 0u && PatternContainsAction(p, actionId)) {
                    slot.progress = 0u;
                }
                continue;
            }
            const bool modsOk = (activeModifiers & p.requiredModifiers) == p.requiredModifiers;
            if (modsOk && actionId == p.steps[slot.progress]) {
                slot.timesNs[slot.progress] = timestampNs;
                ++slot.progress;
                if (slot.progress == p.stepCount) {
                    const ComboMatch match{p.comboId, ComboKind::Sequence, timestampNs, tick, ++m_triggerSequence};
                    InsertRankedMatch(ranked, matchCount, kMaxMatches, match, p.priority);
                    if (p.consumeOnTrigger) {
                        slot.progress = 0u;
                        for (uint32_t k = 0u; k < p.stepCount; ++k) {
                            AddUniqueAction(consumedInStep, consumedInStepCount, kMaxActions, p.steps[k]);
                            RecordConsumedAction(p.steps[k]);
                        }
                    } else {
                        uint32_t nextProgress = 0u;
                        for (uint32_t cand = p.stepCount - 1u; cand > 0u; --cand) {
                            const uint32_t offset = p.stepCount - cand;
                            bool prefixMatch = true;
                            for (uint32_t k = 0u; k < cand; ++k) {
                                if (p.steps[offset + k] != p.steps[k]) {
                                    prefixMatch = false;
                                    break;
                                }
                            }
                            if (prefixMatch) {
                                for (uint32_t k = 0u; k < cand; ++k) {
                                    slot.timesNs[k] = slot.timesNs[offset + k];
                                }
                                nextProgress = cand;
                                break;
                            }
                        }
                        slot.progress = nextProgress;
                    }
                }
                continue;
            }

            if (!p.strictOrder && !PatternContainsAction(p, actionId)) {
                continue;
            }

            uint32_t nextProgress = 0u;
            if (modsOk) {
                ActionId seq[kMaxComboSteps + 1u]{};
                uint64_t times[kMaxComboSteps + 1u]{};
                const uint32_t len = slot.progress + 1u;
                for (uint32_t k = 0u; k < slot.progress; ++k) {
                    seq[k] = p.steps[k];
                    times[k] = slot.timesNs[k];
                }
                seq[slot.progress] = actionId;
                times[slot.progress] = timestampNs;
                const uint32_t maxCand = (slot.progress < p.stepCount - 1u) ? slot.progress : (p.stepCount - 1u);
                for (uint32_t cand = maxCand; cand > 0u; --cand) {
                    const uint32_t offset = len - cand;
                    bool ok = true;
                    for (uint32_t k = 0u; k < cand; ++k) {
                        if (seq[offset + k] != p.steps[k]) {
                            ok = false;
                            break;
                        }
                    }
                    if (ok && cand >= 2u && p.maxTotalWindowNs > 0u &&
                        (times[len - 1u] - times[offset]) > p.maxTotalWindowNs) {
                        ok = false;
                    }
                    if (ok) {
                        for (uint32_t k = 0u; k < cand; ++k) {
                            slot.timesNs[k] = times[offset + k];
                        }
                        nextProgress = cand;
                        break;
                    }
                }
            }
            slot.progress = nextProgress;
        }
    }

    if (timestampNs > m_lastStepEndNs) {
        m_lastStepEndNs = timestampNs;
    }

    const uint32_t outCount =
        (outMatches.Data() == nullptr) ? 0u : (matchCount < outMatches.Size() ? matchCount : uint32_t(outMatches.Size()));
    for (uint32_t i = 0; i < outCount; ++i) {
        outMatches[i] = ranked[i].match;
    }
    return outCount;
}

uint32_t InputSequenceMatcher::EvaluateFrame(const ActionFrame& frame, uint64_t timestampNs,
                                             Span<ComboMatch> outMatches) noexcept {
    m_lastConsumedActionCount = 0u;
    m_lastConsumedEdgeCount = 0u;
    if (frame.FocusLost()) {
        ResetState();
    }

    // Reconstruct start-of-step held state per action before replaying ordered frame.Edges().
    const auto actions = frame.Actions();
    const auto edges = frame.Edges();
    ActionId actionIds[kMaxActions]{};
    bool actionHeld[kMaxActions]{};
    bool firstEdgeSeen[kMaxActions]{};
    int32_t lastPressEdgeIdx[kMaxActions]{};
    uint32_t actionCount =
        actions.Size() < kMaxActions ? static_cast<uint32_t>(actions.Size()) : kMaxActions;
    for (uint32_t i = 0u; i < actionCount; ++i) {
        actionIds[i] = actions[i].action;
        actionHeld[i] = actions[i].held;
        lastPressEdgeIdx[i] = -1;
    }

    auto findOrAddAction = [&](ActionId aid, bool defaultHeld) noexcept -> uint32_t {
        for (uint32_t i = 0u; i < actionCount; ++i) {
            if (actionIds[i] == aid) {
                return i;
            }
        }
        if (actionCount < kMaxActions) {
            const uint32_t idx = actionCount++;
            actionIds[idx] = aid;
            actionHeld[idx] = defaultHeld;
            firstEdgeSeen[idx] = false;
            lastPressEdgeIdx[idx] = -1;
            return idx;
        }
        return UINT32_MAX;
    };

    for (size_t i = 0u; i < edges.Size(); ++i) {
        const ActionId aid = edges[i].action;
        if (aid == 0u) {
            continue;
        }
        const bool preHeld = (edges[i].kind != EdgeKind::Press);
        const uint32_t idx = findOrAddAction(aid, preHeld);
        if (idx != UINT32_MAX && !firstEdgeSeen[idx]) {
            firstEdgeSeen[idx] = true;
            actionHeld[idx] = preHeld;
        }
    }

    // Anchor per-edge nanosecond timestamps into the caller's step timestamp domain while preserving
    // exact intra-step nanosecond deltas between edges.
    bool hasRawTs = false;
    uint64_t firstRawTsNs = 0u;
    uint64_t lastRawTsNs = 0u;
    for (size_t i = 0u; i < edges.Size(); ++i) {
        if (!edges[i].HasTimestamp()) {
            continue;
        }
        const uint64_t ts = edges[i].TimestampNs();
        if (!hasRawTs) {
            hasRawTs = true;
            firstRawTsNs = ts;
            lastRawTsNs = ts;
        } else if (ts > lastRawTsNs) {
            lastRawTsNs = ts;
        }
    }
    const uint64_t rawSpan = (hasRawTs && lastRawTsNs >= firstRawTsNs) ? (lastRawTsNs - firstRawTsNs) : 0u;
    uint64_t anchorNs = timestampNs;
    if (rawSpan > 0u) {
        if (timestampNs >= rawSpan) {
            anchorNs = timestampNs - rawSpan;
            if (m_lastStepEndNs <= timestampNs && anchorNs < m_lastStepEndNs) {
                anchorNs = m_lastStepEndNs;
            }
        } else {
            anchorNs = timestampNs;
        }
    }
    auto edgeTimeNs = [&](size_t edgeIdx) noexcept -> uint64_t {
        if (!hasRawTs || edgeIdx >= edges.Size() || !edges[edgeIdx].HasTimestamp()) {
            return timestampNs;
        }
        const uint64_t rawTs = edges[edgeIdx].TimestampNs();
        const uint64_t delta = rawTs >= firstRawTsNs ? (rawTs - firstRawTsNs) : 0u;
        return delta > (UINT64_MAX - anchorNs) ? UINT64_MAX : (anchorNs + delta);
    };
    const uint64_t firstEdgeNs = edges.IsEmpty() ? timestampNs : edgeTimeNs(0u);
    const uint64_t lastEdgeNs = edges.IsEmpty() ? timestampNs : edgeTimeNs(edges.Size() - 1u);

    RankedComboMatch ranked[kMaxMatches]{};
    uint32_t matchCount = 0u;
    uint32_t order[kMaxPatterns]{};
    const uint32_t activeCount = BuildPriorityOrder(order);
    const uint8_t mods = frame.Modifiers();
    const uint64_t tick = frame.Tick();

    int32_t seqStepEdgeIdx[kMaxPatterns][kMaxComboSteps];
    for (uint32_t s = 0u; s < kMaxPatterns; ++s) {
        for (uint32_t k = 0u; k < kMaxComboSteps; ++k) {
            seqStepEdgeIdx[s][k] = -1;
        }
    }

    auto clearSeqStepEdges = [&](uint32_t slotIdx) noexcept {
        for (uint32_t k = 0u; k < kMaxComboSteps; ++k) {
            seqStepEdgeIdx[slotIdx][k] = -1;
        }
    };

    auto isChordAllHeld = [&](const ComboPattern& p) noexcept -> bool {
        for (uint32_t k = 0u; k < p.stepCount; ++k) {
            bool held = false;
            for (uint32_t a = 0u; a < actionCount; ++a) {
                if (actionIds[a] == p.steps[k]) {
                    held = actionHeld[a];
                    break;
                }
            }
            if (!held) {
                return false;
            }
        }
        return true;
    };

    auto chordWithinGap = [&](const PatternSlot& slot) noexcept -> bool {
        const auto& p = slot.pattern;
        if (p.maxStepGapNs == 0u) {
            return true;
        }
        uint64_t minNs = slot.timesNs[0];
        uint64_t maxNs = slot.timesNs[0];
        for (uint32_t k = 1u; k < p.stepCount; ++k) {
            if (slot.timesNs[k] < minNs) {
                minNs = slot.timesNs[k];
            }
            if (slot.timesNs[k] > maxNs) {
                maxNs = slot.timesNs[k];
            }
        }
        if (p.requiredModifiers != kModNone) {
            if (slot.modSatisfiedNs < minNs) {
                minNs = slot.modSatisfiedNs;
            }
            if (slot.modSatisfiedNs > maxNs) {
                maxNs = slot.modSatisfiedNs;
            }
        }
        return (maxNs >= minNs) && ((maxNs - minNs) <= p.maxStepGapNs);
    };

    // Update step modifier tracking before replaying edges.
    for (uint32_t oi = 0u; oi < activeCount; ++oi) {
        auto& slot = m_slots[order[oi]];
        if (slot.pattern.kind != ComboKind::Chord) {
            continue;
        }
        const bool modsOk = (mods & slot.pattern.requiredModifiers) == slot.pattern.requiredModifiers;
        if (modsOk && !slot.prevModsSatisfied) {
            slot.modSatisfiedNs = firstEdgeNs;
        }
        slot.prevModsSatisfied = modsOk;
        if (!modsOk) {
            slot.chordActive = false;
        }
    }

    // 1. Sequentially replay ordered frame.Edges() with unified priority arbitration across Chords and Sequences.
    for (size_t ei = 0u; ei < edges.Size(); ++ei) {
        const Edge& edge = edges[ei];
        if (edge.action == 0u) {
            continue;
        }
        const uint64_t edgeNs = edgeTimeNs(ei);
        const uint32_t aIdx = findOrAddAction(edge.action, edge.kind != EdgeKind::Press);

        if (edge.kind == EdgeKind::Cancel) {
            if (aIdx != UINT32_MAX) {
                actionHeld[aIdx] = false;
                lastPressEdgeIdx[aIdx] = -1;
            }
            for (uint32_t oi = 0u; oi < activeCount; ++oi) {
                const uint32_t slotIdx = order[oi];
                auto& slot = m_slots[slotIdx];
                const auto& p = slot.pattern;
                if (!PatternContainsAction(p, edge.action)) {
                    continue;
                }
                if (p.kind == ComboKind::Chord) {
                    slot.chordActive = false;
                    for (uint32_t k = 0u; k < p.stepCount; ++k) {
                        if (p.steps[k] == edge.action) {
                            slot.timesNs[k] = 0u;
                        }
                    }
                } else if (slot.progress > 0u) {
                    slot.progress = 0u;
                    clearSeqStepEdges(slotIdx);
                }
            }
            continue;
        }

        if (edge.kind == EdgeKind::Release) {
            if (aIdx != UINT32_MAX) {
                actionHeld[aIdx] = false;
                lastPressEdgeIdx[aIdx] = -1;
            }
            for (uint32_t oi = 0u; oi < activeCount; ++oi) {
                auto& slot = m_slots[order[oi]];
                if (slot.pattern.kind == ComboKind::Chord && PatternContainsAction(slot.pattern, edge.action)) {
                    slot.chordActive = false;
                }
            }
            continue;
        }

        // EdgeKind::Press: update held state and per-member press timestamp before priority arbitration.
        if (aIdx != UINT32_MAX) {
            actionHeld[aIdx] = true;
            lastPressEdgeIdx[aIdx] = static_cast<int32_t>(ei);
        }
        for (uint32_t oi = 0u; oi < activeCount; ++oi) {
            auto& slot = m_slots[order[oi]];
            if (slot.pattern.kind != ComboKind::Chord) {
                continue;
            }
            for (uint32_t k = 0u; k < slot.pattern.stepCount; ++k) {
                if (slot.pattern.steps[k] == edge.action) {
                    slot.timesNs[k] = edgeNs;
                }
            }
        }

        ActionId consumedAtEdge[kMaxActions]{};
        uint32_t consumedAtEdgeCount = 0u;

        for (uint32_t oi = 0u; oi < activeCount; ++oi) {
            const uint32_t slotIdx = order[oi];
            auto& slot = m_slots[slotIdx];
            const auto& p = slot.pattern;

            if (p.kind == ComboKind::Chord) {
                const bool modsOk = (mods & p.requiredModifiers) == p.requiredModifiers;
                const bool allHeldNow = modsOk && isChordAllHeld(p);
                if (!allHeldNow) {
                    slot.chordActive = false;
                    continue;
                }
                if (slot.chordActive) {
                    continue;
                }
                if (PatternOverlapsList(p, consumedAtEdge, consumedAtEdgeCount)) {
                    // Suppressed by a higher-priority consumeOnTrigger combo; latch while held.
                    slot.chordActive = true;
                    continue;
                }
                if (chordWithinGap(slot)) {
                    const ComboMatch match{p.comboId, ComboKind::Chord, edgeNs, tick, ++m_triggerSequence};
                    InsertRankedMatch(ranked, matchCount, kMaxMatches, match, p.priority);
                    if (p.consumeOnTrigger) {
                        RecordConsumedEdge(static_cast<uint32_t>(ei));
                        for (uint32_t k = 0u; k < p.stepCount; ++k) {
                            const ActionId memberAct = p.steps[k];
                            AddUniqueAction(consumedAtEdge, consumedAtEdgeCount, kMaxActions, memberAct);
                            RecordConsumedAction(memberAct);
                            for (uint32_t a = 0u; a < actionCount; ++a) {
                                if (actionIds[a] == memberAct && lastPressEdgeIdx[a] >= 0) {
                                    RecordConsumedEdge(static_cast<uint32_t>(lastPressEdgeIdx[a]));
                                    break;
                                }
                            }
                        }
                    }
                }
                slot.chordActive = true;
                continue;
            }

            // ComboKind::Sequence evaluated at this exact Press edge.
            if (slot.progress > 0u) {
                const uint64_t startNs = slot.timesNs[0];
                const uint64_t lastNs = slot.timesNs[slot.progress - 1u];
                if (edgeNs < lastNs || (p.maxStepGapNs > 0u && (edgeNs - lastNs) > p.maxStepGapNs) ||
                    (p.maxTotalWindowNs > 0u && (edgeNs - startNs) > p.maxTotalWindowNs)) {
                    slot.progress = 0u;
                    clearSeqStepEdges(slotIdx);
                }
            }
            if (ActionInList(edge.action, consumedAtEdge, consumedAtEdgeCount)) {
                if (slot.progress > 0u && PatternContainsAction(p, edge.action)) {
                    slot.progress = 0u;
                    clearSeqStepEdges(slotIdx);
                }
                continue;
            }
            const bool modsOk = (mods & p.requiredModifiers) == p.requiredModifiers;
            if (modsOk && edge.action == p.steps[slot.progress]) {
                slot.timesNs[slot.progress] = edgeNs;
                seqStepEdgeIdx[slotIdx][slot.progress] = static_cast<int32_t>(ei);
                ++slot.progress;
                if (slot.progress == p.stepCount) {
                    const ComboMatch match{p.comboId, ComboKind::Sequence, edgeNs, tick, ++m_triggerSequence};
                    InsertRankedMatch(ranked, matchCount, kMaxMatches, match, p.priority);
                    if (p.consumeOnTrigger) {
                        RecordConsumedEdge(static_cast<uint32_t>(ei));
                        for (uint32_t k = 0u; k < p.stepCount; ++k) {
                            AddUniqueAction(consumedAtEdge, consumedAtEdgeCount, kMaxActions, p.steps[k]);
                            RecordConsumedAction(p.steps[k]);
                            if (seqStepEdgeIdx[slotIdx][k] >= 0) {
                                RecordConsumedEdge(static_cast<uint32_t>(seqStepEdgeIdx[slotIdx][k]));
                            }
                        }
                        slot.progress = 0u;
                        clearSeqStepEdges(slotIdx);
                    } else {
                        uint32_t nextProgress = 0u;
                        for (uint32_t cand = p.stepCount - 1u; cand > 0u; --cand) {
                            const uint32_t offset = p.stepCount - cand;
                            bool prefixMatch = true;
                            for (uint32_t k = 0u; k < cand; ++k) {
                                if (p.steps[offset + k] != p.steps[k]) {
                                    prefixMatch = false;
                                    break;
                                }
                            }
                            if (prefixMatch) {
                                for (uint32_t k = 0u; k < cand; ++k) {
                                    slot.timesNs[k] = slot.timesNs[offset + k];
                                    seqStepEdgeIdx[slotIdx][k] = seqStepEdgeIdx[slotIdx][offset + k];
                                }
                                for (uint32_t k = cand; k < kMaxComboSteps; ++k) {
                                    seqStepEdgeIdx[slotIdx][k] = -1;
                                }
                                nextProgress = cand;
                                break;
                            }
                        }
                        if (nextProgress == 0u) {
                            clearSeqStepEdges(slotIdx);
                        }
                        slot.progress = nextProgress;
                    }
                }
                continue;
            }

            if (!p.strictOrder && !PatternContainsAction(p, edge.action)) {
                continue;
            }

            uint32_t nextProgress = 0u;
            if (modsOk) {
                ActionId seq[kMaxComboSteps + 1u]{};
                uint64_t times[kMaxComboSteps + 1u]{};
                int32_t edgeIndices[kMaxComboSteps + 1u]{};
                const uint32_t len = slot.progress + 1u;
                for (uint32_t k = 0u; k < slot.progress; ++k) {
                    seq[k] = p.steps[k];
                    times[k] = slot.timesNs[k];
                    edgeIndices[k] = seqStepEdgeIdx[slotIdx][k];
                }
                seq[slot.progress] = edge.action;
                times[slot.progress] = edgeNs;
                edgeIndices[slot.progress] = static_cast<int32_t>(ei);
                const uint32_t maxCand = (slot.progress < p.stepCount - 1u) ? slot.progress : (p.stepCount - 1u);
                for (uint32_t cand = maxCand; cand > 0u; --cand) {
                    const uint32_t offset = len - cand;
                    bool ok = true;
                    for (uint32_t k = 0u; k < cand; ++k) {
                        if (seq[offset + k] != p.steps[k]) {
                            ok = false;
                            break;
                        }
                    }
                    if (ok && cand >= 2u && p.maxTotalWindowNs > 0u &&
                        (times[len - 1u] - times[offset]) > p.maxTotalWindowNs) {
                        ok = false;
                    }
                    if (ok) {
                        for (uint32_t k = 0u; k < cand; ++k) {
                            slot.timesNs[k] = times[offset + k];
                            seqStepEdgeIdx[slotIdx][k] = edgeIndices[offset + k];
                        }
                        for (uint32_t k = cand; k < kMaxComboSteps; ++k) {
                            seqStepEdgeIdx[slotIdx][k] = -1;
                        }
                        nextProgress = cand;
                        break;
                    }
                }
            }
            if (nextProgress == 0u) {
                clearSeqStepEdges(slotIdx);
            }
            slot.progress = nextProgress;
        }
    }

    // 2. Post-edge Chord check for modifier-only transitions (e.g. Shift pressed while an action is already held).
    ActionId consumedAtPost[kMaxActions]{};
    uint32_t consumedAtPostCount = 0u;
    for (uint32_t oi = 0u; oi < activeCount; ++oi) {
        auto& slot = m_slots[order[oi]];
        if (slot.pattern.kind != ComboKind::Chord) {
            continue;
        }
        const auto& p = slot.pattern;
        const bool modsOk = (mods & p.requiredModifiers) == p.requiredModifiers;
        const bool allHeldEnd = modsOk && isChordAllHeld(p);
        if (!allHeldEnd) {
            slot.chordActive = false;
            continue;
        }
        if (slot.chordActive) {
            continue;
        }
        if (PatternOverlapsList(p, consumedAtPost, consumedAtPostCount)) {
            slot.chordActive = true;
            continue;
        }
        if (chordWithinGap(slot)) {
            const ComboMatch match{p.comboId, ComboKind::Chord, timestampNs, tick, ++m_triggerSequence};
            InsertRankedMatch(ranked, matchCount, kMaxMatches, match, p.priority);
            if (p.consumeOnTrigger) {
                for (uint32_t k = 0u; k < p.stepCount; ++k) {
                    const ActionId memberAct = p.steps[k];
                    AddUniqueAction(consumedAtPost, consumedAtPostCount, kMaxActions, memberAct);
                    RecordConsumedAction(memberAct);
                    for (uint32_t a = 0u; a < actionCount; ++a) {
                        if (actionIds[a] == memberAct && lastPressEdgeIdx[a] >= 0) {
                            RecordConsumedEdge(static_cast<uint32_t>(lastPressEdgeIdx[a]));
                            break;
                        }
                    }
                }
            }
        }
        slot.chordActive = true;
    }

    const uint64_t stepEndNs = lastEdgeNs > timestampNs ? lastEdgeNs : timestampNs;
    if (stepEndNs > m_lastStepEndNs) {
        m_lastStepEndNs = stepEndNs;
    }

    const uint32_t outCount =
        (outMatches.Data() == nullptr) ? 0u : (matchCount < outMatches.Size() ? matchCount : uint32_t(outMatches.Size()));
    for (uint32_t i = 0; i < outCount; ++i) {
        outMatches[i] = ranked[i].match;
    }
    return outCount;
}
} // namespace nova::input

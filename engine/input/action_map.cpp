#include "action_map.hpp"

#include <math.h>

namespace nova::input {
namespace {
Error Invalid(ErrorCode code, const char* why, uint32_t index = 0) {
    return {code, "ActionMap", why, index};
}
bool Valid(const Calibration& p) {
    return isfinite(p.inner) && isfinite(p.outer) && isfinite(p.scale) && isfinite(p.press) && isfinite(p.release) &&
           p.inner >= 0 && p.inner < p.outer && p.outer <= 1 && p.scale != 0 && AbsFloat(p.scale) <= 1024 &&
           p.release >= 0 && p.release < p.press && p.press <= 1 && p.deadzone <= Deadzone::Axial;
}
bool Uses(const InputBinding& b, uint32_t code) {
    return code && (b.primaryCode == code || b.negativeCode == code || b.upCode == code || b.downCode == code);
}
bool Conflict(const InputBinding& a, ContextGroupId groupA, const InputBinding& b, ContextGroupId groupB) {
    // Bindings in two distinct non-zero context groups may reuse the same physical control.
    if (groupA != kGlobalContextGroup && groupB != kGlobalContextGroup && groupA != groupB) {
        return false;
    }
    if (a.device != b.device || (a.padSlot != kNoSlot && b.padSlot != kNoSlot && a.padSlot != b.padSlot)) {
        return false;
    }
    if (a.requiredModifiers != b.requiredModifiers) {
        return false;
    }
    return Uses(b, a.primaryCode) || Uses(b, a.negativeCode) || Uses(b, a.upCode) || Uses(b, a.downCode);
}
bool Composite(const InputBinding& b, ActionValueType type) {
    if (IsTouchSlot(b) || IsMouseHover(b) || IsMouseWheelY(b)) {
        return type == (IsMouseWheelY(b) ? ActionValueType::Axis1D : ActionValueType::Pointer) &&
               !b.negativeCode && !b.upCode && !b.downCode && b.requiredModifiers == kModNone;
    }
    if (!b.negativeCode && !b.upCode && !b.downCode) {
        return true;
    }
    if (!b.negativeCode || b.primaryCode == b.negativeCode) {
        return false;
    }
    if (type == ActionValueType::Axis1D) {
        return !b.upCode && !b.downCode;
    }
    return type == ActionValueType::Axis2D && b.upCode && b.downCode && b.upCode != b.downCode &&
           b.upCode != b.primaryCode && b.upCode != b.negativeCode && b.downCode != b.primaryCode &&
           b.downCode != b.negativeCode;
}
float Remap(float x, const Calibration& p) {
    const float v = AbsFloat(x);
    if (v <= p.inner) {
        return 0;
    }
    const float a = v >= p.outer ? 1 : (v - p.inner) / (p.outer - p.inner);
    return x < 0 ? -a : a;
}
} // namespace
uint32_t ActionMap::ActionIndex(ActionId id) const {
    for (uint32_t i = 0; i < m_actions.Size(); ++i) {
        if (m_actions.Data()[i].actionId == id) {
            return i;
        }
    }
    return UINT32_MAX;
}
uint32_t ActionMap::BindingIndex(BindingId id) const {
    for (uint32_t i = 0; i < m_bindings.Size(); ++i) {
        if (m_bindings.Data()[i].stableBindingId == id) {
            return i;
        }
    }
    return UINT32_MAX;
}
Result<void> ActionMap::Load(AllocatorContext allocator, Span<const ActionDef> actions,
                             Span<const InputBinding> bindings) {
    if (!allocator.IsValid() || !actions.Data() || !bindings.Data() || !actions.Size() || !bindings.Size()) {
        return Invalid(ErrorCode::InvalidArgument, "empty map");
    }
    if (actions.Size() > kMaxActions || bindings.Size() > kMaxBindings || m_revision == UINT64_MAX) {
        return Invalid(ErrorCode::OutOfCapacity, "map capacity");
    }
    ActionMap next;
    next.m_actions = Array<ActionDef>(allocator);
    next.m_bindings = Array<InputBinding>(allocator);
    if (!next.m_actions.Reserve(actions.Size()) || !next.m_bindings.Reserve(bindings.Size())) {
        return Invalid(ErrorCode::OutOfMemory, "map");
    }
    bool used[kMaxActions]{};
    for (uint32_t i = 0; i < actions.Size(); ++i) {
        const auto& a = actions[i];
        if (!a.actionId || a.type > ActionValueType::Pointer || a.aggregate > AggregateMode::LastChanged ||
            (a.type == ActionValueType::Pointer && a.aggregate != AggregateMode::LastChanged)) {
            return Invalid(ErrorCode::InvalidArgument, "action definition", i + 1);
        }
        if (next.ActionIndex(a.actionId) != UINT32_MAX) {
            return Invalid(ErrorCode::DuplicateKey, "action ID", i + 1);
        }
        if (!next.m_actions.TryPushBack(a)) {
            return Invalid(ErrorCode::OutOfMemory, "action table", i + 1);
        }
    }
    for (uint32_t i = 0; i < bindings.Size(); ++i) {
        const auto& b = bindings[i];
        const uint32_t index = next.ActionIndex(b.actionId);
        if (index == UINT32_MAX) {
            return Invalid(ErrorCode::MissingDependency, "action ID", i + 1);
        }
        const auto type = actions[index].type;
        const ContextGroupId groupA = actions[index].contextGroup;
        if (!b.stableBindingId || !b.primaryCode || b.device > DeviceKind::Virtual || !Valid(b.calibration) ||
            !Composite(b, type) || (b.requiredModifiers & ~kModAll) != 0u ||
            (b.padSlot != kNoSlot && (b.device != DeviceKind::Gamepad || b.padSlot >= kPadLimit)) ||
            (type == ActionValueType::Pointer && b.device != DeviceKind::Mouse && b.device != DeviceKind::Touch)) {
            return Invalid(ErrorCode::InvalidArgument, "binding definition or calibration", i + 1);
        }
        for (uint32_t j = 0; j < i; ++j) {
            if (b.stableBindingId == bindings[j].stableBindingId) {
                return Invalid(ErrorCode::DuplicateKey, "binding ID", i + 1);
            }
            const uint32_t indexB = next.ActionIndex(bindings[j].actionId);
            const ContextGroupId groupB = indexB != UINT32_MAX ? actions[indexB].contextGroup : kGlobalContextGroup;
            if (Conflict(b, groupA, bindings[j], groupB)) {
                return Invalid(ErrorCode::AlreadyExists, "control collision", i + 1);
            }
        }
        used[index] = true;
        if (!next.m_bindings.TryPushBack(b)) {
            return Invalid(ErrorCode::OutOfMemory, "bindings", i + 1);
        }
        auto* data = next.m_bindings.Data();
        uint32_t j = i;
        while (j && data[j - 1].stableBindingId > b.stableBindingId) {
            data[j] = data[j - 1];
            --j;
        }
        data[j] = b;
    }
    for (uint32_t i = 0; i < actions.Size(); ++i) {
        if (!used[i]) {
            return Invalid(ErrorCode::MissingDependency, "unbound action", i + 1);
        }
    }
    next.m_revision = m_revision + 1;
    next.m_explicitEmpty = false;
    *this = std::move(next);
    return {};
}
Result<void> ActionMap::LoadEmpty(AllocatorContext allocator) {
    if (!allocator.IsValid()) {
        return Invalid(ErrorCode::InvalidArgument, "empty allocator");
    }
    if (m_revision == UINT64_MAX) {
        return Invalid(ErrorCode::OutOfCapacity, "map revision");
    }
    ActionMap next;
    next.m_actions = Array<ActionDef>(allocator);
    next.m_bindings = Array<InputBinding>(allocator);
    next.m_revision = m_revision + 1;
    next.m_explicitEmpty = true;
    *this = std::move(next);
    return {};
}

namespace {

class JsonReader {
public:
    explicit JsonReader(StringView text) noexcept : m_text(text) {}

    void SkipWs() noexcept {
        while (m_pos < m_text.Size()) {
            const char c = m_text.Data()[m_pos];
            if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
                ++m_pos;
            } else {
                break;
            }
        }
    }

    [[nodiscard]] bool AtEnd() noexcept {
        SkipWs();
        return m_pos >= m_text.Size();
    }

    [[nodiscard]] char Peek() noexcept {
        SkipWs();
        return m_pos < m_text.Size() ? m_text.Data()[m_pos] : '\0';
    }

    [[nodiscard]] bool Consume(char ch) noexcept {
        SkipWs();
        if (m_pos < m_text.Size() && m_text.Data()[m_pos] == ch) {
            ++m_pos;
            return true;
        }
        return false;
    }

    [[nodiscard]] bool ReadString(StringView& out) noexcept {
        SkipWs();
        if (m_pos >= m_text.Size() || m_text.Data()[m_pos] != '"') {
            return false;
        }
        ++m_pos;
        const size_t start = m_pos;
        while (m_pos < m_text.Size()) {
            const char c = m_text.Data()[m_pos];
            if (c == '"') {
                out = StringView(m_text.Data() + start, m_pos - start);
                ++m_pos;
                return true;
            }
            if (c == '\\' || static_cast<unsigned char>(c) < 0x20u) {
                return false;
            }
            ++m_pos;
        }
        return false;
    }

    [[nodiscard]] bool ReadU64(uint64_t& out) noexcept {
        SkipWs();
        if (m_pos >= m_text.Size()) {
            return false;
        }
        const char first = m_text.Data()[m_pos];
        if (first < '0' || first > '9') {
            return false;
        }
        uint64_t value = 0;
        if (first == '0') {
            ++m_pos;
            if (m_pos < m_text.Size()) {
                const char next = m_text.Data()[m_pos];
                if (next >= '0' && next <= '9') {
                    return false;
                }
            }
        } else {
            while (m_pos < m_text.Size()) {
                const char c = m_text.Data()[m_pos];
                if (c < '0' || c > '9') {
                    break;
                }
                const uint64_t digit = static_cast<uint64_t>(c - '0');
                if (value > (UINT64_MAX - digit) / 10u) {
                    return false;
                }
                value = value * 10u + digit;
                ++m_pos;
            }
        }
        if (m_pos < m_text.Size()) {
            const char c = m_text.Data()[m_pos];
            if (c == '.' || c == 'e' || c == 'E') {
                return false;
            }
        }
        out = value;
        return true;
    }

    [[nodiscard]] bool ReadU32(uint32_t& out) noexcept {
        uint64_t v = 0;
        if (!ReadU64(v) || v > UINT32_MAX) {
            return false;
        }
        out = static_cast<uint32_t>(v);
        return true;
    }

    [[nodiscard]] bool ReadFloat(float& out) noexcept {
        SkipWs();
        if (m_pos >= m_text.Size()) {
            return false;
        }
        bool neg = false;
        if (m_text.Data()[m_pos] == '-') {
            neg = true;
            ++m_pos;
        }
        if (m_pos >= m_text.Size()) {
            return false;
        }
        const char first = m_text.Data()[m_pos];
        if (first < '0' || first > '9') {
            return false;
        }
        double val = 0.0;
        if (first == '0') {
            ++m_pos;
            if (m_pos < m_text.Size()) {
                const char next = m_text.Data()[m_pos];
                if (next >= '0' && next <= '9') {
                    return false;
                }
            }
        } else {
            while (m_pos < m_text.Size()) {
                const char c = m_text.Data()[m_pos];
                if (c < '0' || c > '9') {
                    break;
                }
                val = val * 10.0 + static_cast<double>(c - '0');
                ++m_pos;
            }
        }
        if (m_pos < m_text.Size() && m_text.Data()[m_pos] == '.') {
            ++m_pos;
            if (m_pos >= m_text.Size() || m_text.Data()[m_pos] < '0' || m_text.Data()[m_pos] > '9') {
                return false;
            }
            double scale = 0.1;
            while (m_pos < m_text.Size()) {
                const char c = m_text.Data()[m_pos];
                if (c < '0' || c > '9') {
                    break;
                }
                val += static_cast<double>(c - '0') * scale;
                scale *= 0.1;
                ++m_pos;
            }
        }
        if (m_pos < m_text.Size() && (m_text.Data()[m_pos] == 'e' || m_text.Data()[m_pos] == 'E')) {
            ++m_pos;
            bool expNeg = false;
            if (m_pos < m_text.Size() && (m_text.Data()[m_pos] == '+' || m_text.Data()[m_pos] == '-')) {
                expNeg = (m_text.Data()[m_pos] == '-');
                ++m_pos;
            }
            if (m_pos >= m_text.Size() || m_text.Data()[m_pos] < '0' || m_text.Data()[m_pos] > '9') {
                return false;
            }
            int exp = 0;
            while (m_pos < m_text.Size()) {
                const char c = m_text.Data()[m_pos];
                if (c < '0' || c > '9') {
                    break;
                }
                if (exp < 1000) {
                    exp = exp * 10 + (c - '0');
                }
                ++m_pos;
            }
            if (exp > 38) {
                return false;
            }
            double pow10 = 1.0;
            for (int i = 0; i < exp; ++i) {
                pow10 *= 10.0;
            }
            val = expNeg ? (val / pow10) : (val * pow10);
        }
        if (neg) {
            val = -val;
        }
        const float result = static_cast<float>(val);
        if (!isfinite(result)) {
            return false;
        }
        out = result;
        return true;
    }

private:
    StringView m_text;
    size_t m_pos = 0;
};

[[nodiscard]] bool ParseActionType(StringView s, ActionValueType& out) noexcept {
    if (s == StringView("Button")) {
        out = ActionValueType::Button;
        return true;
    }
    if (s == StringView("Axis1D")) {
        out = ActionValueType::Axis1D;
        return true;
    }
    if (s == StringView("Axis2D")) {
        out = ActionValueType::Axis2D;
        return true;
    }
    if (s == StringView("Pointer")) {
        out = ActionValueType::Pointer;
        return true;
    }
    return false;
}

[[nodiscard]] bool ParseAggregate(StringView s, AggregateMode& out) noexcept {
    if (s == StringView("MaxMagnitude")) {
        out = AggregateMode::MaxMagnitude;
        return true;
    }
    if (s == StringView("SumClamp")) {
        out = AggregateMode::SumClamp;
        return true;
    }
    if (s == StringView("LastChanged")) {
        out = AggregateMode::LastChanged;
        return true;
    }
    return false;
}

[[nodiscard]] bool ParseDeviceKind(StringView s, DeviceKind& out) noexcept {
    if (s == StringView("Keyboard")) {
        out = DeviceKind::Keyboard;
        return true;
    }
    if (s == StringView("Mouse")) {
        out = DeviceKind::Mouse;
        return true;
    }
    if (s == StringView("Touch")) {
        out = DeviceKind::Touch;
        return true;
    }
    if (s == StringView("Gamepad")) {
        out = DeviceKind::Gamepad;
        return true;
    }
    if (s == StringView("Virtual")) {
        out = DeviceKind::Virtual;
        return true;
    }
    return false;
}

[[nodiscard]] bool ParseModifierToken(StringView s, uint8_t& outBit) noexcept {
    if (s == StringView("Shift")) {
        outBit = kModShift;
        return true;
    }
    if (s == StringView("Ctrl") || s == StringView("Control")) {
        outBit = kModCtrl;
        return true;
    }
    if (s == StringView("Alt")) {
        outBit = kModAlt;
        return true;
    }
    if (s == StringView("Meta")) {
        outBit = kModMeta;
        return true;
    }
    if (s == StringView("CapsLock")) {
        outBit = kModCapsLock;
        return true;
    }
    if (s == StringView("NumLock")) {
        outBit = kModNumLock;
        return true;
    }
    return false;
}

[[nodiscard]] bool ReadControlCode(JsonReader& r, uint32_t& outCode) noexcept {
    if (r.Peek() == '"') {
        StringView name;
        if (!r.ReadString(name)) {
            return false;
        }
        const uint32_t code = ControlCodeFromW3cCode(name);
        if (code == 0u) {
            return false;
        }
        outCode = code;
        return true;
    }
    return r.ReadU32(outCode);
}

[[nodiscard]] bool ReadModifiersField(JsonReader& r, uint8_t& outMask) noexcept {
    const char p = r.Peek();
    if (p == '[') {
        if (!r.Consume('[')) {
            return false;
        }
        uint8_t mask = kModNone;
        if (r.Consume(']')) {
            outMask = mask;
            return true;
        }
        uint32_t count = 0;
        for (;;) {
            if (count >= 16u) {
                return false;
            }
            StringView tok;
            uint8_t bit = kModNone;
            if (!r.ReadString(tok) || !ParseModifierToken(tok, bit)) {
                return false;
            }
            mask |= bit;
            ++count;
            if (r.Consume(']')) {
                outMask = mask;
                return true;
            }
            if (!r.Consume(',')) {
                return false;
            }
        }
    }
    if (p == '"') {
        StringView tok;
        uint8_t bit = kModNone;
        if (!r.ReadString(tok) || !ParseModifierToken(tok, bit)) {
            return false;
        }
        outMask = bit;
        return true;
    }
    uint32_t raw = 0;
    if (!r.ReadU32(raw) || raw > kModAll) {
        return false;
    }
    outMask = static_cast<uint8_t>(raw);
    return true;
}

[[nodiscard]] bool ReadCalibration(JsonReader& r, Calibration& out) noexcept {
    if (!r.Consume('{')) {
        return false;
    }
    if (r.Consume('}')) {
        return true;
    }
    uint32_t seen = 0u;
    for (;;) {
        StringView key;
        if (!r.ReadString(key) || !r.Consume(':')) {
            return false;
        }
        uint32_t fieldBit = 0u;
        if (key == StringView("inner")) {
            fieldBit = 1u << 0u;
            if ((seen & fieldBit) != 0u || !r.ReadFloat(out.inner)) {
                return false;
            }
        } else if (key == StringView("outer")) {
            fieldBit = 1u << 1u;
            if ((seen & fieldBit) != 0u || !r.ReadFloat(out.outer)) {
                return false;
            }
        } else if (key == StringView("scale")) {
            fieldBit = 1u << 2u;
            if ((seen & fieldBit) != 0u || !r.ReadFloat(out.scale)) {
                return false;
            }
        } else if (key == StringView("press")) {
            fieldBit = 1u << 3u;
            if ((seen & fieldBit) != 0u || !r.ReadFloat(out.press)) {
                return false;
            }
        } else if (key == StringView("release")) {
            fieldBit = 1u << 4u;
            if ((seen & fieldBit) != 0u || !r.ReadFloat(out.release)) {
                return false;
            }
        } else if (key == StringView("deadzone")) {
            fieldBit = 1u << 5u;
            StringView dz;
            if ((seen & fieldBit) != 0u || !r.ReadString(dz)) {
                return false;
            }
            if (dz == StringView("Radial")) {
                out.deadzone = Deadzone::Radial;
            } else if (dz == StringView("Axial")) {
                out.deadzone = Deadzone::Axial;
            } else {
                return false;
            }
        } else {
            return false;
        }
        seen |= fieldBit;
        if (r.Consume('}')) {
            return true;
        }
        if (!r.Consume(',')) {
            return false;
        }
    }
}

} // namespace

Result<void> ActionMap::LoadFromJson(AllocatorContext allocator, StringView jsonText) {
    constexpr size_t kMaxActionMapJsonBytes = 65536u;
    if (!allocator.IsValid() || jsonText.IsEmpty()) {
        return Invalid(ErrorCode::InvalidArgument, "empty action map json");
    }
    if (jsonText.Size() > kMaxActionMapJsonBytes) {
        return Invalid(ErrorCode::OutOfCapacity, "action map json exceeds 64 KiB");
    }
    JsonReader reader(jsonText);
    if (!reader.Consume('{')) {
        return Invalid(ErrorCode::InvalidArgument, "expected json object");
    }

    Array<ActionDef> parsedActions(allocator);
    Array<InputBinding> parsedBindings(allocator);
    if (!parsedActions.Reserve(kMaxActions) || !parsedBindings.Reserve(kMaxBindings)) {
        return Invalid(ErrorCode::OutOfMemory, "json action map scratch");
    }
    bool hasActionsField = false;
    bool hasBindingsField = false;
    bool hasVersion = false;

    if (!reader.Consume('}')) {
        for (;;) {
            StringView topKey;
            if (!reader.ReadString(topKey) || !reader.Consume(':')) {
                return Invalid(ErrorCode::InvalidArgument, "malformed top-level field");
            }
            if (topKey == StringView("version")) {
                if (hasVersion) {
                    return Invalid(ErrorCode::DuplicateKey, "duplicate version");
                }
                uint32_t version = 0;
                if (!reader.ReadU32(version)) {
                    return Invalid(ErrorCode::InvalidArgument, "invalid version");
                }
                if (version != 1u) {
                    return Invalid(ErrorCode::VersionMismatch, "unsupported action map json version");
                }
                hasVersion = true;
            } else if (topKey == StringView("actions")) {
                if (hasActionsField) {
                    return Invalid(ErrorCode::DuplicateKey, "duplicate actions");
                }
                hasActionsField = true;
                if (!reader.Consume('[')) {
                    return Invalid(ErrorCode::InvalidArgument, "expected actions array");
                }
                if (!reader.Consume(']')) {
                    for (;;) {
                        const uint32_t actionIdx = static_cast<uint32_t>(parsedActions.Size());
                        if (actionIdx >= kMaxActions) {
                            return Invalid(ErrorCode::OutOfCapacity, "too many actions", actionIdx + 1u);
                        }
                        if (!reader.Consume('{')) {
                            return Invalid(ErrorCode::InvalidArgument, "expected action object", actionIdx + 1u);
                        }
                        ActionDef def{};
                        uint32_t seenFields = 0u;
                        float bufferSeconds = 0.0f;
                        uint32_t fixedHz = 60u;
                        if (!reader.Consume('}')) {
                            for (;;) {
                                StringView f;
                                if (!reader.ReadString(f) || !reader.Consume(':')) {
                                    return Invalid(ErrorCode::InvalidArgument, "malformed action field",
                                                   actionIdx + 1u);
                                }
                                uint32_t bit = 0u;
                                if (f == StringView("id")) {
                                    bit = 1u << 0u;
                                    if ((seenFields & bit) != 0u) {
                                        return Invalid(ErrorCode::DuplicateKey, "duplicate action field",
                                                       actionIdx + 1u);
                                    }
                                    if (!reader.ReadU64(def.actionId)) {
                                        return Invalid(ErrorCode::InvalidArgument, "invalid action id",
                                                       actionIdx + 1u);
                                    }
                                } else if (f == StringView("type")) {
                                    bit = 1u << 1u;
                                    StringView tv;
                                    if ((seenFields & bit) != 0u) {
                                        return Invalid(ErrorCode::DuplicateKey, "duplicate action field",
                                                       actionIdx + 1u);
                                    }
                                    if (!reader.ReadString(tv) || !ParseActionType(tv, def.type)) {
                                        return Invalid(ErrorCode::InvalidArgument, "invalid action type",
                                                       actionIdx + 1u);
                                    }
                                } else if (f == StringView("aggregate")) {
                                    bit = 1u << 2u;
                                    StringView av;
                                    if ((seenFields & bit) != 0u) {
                                        return Invalid(ErrorCode::DuplicateKey, "duplicate action field",
                                                       actionIdx + 1u);
                                    }
                                    if (!reader.ReadString(av) || !ParseAggregate(av, def.aggregate)) {
                                        return Invalid(ErrorCode::InvalidArgument, "invalid action aggregate",
                                                       actionIdx + 1u);
                                    }
                                } else if (f == StringView("bufferTicks")) {
                                    bit = 1u << 3u;
                                    if ((seenFields & bit) != 0u) {
                                        return Invalid(ErrorCode::DuplicateKey, "duplicate action field",
                                                       actionIdx + 1u);
                                    }
                                    if (!reader.ReadU32(def.bufferTicks)) {
                                        return Invalid(ErrorCode::InvalidArgument, "invalid bufferTicks",
                                                       actionIdx + 1u);
                                    }
                                } else if (f == StringView("bufferSeconds")) {
                                    bit = 1u << 4u;
                                    if ((seenFields & bit) != 0u) {
                                        return Invalid(ErrorCode::DuplicateKey, "duplicate action field",
                                                       actionIdx + 1u);
                                    }
                                    if (!reader.ReadFloat(bufferSeconds) || bufferSeconds < 0.0f) {
                                        return Invalid(ErrorCode::InvalidArgument, "invalid bufferSeconds",
                                                       actionIdx + 1u);
                                    }
                                } else if (f == StringView("fixedHz")) {
                                    bit = 1u << 5u;
                                    if ((seenFields & bit) != 0u) {
                                        return Invalid(ErrorCode::DuplicateKey, "duplicate action field",
                                                       actionIdx + 1u);
                                    }
                                    if (!reader.ReadU32(fixedHz) || fixedHz == 0u) {
                                        return Invalid(ErrorCode::InvalidArgument, "invalid fixedHz", actionIdx + 1u);
                                    }
                                } else if (f == StringView("contextGroup")) {
                                    bit = 1u << 6u;
                                    if ((seenFields & bit) != 0u) {
                                        return Invalid(ErrorCode::DuplicateKey, "duplicate action field",
                                                       actionIdx + 1u);
                                    }
                                    if (!reader.ReadU32(def.contextGroup)) {
                                        return Invalid(ErrorCode::InvalidArgument, "invalid contextGroup",
                                                       actionIdx + 1u);
                                    }
                                } else {
                                    return Invalid(ErrorCode::InvalidArgument, "unknown action field",
                                                   actionIdx + 1u);
                                }
                                seenFields |= bit;
                                if (reader.Consume('}')) {
                                    break;
                                }
                                if (!reader.Consume(',')) {
                                    return Invalid(ErrorCode::InvalidArgument, "expected comma in action",
                                                   actionIdx + 1u);
                                }
                            }
                        }
                        const bool hasId = (seenFields & (1u << 0u)) != 0u;
                        const bool hasAggregate = (seenFields & (1u << 2u)) != 0u;
                        const bool hasBufferTicks = (seenFields & (1u << 3u)) != 0u;
                        const bool hasBufferSeconds = (seenFields & (1u << 4u)) != 0u;
                        if (!hasId) {
                            return Invalid(ErrorCode::InvalidArgument, "missing action id", actionIdx + 1u);
                        }
                        if (hasBufferTicks && hasBufferSeconds) {
                            return Invalid(ErrorCode::InvalidArgument, "conflicting buffer fields", actionIdx + 1u);
                        }
                        if (hasBufferSeconds) {
                            def.bufferTicks = ComputeBufferTicks(bufferSeconds, fixedHz);
                        }
                        if (!hasAggregate && def.type == ActionValueType::Pointer) {
                            def.aggregate = AggregateMode::LastChanged;
                        }
                        if (!parsedActions.TryPushBack(def)) {
                            return Invalid(ErrorCode::OutOfMemory, "action parse buffer", actionIdx + 1u);
                        }
                        if (reader.Consume(']')) {
                            break;
                        }
                        if (!reader.Consume(',')) {
                            return Invalid(ErrorCode::InvalidArgument, "expected comma in actions array",
                                           static_cast<uint32_t>(parsedActions.Size()) + 1u);
                        }
                    }
                }
            } else if (topKey == StringView("bindings")) {
                if (hasBindingsField) {
                    return Invalid(ErrorCode::DuplicateKey, "duplicate bindings");
                }
                hasBindingsField = true;
                if (!reader.Consume('[')) {
                    return Invalid(ErrorCode::InvalidArgument, "expected bindings array");
                }
                if (!reader.Consume(']')) {
                    for (;;) {
                        const uint32_t bindIdx = static_cast<uint32_t>(parsedBindings.Size());
                        if (bindIdx >= kMaxBindings) {
                            return Invalid(ErrorCode::OutOfCapacity, "too many bindings", bindIdx + 1u);
                        }
                        if (!reader.Consume('{')) {
                            return Invalid(ErrorCode::InvalidArgument, "expected binding object", bindIdx + 1u);
                        }
                        InputBinding bind{};
                        uint32_t seenFields = 0u;
                        if (!reader.Consume('}')) {
                            for (;;) {
                                StringView f;
                                if (!reader.ReadString(f) || !reader.Consume(':')) {
                                    return Invalid(ErrorCode::InvalidArgument, "malformed binding field",
                                                   bindIdx + 1u);
                                }
                                uint32_t bit = 0u;
                                if (f == StringView("id")) {
                                    bit = 1u << 0u;
                                    if ((seenFields & bit) != 0u) {
                                        return Invalid(ErrorCode::DuplicateKey, "duplicate binding field",
                                                       bindIdx + 1u);
                                    }
                                    if (!reader.ReadU64(bind.stableBindingId)) {
                                        return Invalid(ErrorCode::InvalidArgument, "invalid binding id", bindIdx + 1u);
                                    }
                                } else if (f == StringView("actionId")) {
                                    bit = 1u << 1u;
                                    if ((seenFields & bit) != 0u) {
                                        return Invalid(ErrorCode::DuplicateKey, "duplicate binding field",
                                                       bindIdx + 1u);
                                    }
                                    if (!reader.ReadU64(bind.actionId)) {
                                        return Invalid(ErrorCode::InvalidArgument, "invalid binding actionId",
                                                       bindIdx + 1u);
                                    }
                                } else if (f == StringView("device")) {
                                    bit = 1u << 2u;
                                    StringView dv;
                                    if ((seenFields & bit) != 0u) {
                                        return Invalid(ErrorCode::DuplicateKey, "duplicate binding field",
                                                       bindIdx + 1u);
                                    }
                                    if (!reader.ReadString(dv) || !ParseDeviceKind(dv, bind.device)) {
                                        return Invalid(ErrorCode::InvalidArgument, "invalid binding device",
                                                       bindIdx + 1u);
                                    }
                                } else if (f == StringView("primary")) {
                                    bit = 1u << 3u;
                                    if ((seenFields & bit) != 0u) {
                                        return Invalid(ErrorCode::DuplicateKey, "duplicate binding field",
                                                       bindIdx + 1u);
                                    }
                                    if (!ReadControlCode(reader, bind.primaryCode)) {
                                        return Invalid(ErrorCode::InvalidArgument, "invalid primary control",
                                                       bindIdx + 1u);
                                    }
                                } else if (f == StringView("negative")) {
                                    bit = 1u << 4u;
                                    if ((seenFields & bit) != 0u) {
                                        return Invalid(ErrorCode::DuplicateKey, "duplicate binding field",
                                                       bindIdx + 1u);
                                    }
                                    if (!ReadControlCode(reader, bind.negativeCode)) {
                                        return Invalid(ErrorCode::InvalidArgument, "invalid negative control",
                                                       bindIdx + 1u);
                                    }
                                } else if (f == StringView("up")) {
                                    bit = 1u << 5u;
                                    if ((seenFields & bit) != 0u) {
                                        return Invalid(ErrorCode::DuplicateKey, "duplicate binding field",
                                                       bindIdx + 1u);
                                    }
                                    if (!ReadControlCode(reader, bind.upCode)) {
                                        return Invalid(ErrorCode::InvalidArgument, "invalid up control", bindIdx + 1u);
                                    }
                                } else if (f == StringView("down")) {
                                    bit = 1u << 6u;
                                    if ((seenFields & bit) != 0u) {
                                        return Invalid(ErrorCode::DuplicateKey, "duplicate binding field",
                                                       bindIdx + 1u);
                                    }
                                    if (!ReadControlCode(reader, bind.downCode)) {
                                        return Invalid(ErrorCode::InvalidArgument, "invalid down control",
                                                       bindIdx + 1u);
                                    }
                                } else if (f == StringView("padSlot")) {
                                    bit = 1u << 7u;
                                    if ((seenFields & bit) != 0u) {
                                        return Invalid(ErrorCode::DuplicateKey, "duplicate binding field",
                                                       bindIdx + 1u);
                                    }
                                    if (!reader.ReadU32(bind.padSlot)) {
                                        return Invalid(ErrorCode::InvalidArgument, "invalid padSlot", bindIdx + 1u);
                                    }
                                } else if (f == StringView("modifiers")) {
                                    bit = 1u << 8u;
                                    if ((seenFields & bit) != 0u) {
                                        return Invalid(ErrorCode::DuplicateKey, "duplicate binding field",
                                                       bindIdx + 1u);
                                    }
                                    if (!ReadModifiersField(reader, bind.requiredModifiers)) {
                                        return Invalid(ErrorCode::InvalidArgument, "invalid modifiers", bindIdx + 1u);
                                    }
                                } else if (f == StringView("calibration")) {
                                    bit = 1u << 9u;
                                    if ((seenFields & bit) != 0u) {
                                        return Invalid(ErrorCode::DuplicateKey, "duplicate binding field",
                                                       bindIdx + 1u);
                                    }
                                    if (!ReadCalibration(reader, bind.calibration)) {
                                        return Invalid(ErrorCode::InvalidArgument, "invalid calibration", bindIdx + 1u);
                                    }
                                } else {
                                    return Invalid(ErrorCode::InvalidArgument, "unknown binding field", bindIdx + 1u);
                                }
                                seenFields |= bit;
                                if (reader.Consume('}')) {
                                    break;
                                }
                                if (!reader.Consume(',')) {
                                    return Invalid(ErrorCode::InvalidArgument, "expected comma in binding",
                                                   bindIdx + 1u);
                                }
                            }
                        }
                        if ((seenFields & 0x0Fu) != 0x0Fu) {
                            return Invalid(ErrorCode::InvalidArgument, "incomplete binding object", bindIdx + 1u);
                        }
                        if (!parsedBindings.TryPushBack(bind)) {
                            return Invalid(ErrorCode::OutOfMemory, "binding parse buffer", bindIdx + 1u);
                        }
                        if (reader.Consume(']')) {
                            break;
                        }
                        if (!reader.Consume(',')) {
                            return Invalid(ErrorCode::InvalidArgument, "expected comma in bindings array",
                                           static_cast<uint32_t>(parsedBindings.Size()) + 1u);
                        }
                    }
                }
            } else {
                return Invalid(ErrorCode::InvalidArgument, "unknown top-level field");
            }
            if (reader.Consume('}')) {
                break;
            }
            if (!reader.Consume(',')) {
                return Invalid(ErrorCode::InvalidArgument, "expected comma at top level");
            }
        }
    }
    if (!reader.AtEnd()) {
        return Invalid(ErrorCode::InvalidArgument, "trailing characters after json");
    }
    if (!hasVersion || !hasActionsField || !hasBindingsField) {
        return Invalid(ErrorCode::InvalidArgument, "missing version, actions, or bindings field");
    }
    if (parsedActions.IsEmpty() && parsedBindings.IsEmpty()) {
        return LoadEmpty(allocator);
    }
    return Load(allocator, parsedActions.AsSpan(), parsedBindings.AsSpan());
}
void ActionMap::Clear() noexcept {
    m_actions = Array<ActionDef>{};
    m_bindings = Array<InputBinding>{};
    m_revision = 0;
    m_explicitEmpty = false;
}
uint32_t ComputeBufferTicks(float bufferSeconds, uint32_t fixedHz) noexcept {
    if (!isfinite(bufferSeconds) || bufferSeconds <= 0.0f || fixedHz == 0u) {
        return 0u;
    }
    const double exact = static_cast<double>(bufferSeconds) * static_cast<double>(fixedHz);
    if (!isfinite(exact) || exact <= 0.0) {
        return 0u;
    }
    // Absorb single-precision decimal representation error (e.g., 0.05f * 60 == 3.0000000447)
    // without suppressing genuine fractional ticks such as 0.051f * 60 == 3.06 -> 4.
    const double tol = (exact > 1.0 ? exact : 1.0) * 1e-6;
    const double adjusted = exact > tol ? (exact - tol) : exact;
    const double ticks = ceil(adjusted);
    if (ticks < 1.0) {
        return 1u;
    }
    if (ticks >= static_cast<double>(UINT32_MAX)) {
        return UINT32_MAX;
    }
    return static_cast<uint32_t>(ticks);
}
Result<void> ActionMap::Override(BindingOverride change) {
    const uint32_t i = BindingIndex(change.stableBindingId);
    if (i == UINT32_MAX) {
        return Invalid(ErrorCode::NotFound, "binding ID");
    }
    auto candidate = m_bindings.Data()[i];
    candidate.primaryCode = change.code;
    const uint32_t actionIdx = ActionIndex(candidate.actionId);
    const ContextGroupId groupI = m_actions.Data()[actionIdx].contextGroup;
    if (!change.code || !Composite(candidate, m_actions.Data()[actionIdx].type)) {
        return Invalid(ErrorCode::InvalidArgument, "override", i + 1);
    }
    for (uint32_t j = 0; j < m_bindings.Size(); ++j) {
        if (j != i) {
            const uint32_t otherActionIdx = ActionIndex(m_bindings.Data()[j].actionId);
            const ContextGroupId groupJ = m_actions.Data()[otherActionIdx].contextGroup;
            if (Conflict(candidate, groupI, m_bindings.Data()[j], groupJ)) {
                return Invalid(ErrorCode::AlreadyExists, "override collision", j + 1);
            }
        }
    }
    if (m_revision == UINT64_MAX) {
        return Invalid(ErrorCode::OutOfCapacity, "map revision");
    }
    m_bindings.Data()[i] = candidate;
    ++m_revision;
    return {};
}
Vec2 LimitMagnitude(Vec2 v) {
    if (!isfinite(v.x) || !isfinite(v.y)) {
        return {};
    }
    const double dx = static_cast<double>(v.x);
    const double dy = static_cast<double>(v.y);
    const double len = sqrt(dx * dx + dy * dy);
    if (!isfinite(len) || len <= 1.0) {
        return v;
    }
    return {static_cast<float>(dx / len), static_cast<float>(dy / len)};
}
Sample Process(const InputBinding& b, ActionValueType type, Vec2 v, bool held, uint64_t seq) {
    if (!isfinite(v.x) || !isfinite(v.y)) {
        return {{}, false, seq, b.stableBindingId};
    }
    const auto& p = b.calibration;
    if (type != ActionValueType::Axis2D) {
        v.y = 0;
    }
    if (type == ActionValueType::Axis2D && p.deadzone == Deadzone::Radial) {
        const double dx = static_cast<double>(v.x);
        const double dy = static_cast<double>(v.y);
        const float length = static_cast<float>(sqrt(dx * dx + dy * dy));
        v = (isfinite(length) && length > p.inner) ? (v / length) * Remap(length, p) : Vec2{};
    } else {
        v = {Remap(v.x, p), Remap(v.y, p)};
    }
    v = LimitMagnitude(v * p.scale);
    float magnitude = v.Length();
    const bool active = held ? magnitude > p.release : magnitude >= p.press;
    if (type == ActionValueType::Button) {
        v = {active ? 1.0f : 0.0f, 0};
    }
    return {v, active, seq, b.stableBindingId};
}
void Aggregate(Sample& out, const Sample& sample, AggregateMode mode) {
    if (!sample.held && sample.value.x == 0 && sample.value.y == 0) {
        return;
    }
    if (mode == AggregateMode::SumClamp) {
        out.value += sample.value;
        out.held |= sample.held;
        return;
    }
    bool wins = false;
    bool tied = false;
    if (mode == AggregateMode::LastChanged) {
        wins = sample.changed > out.changed;
        tied = sample.changed == out.changed;
    } else {
        float a = sample.value.LengthSquared();
        float b = out.value.LengthSquared();
        wins = a > b;
        tied = a == b;
    }
    if (!out.binding || wins || (tied && sample.binding < out.binding)) {
        out = sample;
    }
}
} // namespace nova::input

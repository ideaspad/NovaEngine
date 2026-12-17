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
bool Conflict(const InputBinding& a, const InputBinding& b) {
    if (a.device != b.device || (a.padSlot != kNoSlot && b.padSlot != kNoSlot && a.padSlot != b.padSlot)) {
        return false;
    }
    return Uses(b, a.primaryCode) || Uses(b, a.negativeCode) || Uses(b, a.upCode) || Uses(b, a.downCode);
}
bool Composite(const InputBinding& b, ActionValueType type) {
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
        if (!b.stableBindingId || !b.primaryCode || b.device > DeviceKind::Virtual || !Valid(b.calibration) ||
            !Composite(b, type) ||
            (b.padSlot != kNoSlot && (b.device != DeviceKind::Gamepad || b.padSlot >= kPadLimit)) ||
            (type == ActionValueType::Pointer && b.device != DeviceKind::Mouse && b.device != DeviceKind::Touch)) {
            return Invalid(ErrorCode::InvalidArgument, "binding definition or calibration", i + 1);
        }
        for (uint32_t j = 0; j < i; ++j) {
            if (b.stableBindingId == bindings[j].stableBindingId) {
                return Invalid(ErrorCode::DuplicateKey, "binding ID", i + 1);
            }
            if (Conflict(b, bindings[j])) {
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
    if (!change.code || !Composite(candidate, m_actions.Data()[ActionIndex(candidate.actionId)].type)) {
        return Invalid(ErrorCode::InvalidArgument, "override", i + 1);
    }
    for (uint32_t j = 0; j < m_bindings.Size(); ++j) {
        if (j != i && Conflict(candidate, m_bindings.Data()[j])) {
            return Invalid(ErrorCode::AlreadyExists, "override collision", j + 1);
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
    float len = v.Length();
    return len > 1 ? v / len : v;
}
Sample Process(const InputBinding& b, ActionValueType type, Vec2 v, bool held, uint64_t seq) {
    const auto& p = b.calibration;
    if (type != ActionValueType::Axis2D) {
        v.y = 0;
    }
    if (type == ActionValueType::Axis2D && p.deadzone == Deadzone::Radial) {
        float length = v.Length();
        v = length > p.inner ? (v / length) * Remap(length, p) : Vec2{};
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

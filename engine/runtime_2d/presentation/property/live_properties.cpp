#include "live_properties.hpp"
#include "math/color.hpp"
#include <math.h>

namespace nova::runtime2d::internal {
namespace {

[[nodiscard]] EntityRef Target(const tween::PropertyBindingKey& key) noexcept {
    return EntityRef{key.target.leaseGeneration, EntityHandle{key.target.entityHandleRaw}};
}

[[nodiscard]] bool ValidScalar(const tween::PropertyBindingKey& key) noexcept {
    return key.IsValid() && key.target.componentStableKey != 0u && key.layoutGeneration == 1u &&
           key.valueType == tween::PropertyValueType::Scalar && key.channelMask == 1u && key.flags == 0u &&
           key.fieldId >= static_cast<uint32_t>(scene::VisualScalar::LocalX) &&
           key.fieldId <= static_cast<uint32_t>(scene::VisualScalar::Basis11);
}

} // namespace

ErrorCode LiveTweenPropertyBridge::ValidateTarget(const tween::PropertyBindingKey& binding) const noexcept {
    if (!ValidScalar(binding)) return ErrorCode::VersionMismatch;
    return m_scene && m_scene->GetNode(Target(binding)) ? ErrorCode::Ok : ErrorCode::StaleLease;
}

ErrorCode LiveTweenPropertyBridge::ReadAbsolute(const tween::PropertyBindingKey& binding,
                                                tween::PropertyValue& out) const noexcept {
    if (!ValidScalar(binding)) return ErrorCode::VersionMismatch;
    if (!m_scene) return ErrorCode::StaleLease;
    float value = 0.0f;
    const ErrorCode code = m_scene->ReadVisualScalar(
        Target(binding), static_cast<scene::VisualScalar>(binding.fieldId), value);
    if (code == ErrorCode::Ok) out = tween::PropertyValue::Scalar(value);
    return code;
}

ErrorCode LiveTweenPropertyBridge::ApplyWrites(Span<const tween::PropertyWriteItem> writes) noexcept {
    if (writes.IsEmpty()) return ErrorCode::Ok;
    if (!m_scene) return ErrorCode::StaleLease;
    if (writes.Size() > m_scratch.Size()) return ErrorCode::OutOfCapacity;
    for (size_t i = 0u; i < writes.Size(); ++i) {
        const auto& input = writes[i];
        if (!ValidScalar(input.binding)) return ErrorCode::VersionMismatch;
        m_scratch[i] = {Target(input.binding), static_cast<scene::VisualScalar>(input.binding.fieldId),
                        input.value.c[0]};
    }
    return m_scene->ApplyVisualScalars(Span<scene::VisualScalarWrite>(m_scratch.Data(), writes.Size()));
}

bool ResolveSpritePose(const scene::PresentationScene& scene, const BoundSpritePose& pose,
                       ::nova::presentation::sprites::SpriteDrawRequest& draw) noexcept {
    const scene::PresentationNode* node = scene.GetNode(pose.target);
    draw.style.visible = false;
    if (!node) return false;
    const Transform2D w = node->worldMatrix.Compose(pose.local);
    if (!isfinite(w.m00) || !isfinite(w.m01) || !isfinite(w.m02) || !isfinite(w.m10) ||
        !isfinite(w.m11) || !isfinite(w.m12)) return false;
    draw.worldTransform = w;
    const auto& tint = node->inheritedTint;
    draw.style.colorRgba = pose.tint.Resolve(tint.r, tint.g, tint.b, tint.a);
    draw.style.visible = node->effectiveVisible;
    return true;
}

} // namespace nova::runtime2d::internal
